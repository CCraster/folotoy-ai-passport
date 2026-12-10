import CoreBluetooth
import Foundation

let serviceID = CBUUID(string: "9B008321-4D45-49F7-A5B9-5C317A34CE81")
let dataID = CBUUID(string: "9B008322-4D45-49F7-A5B9-5C317A34CE81")
private let firmwarePrefix = Data([0x4f, 0x54, 0x41, 0])
private enum BLEFirmwareTier: CBL2CAPPSM {
    case small = 0x81, medium, large

    var writeLimit: Int {
        switch self {
        case .small: return 1024
        case .medium: return 2048
        case .large: return 4096
        }
    }

    var smaller: Self? {
        Self(rawValue: rawValue - 1)
    }
}
// 旧固件以 ATT 长度错误拒绝新消息，此时保留额度同步并提示升级。
func resetMessageUnsupported(_ error: Error) -> Bool {
    let value = error as NSError
    return value.domain == CBATTErrorDomain && value.code == CBATTError.invalidAttributeValueLength.rawValue
}

private struct SyncWrite {
    enum Kind { case clock, quota, resets, status, agyQuota, agyStatus }
    let kind: Kind
    let data: Data
}

private final class BLEFirmwareOutput: NSObject, StreamDelegate {
    private let channel: CBL2CAPChannel
    private let bytes: Data
    private let writeLimit: Int
    private let progress: (Int) -> Void
    private let finished: (Error?) -> Void
    private var offset = 0
    private var ended = false

    init(channel: CBL2CAPChannel, bytes: Data, writeLimit: Int, progress: @escaping (Int) -> Void,
         finished: @escaping (Error?) -> Void) {
        self.channel = channel
        self.bytes = bytes
        self.writeLimit = writeLimit
        self.progress = progress
        self.finished = finished
    }

    func start() {
        channel.inputStream.open()
        channel.outputStream.delegate = self
        channel.outputStream.schedule(in: .main, forMode: .common)
        channel.outputStream.open()
    }

    func close() {
        ended = true
        channel.outputStream.delegate = nil
        channel.outputStream.remove(from: .main, forMode: .common)
        channel.outputStream.close()
        channel.inputStream.close()
    }

    func stream(_ stream: Stream, handle event: Stream.Event) {
        guard !ended else { return }
        if event.contains(.errorOccurred) || event.contains(.endEncountered) {
            ended = true
            finished(stream.streamError ?? URLError(.networkConnectionLost))
        } else if event.contains(.hasSpaceAvailable) {
            while channel.outputStream.hasSpaceAvailable && offset < bytes.count {
                let count = bytes.withUnsafeBytes { data in
                    let pointer = data.bindMemory(to: UInt8.self).baseAddress!
                    return channel.outputStream.write(pointer.advanced(by: offset), maxLength: min(writeLimit, bytes.count - offset))
                }
                if count < 0 {
                    ended = true
                    finished(stream.streamError ?? URLError(.networkConnectionLost))
                    return
                }
                if count == 0 { return }
                offset += count
                progress(offset)
            }
            if offset == bytes.count {
                ended = true
                finished(nil)
            }
        }
    }
}

private final class BLEFirmwareTransfer {
    enum Phase { case checking, negotiating, opening, starting, sending, streaming, draining, finishing, rebooting, verifying }
    let image: FirmwareImage
    let report: (FirmwareProgress) -> Void
    let device: UUID
    let started = ProcessInfo.processInfo.systemUptime
    var deadline = ProcessInfo.processInfo.systemUptime + 25
    var phase = Phase.checking
    var offset = 0
    var lastPercent = -1
    var restarted = false
    var tier = BLEFirmwareTier.large
    var output: BLEFirmwareOutput?
    var link: String { output == nil ? "ble-gatt" : "ble-l2cap" }
    var bufferBytes: Int? { output == nil ? nil : tier.writeLimit }

    init(image: FirmwareImage, device: UUID, report: @escaping (FirmwareProgress) -> Void) {
        self.image = image
        self.device = device
        self.report = report
    }
}

final class PassportSync: NSObject, CBCentralManagerDelegate, CBPeripheralDelegate {
    private(set) var codex: String?
    private(set) var agy: String?
    private var central: CBCentralManager!
    private var device: CBPeripheral?
    private var characteristic: CBCharacteristic?
    private var firmware: BLEFirmwareTransfer?
    private var firmwareWriteInFlight = false
    private var firmwareTimer: Timer?
    private var resetsUnsupported = false
    private var statusUnsupported = false
    private var agyUnsupported = false
    private var agyStatusUnsupported = false
    private(set) var quotaFailed = false
    private var taskTimer: Timer?
    private var remoteTimer: Timer?
    private var remoteQuery: QueryCancellation?
    private var remoteCompletion = RemoteCompletionCursor()
    private var remoteAgyCompletion = RemoteCompletionCursor()
    private(set) var remoteHost = UserDefaults.standard.string(forKey: "remoteSSHHost").flatMap {
        isValidSSHHost($0) ? $0 : nil
    }
    private(set) var localTasks: UInt8?
    private(set) var remoteTasks: UInt8?
    private(set) var localAgyTasks: UInt8?
    private(set) var remoteAgyTasks: UInt8?
    private(set) var remoteUnavailable = false
    private(set) var acknowledgedTasks: UInt8?
    private(set) var acknowledgedAgyTasks: UInt8?
    private(set) var lastCompletionAcknowledged: Date?
    private(set) var lastAgyCompletionAcknowledged: Date?
    private let taskQueue = DispatchQueue(label: "passport.codex-tasks", qos: .utility)
    private let journal = CodexTaskJournal()
    private let agyJournal = AntigravityTaskJournal()
    private var journalGeneration = -1
    private var taskQuerying = false
    private var lastPublishedStatus: Data?
    private var lastPublishedAgyStatus: Data?
    var activeTasks: UInt8? { combinedTaskCount(local: localTasks, remote: remoteTasks) }
    var activeAgyTasks: UInt8? { combinedTaskCount(local: localAgyTasks, remote: remoteAgyTasks) }
    private var querying = false
    private var queryCancellation: QueryCancellation?
    private var agyQuerying = false
    private var agyQueryCancellation: QueryCancellation?
    private var timer: Timer?
    private var firstWrite = true
    private var writes: [SyncWrite] = []
    private var writeInFlight = false
    private var generation = 0
    private var writeSequence = 0
    private(set) var connected = false
    private(set) var paused = UserDefaults.standard.bool(forKey: "syncPaused")
    private(set) var connection = "正在启动"
    var connectionTitle: String {
        switch connection {
        case "正在启动": return appText(connection, "Starting")
        case "已暂停": return appText(connection, "Paused")
        case "蓝牙未授权": return appText(connection, "Bluetooth permission required")
        case "蓝牙已关闭": return appText(connection, "Bluetooth off")
        case "蓝牙不可用": return appText(connection, "Bluetooth unavailable")
        case "蓝牙准备中": return appText(connection, "Bluetooth starting")
        case "等待设备": return appText(connection, "Waiting for device")
        case "正在连接": return appText(connection, "Connecting")
        case "正在验证配对": return appText(connection, "Pairing")
        case "已连接": return appText(connection, "Connected")
        default: return connection
        }
    }
    var connectionHint: String? {
        guard !paused else { return nil }
        switch connection {
        case "蓝牙未授权": return appText("在 Mac 的「系统设置 → 隐私与安全性 → 蓝牙」中允许 Passport Sync。", "Allow Passport Sync in System Settings → Privacy & Security → Bluetooth.")
        case "蓝牙已关闭": return appText("打开这台 Mac 的蓝牙，再确认卡片的蓝牙开关已开启。", "Turn on Bluetooth on this Mac and your Passport.")
        case "等待设备": return appText("在卡片长按确认，进入「连接 → 蓝牙同步 → 开始配对」。", "On your Passport, hold OK, then select Start pairing under Connections → Bluetooth Sync.")
        case "正在验证配对": return appText("Mac 请求配对码时，输入卡片屏幕上的六位数字。", "When macOS requests a pairing code, enter the six digits on your Passport.")
        default: return nil
        }
    }
    private var issue: (String, String)?
    var error: String? { issue.map { appText($0.0, $0.1) } }
    private var agyIssue: (String, String)?
    var agyError: String? { agyIssue.map { appText($0.0, $0.1) } }
    private(set) var lastRead: Date?
    private(set) var lastAgyRead: Date?
    private var lastAgyCreditsRead: Date?
    private(set) var lastSync: Date?
    private(set) var latest: QuotaData?
    private(set) var latestAgy: AntigravityQuotaData?
    var changed: (() -> Void)?
    private var selectedDevice: UUID? {
        UserDefaults.standard.string(forKey: "passportDevice").flatMap(UUID.init(uuidString:))
    }

    init(codex: String?, agy: String? = nil) {
        self.codex = codex
        self.agy = agy
        super.init()
        central = CBCentralManager(delegate: self, queue: .main)
        timer = Timer.scheduledTimer(withTimeInterval: 60, repeats: true) { [weak self] _ in
            self?.refresh()
            self?.refreshAgy(forceCredits: false)
        }
        taskTimer = Timer.scheduledTimer(withTimeInterval: 3, repeats: true) { [weak self] _ in self?.refreshTasks() }
        scheduleRemotePoll()
        // 启动即独立刷新本机额度与任务，不依赖卡片蓝牙是否在线。
        DispatchQueue.main.async { [weak self] in
            self?.refresh()
            self?.refreshAgy(forceCredits: true)
            self?.refreshTasks()
            self?.refreshRemoteTasks()
        }
    }

    func setCodexPath(_ path: String?) {
        guard codex != path else { return }
        codex = path
        queryCancellation?.cancel()
        queryCancellation = nil
        querying = false
        issue = nil
        quotaFailed = false
        if path == nil {
            latest = nil
            lastRead = nil
            localTasks = nil
            remoteTasks = nil
            acknowledgedTasks = nil
            lastPublishedStatus = nil
            publishStatus()
        } else {
            lastPublishedStatus = nil
            refresh()
            refreshTasks()
        }
        changed?()
    }

    func setAgyPath(_ path: String?) {
        guard agy != path else { return }
        agy = path
        agyQueryCancellation?.cancel()
        agyQueryCancellation = nil
        agyQuerying = false
        agyIssue = nil
        if path == nil {
            latestAgy = nil
            lastAgyRead = nil
            lastAgyCreditsRead = nil
            localAgyTasks = nil
            acknowledgedAgyTasks = nil
            lastPublishedAgyStatus = nil
            if connected && !agyUnsupported {
                enqueue([SyncWrite(kind: .agyQuota, data: agyQuotaPacket(at: Date(), configured: false, data: nil))])
            }
            publishAgyStatus()
        } else {
            lastAgyCreditsRead = nil
            refreshAgy(forceCredits: true)
            refreshTasks()
        }
        changed?()
    }

    func setRemoteHost(_ host: String?) {
        guard remoteHost != host else { return }
        remoteHost = host
        UserDefaults.standard.set(host, forKey: "remoteSSHHost")
        remoteQuery?.cancel()
        remoteQuery = nil
        remoteCompletion = RemoteCompletionCursor()
        remoteAgyCompletion = RemoteCompletionCursor()
        remoteTasks = nil
        remoteAgyTasks = nil
        remoteUnavailable = false
        scheduleRemotePoll()
        publishStatus()
        publishAgyStatus()
        changed?()
        refreshRemoteTasks()
    }

    private func scheduleRemotePoll() {
        remoteTimer?.invalidate()
        remoteTimer = nil
        guard remoteHost != nil else { return }
        remoteTimer = Timer.scheduledTimer(withTimeInterval: 10, repeats: true) { [weak self] _ in self?.refreshRemoteTasks() }
    }

    func setPaused(_ value: Bool) {
        if value, firmware != nil {
            endFirmware(error: appText("蓝牙同步已暂停，无法继续验证更新。", "Bluetooth was paused. The update cannot be verified."))
        }
        paused = value; UserDefaults.standard.set(value, forKey: "syncPaused"); generation += 1
        if value {
            queryCancellation?.cancel()
            agyQueryCancellation?.cancel()
            central.stopScan()
            if let device { central.cancelPeripheralConnection(device) }
            clearConnection(); connection = "已暂停"
        } else {
            scan()
            refresh()
            refreshAgy(forceCredits: false)
            refreshTasks()
            refreshRemoteTasks()
        }
        changed?()
    }
    func stop() {
        if firmware != nil {
            endFirmware(error: appText("Passport Sync 已退出，请核对卡片当前固件。", "Passport Sync closed. Check the firmware running on the Passport."))
        }
        queryCancellation?.cancel(wait: true); agyQueryCancellation?.cancel(wait: true); remoteQuery?.cancel(wait: true)
        timer?.invalidate(); taskTimer?.invalidate(); remoteTimer?.invalidate(); central.stopScan()
        if let device { central.cancelPeripheralConnection(device) }
    }
    private func clearConnection() {
        device = nil; characteristic = nil; resetsUnsupported = false
        agyUnsupported = false; agyStatusUnsupported = false
        firmwareWriteInFlight = false
        remoteQuery?.cancel()
        remoteQuery = nil
        remoteCompletion = RemoteCompletionCursor()
        remoteAgyCompletion = RemoteCompletionCursor()
        acknowledgedTasks = nil; acknowledgedAgyTasks = nil; statusUnsupported = false
        lastPublishedStatus = nil; lastPublishedAgyStatus = nil
        writes.removeAll(); writeInFlight = false; connected = false; firstWrite = true
    }
    func centralManagerDidUpdateState(_ central: CBCentralManager) {
        if central.state == .poweredOn { scan() }
        else {
            if firmware != nil {
                endFirmware(error: appText("蓝牙不可用，请核对卡片当前固件。", "Bluetooth became unavailable. Check the firmware running on the Passport."))
            }
            generation += 1; clearConnection()
            switch central.state {
            case .unauthorized: connection = "蓝牙未授权"
            case .poweredOff: connection = "蓝牙已关闭"
            case .unsupported: connection = "蓝牙不可用"
            default: connection = "蓝牙准备中"
            }
            changed?()
        }
    }
    private func scan() {
        guard !paused, central.state == .poweredOn, device == nil else { return }
        connection = "等待设备"; central.scanForPeripherals(withServices: [serviceID]); changed?()
    }
    func centralManager(_ central: CBCentralManager, didDiscover peripheral: CBPeripheral,
                        advertisementData: [String: Any], rssi RSSI: NSNumber) {
        guard !paused, device == nil, selectedDevice == nil || selectedDevice == peripheral.identifier else { return }
        central.stopScan(); device = peripheral; peripheral.delegate = self
        connection = "正在连接"; changed?(); central.connect(peripheral)
        DispatchQueue.main.asyncAfter(deadline: .now() + 15) { [weak self, weak peripheral] in
            guard let self, let peripheral, self.device === peripheral, peripheral.state == .connecting else { return }
            self.central.cancelPeripheralConnection(peripheral)
        }
    }
    func centralManager(_ central: CBCentralManager, didConnect peripheral: CBPeripheral) {
        peripheral.discoverServices([serviceID])
    }
    private func reconnect(_ peripheral: CBPeripheral, error: Error?) {
        guard device === peripheral else { return }
        if let firmware {
            if firmware.phase == .finishing || firmware.phase == .rebooting || firmware.phase == .verifying {
                waitForFirmwareBoot(firmware)
                firmware.restarted = true
            } else {
                endFirmware(error: appText("蓝牙传输中断，请重新更新。", "Bluetooth transfer interrupted. Start the update again."))
            }
        }
        generation += 1; clearConnection(); connection = paused ? "已暂停" : "等待设备"
        if let error { self.issue = ("蓝牙：\(error.localizedDescription)", "Bluetooth: \(error.localizedDescription)") }
        changed?()
        DispatchQueue.main.asyncAfter(deadline: .now() + 5) { [weak self] in self?.scan() }
    }
    func centralManager(_ central: CBCentralManager, didFailToConnect peripheral: CBPeripheral, error: Error?) {
        reconnect(peripheral, error: error)
    }
    func centralManager(_ central: CBCentralManager, didDisconnectPeripheral peripheral: CBPeripheral, error: Error?) {
        reconnect(peripheral, error: error)
    }
    func peripheral(_ peripheral: CBPeripheral, didDiscoverServices error: Error?) {
        guard let service = peripheral.services?.first(where: { $0.uuid == serviceID }) else {
            self.issue = ("设备服务读取失败", "Unable to read the device service"); changed?(); central.cancelPeripheralConnection(peripheral); return
        }
        peripheral.discoverCharacteristics([dataID], for: service)
    }
    func peripheral(_ peripheral: CBPeripheral, didDiscoverCharacteristicsFor service: CBService, error: Error?) {
        characteristic = service.characteristics?.first(where: { $0.uuid == dataID })
        guard characteristic != nil else { central.cancelPeripheralConnection(peripheral); return }
        connection = "正在验证配对"; changed?()
        enqueue([SyncWrite(kind: .clock, data: quotaPacket(at: Date(), offset: TimeZone.current.secondsFromGMT() / 60,
                                              windows: [QuotaWindow(), QuotaWindow()]))])
    }
    // 按消息逐个等待设备确认，整批完成后才记作一次成功同步。
    private func enqueue(_ packets: [SyncWrite]) {
        writes.append(contentsOf: packets); writeNext()
    }
    private func writeNext() {
        guard !writeInFlight, !firmwareWriteInFlight, let device, device.state == .connected, let characteristic else { return }
        if let firmware, firmware.phase != .rebooting {
            if firmware.phase == .checking || firmware.phase == .verifying {
                writeFirmware(0, firmware.image.id, to: device, characteristic: characteristic)
            }
            return
        }
        guard let next = writes.first else { return }
        writeInFlight = true; writeSequence += 1
        let sequence = writeSequence
        device.writeValue(next.data, for: characteristic, type: .withResponse)
        DispatchQueue.main.asyncAfter(deadline: .now() + 125) { [weak self, weak device] in
            guard let self, let device, self.device === device,
                  self.writeSequence == sequence, self.writeInFlight else { return }
            self.issue = ("设备确认超时", "The device did not respond in time"); self.changed?(); self.central.cancelPeripheralConnection(device)
        }
    }
    func peripheral(_ peripheral: CBPeripheral, didWriteValueFor characteristic: CBCharacteristic, error: Error?) {
        guard device === peripheral, characteristic.uuid == dataID else { return }
        if firmwareWriteInFlight {
            firmwareWriteInFlight = false
            firmwareDidWrite(peripheral, characteristic, error: error)
            return
        }
        guard writeInFlight else { return }
        guard let write = writes.first else { return }
        if let error {
            if write.kind == .status && resetMessageUnsupported(error) {
                statusUnsupported = true
                // 老固件拒绝状态包，额度与时钟继续同步。
                writes.removeAll { $0.kind == .status }
                writeInFlight = false
                writeNext()
                return
            }
            if write.kind == .agyStatus && resetMessageUnsupported(error) {
                agyStatusUnsupported = true
                writes.removeAll { $0.kind == .agyStatus }
                writeInFlight = false
                writeNext()
                return
            }
            if write.kind == .agyQuota && resetMessageUnsupported(error) {
                agyUnsupported = true
                writes.removeAll { $0.kind == .agyQuota }
                writeInFlight = false
                writeNext()
                return
            }
            if write.kind == .resets && resetMessageUnsupported(error) {
                resetsUnsupported = true
            } else {
                self.issue = ("同步失败：\(error.localizedDescription)", "Sync failed: \(error.localizedDescription)"); changed?()
                central.cancelPeripheralConnection(peripheral); return
            }
        }
        writes.removeFirst(); writeInFlight = false
        if firstWrite {
            firstWrite = false; connected = true; connection = "已连接"; self.issue = nil
            if selectedDevice == nil { UserDefaults.standard.set(peripheral.identifier.uuidString, forKey: "passportDevice") }
            if let firmware, firmware.phase == .rebooting, firmware.restarted, firmware.device == peripheral.identifier {
                firmware.phase = .verifying
            }
            changed?(); refresh(); refreshAgy(forceCredits: true); refreshTasks(); refreshRemoteTasks()
        } else if write.kind == .status {
            acknowledgedTasks = (write.data[1] & 2) != 0 ? write.data[2] : nil
            if (write.data[1] & 4) != 0 { lastCompletionAcknowledged = Date() }
            changed?()
        } else if write.kind == .agyStatus {
            acknowledgedAgyTasks = (write.data[1] & 2) != 0 ? write.data[2] : nil
            if (write.data[1] & 4) != 0 { lastAgyCompletionAcknowledged = Date() }
            changed?()
        } else if write.kind == .agyQuota {
            lastSync = Date(); changed?()
        } else if write.kind == .resets || (write.kind == .quota && !writes.contains(where: { $0.kind == .resets })) {
            lastSync = Date(); self.issue = resetsUnsupported ? ("请更新卡片固件以显示重置卡", "Update Passport firmware to display reset cards") : nil; changed?()
        }
        writeNext()
    }

    func updateFirmware(_ image: FirmwareImage, report: @escaping (FirmwareProgress) -> Void) throws {
        guard firmware == nil, connected, let device, characteristic != nil else {
            throw FirmwareUpdateError("请连接卡片并恢复蓝牙同步。", "Connect your Passport and resume Bluetooth sync.")
        }
        let transfer = BLEFirmwareTransfer(image: image, device: device.identifier, report: report)
        firmware = transfer
        firmwareTimer = Timer.scheduledTimer(withTimeInterval: 1, repeats: true) { [weak self, weak transfer] _ in
            guard let self, let transfer, self.firmware === transfer else { return }
            let now = ProcessInfo.processInfo.systemUptime
            if now >= transfer.deadline || now - transfer.started >= bleFirmwareTimeout {
                let checkingBoot = transfer.phase == .finishing || transfer.phase == .rebooting || transfer.phase == .verifying
                self.endFirmware(error: checkingBoot
                    ? appText("重启后未能确认固件，请检查卡片。", "Could not verify the firmware after reboot. Check the Passport.")
                    : appText("蓝牙传输超时，请重新更新。", "Bluetooth transfer timed out. Start the update again."),
                    disconnect: self.firmwareWriteInFlight || !checkingBoot)
            }
        }
        writeNext()
    }

    // Serialize OTA and ordinary sync writes on the same encrypted characteristic.
    private func writeFirmware(_ command: UInt8, _ payload: Data = Data(),
                               to device: CBPeripheral, characteristic: CBCharacteristic) {
        firmwareWriteInFlight = true
        device.writeValue(firmwarePrefix + Data([command]) + payload, for: characteristic, type: .withResponse)
    }

    private func waitForFirmwareBoot(_ transfer: BLEFirmwareTransfer) {
        guard transfer.phase != .rebooting else { return }
        transfer.phase = .rebooting
        transfer.deadline = ProcessInfo.processInfo.systemUptime + 90
        transfer.report(FirmwareProgress(stage: .rebooting, percent: 100, firmwareID: transfer.image.hexID, link: transfer.link))
    }

    private func beginFirmwareWrite(_ transfer: BLEFirmwareTransfer, peripheral: CBPeripheral, characteristic: CBCharacteristic) {
        transfer.phase = .starting
        transfer.deadline = ProcessInfo.processInfo.systemUptime + 25
        var size = UInt32(transfer.image.bytes.count).littleEndian
        writeFirmware(1, withUnsafeBytes(of: &size) { Data($0) }, to: peripheral, characteristic: characteristic)
    }

    func peripheral(_ peripheral: CBPeripheral, didOpen channel: CBL2CAPChannel?, error: Error?) {
        guard device === peripheral, let transfer = firmware, transfer.phase == .opening, let characteristic else {
            channel?.inputStream.close()
            channel?.outputStream.close()
            return
        }
        if error == nil, let channel {
            transfer.output = BLEFirmwareOutput(channel: channel, bytes: transfer.image.bytes,
                                                writeLimit: transfer.tier.writeLimit) { [weak transfer] offset in
                guard let transfer else { return }
                transfer.deadline = ProcessInfo.processInfo.systemUptime + 25
                let percent = min(99, offset * 100 / transfer.image.bytes.count)
                if percent != transfer.lastPercent {
                    transfer.lastPercent = percent
                    transfer.report(FirmwareProgress(stage: .sending, percent: percent, firmwareID: transfer.image.hexID,
                                                     link: transfer.link, bufferBytes: transfer.bufferBytes))
                }
            } finished: { [weak self, weak transfer, weak peripheral] error in
                guard let self, let transfer, let peripheral, self.firmware === transfer else { return }
                if let error { self.endFirmware(error: error.localizedDescription, disconnect: true); return }
                transfer.phase = .draining
                transfer.deadline = ProcessInfo.processInfo.systemUptime + 25
                self.writeFirmware(5, to: peripheral, characteristic: characteristic)
            }
        } else {
            channel?.inputStream.close()
            channel?.outputStream.close()
            // Each tier is accepted only if the device can reserve its buffer.
            if let smaller = transfer.tier.smaller {
                transfer.tier = smaller
                transfer.deadline = ProcessInfo.processInfo.systemUptime + 25
                peripheral.openL2CAPChannel(smaller.rawValue)
                return
            }
        }
        beginFirmwareWrite(transfer, peripheral: peripheral, characteristic: characteristic)
    }

    private func firmwareDidWrite(_ peripheral: CBPeripheral, _ characteristic: CBCharacteristic, error: Error?) {
        guard device === peripheral, let transfer = firmware else { return }
        if transfer.phase == .checking || transfer.phase == .verifying {
            guard let error else { endFirmware(); return }
            let att = error as NSError
            let different = att.domain == CBATTErrorDomain && att.code == CBATTError.attributeNotFound.rawValue
            if transfer.phase == .checking && different {
                transfer.phase = .negotiating
                transfer.deadline = ProcessInfo.processInfo.systemUptime + 25
                writeFirmware(6, to: peripheral, characteristic: characteristic)
            } else if different {
                endFirmware(error: appText("卡片重启后仍在运行其他固件，可能已回退。", "The Passport restarted into a different firmware, possibly after rollback."))
            } else {
                endFirmware(error: appText("设备未能确认蓝牙 OTA 协议：\(error.localizedDescription)",
                                            "The Passport could not confirm the Bluetooth OTA protocol: \(error.localizedDescription)"))
            }
            return
        }
        if transfer.phase == .negotiating {
            if error == nil {
                transfer.phase = .opening
                transfer.deadline = ProcessInfo.processInfo.systemUptime + 25
                peripheral.openL2CAPChannel(transfer.tier.rawValue)
            } else if transfer.tier == .large {
                // A legacy device recognizes only the original 1 KiB probe.
                transfer.tier = .small
                transfer.deadline = ProcessInfo.processInfo.systemUptime + 25
                writeFirmware(4, to: peripheral, characteristic: characteristic)
            } else {
                beginFirmwareWrite(transfer, peripheral: peripheral, characteristic: characteristic)
            }
            return
        }
        if transfer.phase == .draining {
            if error == nil {
                transfer.phase = .finishing
                transfer.deadline = ProcessInfo.processInfo.systemUptime + 25
                writeFirmware(3, to: peripheral, characteristic: characteristic)
            } else {
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.25) { [weak self, weak transfer, weak peripheral] in
                    guard let self, let transfer, let peripheral, self.firmware === transfer,
                          self.device === peripheral, transfer.phase == .draining else { return }
                    self.writeFirmware(5, to: peripheral, characteristic: characteristic)
                }
            }
            return
        }
        if transfer.phase == .finishing {
            if let error, (error as NSError).domain == CBATTErrorDomain {
                endFirmware(error: error.localizedDescription, disconnect: true)
            } else {
                waitForFirmwareBoot(transfer)
                if error != nil { central.cancelPeripheralConnection(peripheral) }
            }
            return
        }
        if let error { endFirmware(error: error.localizedDescription, disconnect: true); return }
        transfer.deadline = ProcessInfo.processInfo.systemUptime + 25
        if transfer.phase == .starting, let output = transfer.output {
            transfer.phase = .streaming
            output.start()
            return
        }
        let bytes = transfer.image.bytes
        let percent = transfer.offset * 100 / bytes.count
        if percent != transfer.lastPercent {
            transfer.lastPercent = percent
            transfer.report(FirmwareProgress(stage: .sending, percent: percent, firmwareID: transfer.image.hexID, link: transfer.link))
        }
        if transfer.offset == bytes.count {
            transfer.phase = .finishing
            writeFirmware(3, to: peripheral, characteristic: characteristic)
            return
        }
        let payload = min(244, peripheral.maximumWriteValueLength(for: .withoutResponse)) - firmwarePrefix.count - 1
        guard payload > 0 else { endFirmware(error: "Invalid BLE write length", disconnect: true); return }
        let end = min(transfer.offset + payload, bytes.count)
        let chunk = Data(bytes[transfer.offset..<end])
        transfer.phase = .sending
        transfer.offset = end
        writeFirmware(2, chunk, to: peripheral, characteristic: characteristic)
    }

    private func endFirmware(error: String? = nil, disconnect: Bool = false) {
        guard let transfer = firmware else { return }
        let hasUnacknowledgedWrite = firmwareWriteInFlight
        firmware = nil
        transfer.output?.close()
        firmwareTimer?.invalidate()
        firmwareTimer = nil
        transfer.report(FirmwareProgress(stage: error == nil ? .verified : .failed,
                                         firmwareID: transfer.image.hexID, detail: error, link: transfer.link,
                                         bufferBytes: transfer.bufferBytes))
        if disconnect || hasUnacknowledgedWrite {
            if let device { central.cancelPeripheralConnection(device) }
        }
        else { writeNext() }
    }
    private func publishStatus(completed: Bool = false, needsInput: Bool = false) {
        guard connected, !statusUnsupported else { return }
        let disabled = codex == nil
        let latest = syncStatusPacket(active: disabled ? nil : activeTasks,
                                      quotaFailed: disabled ? false : quotaFailed,
                                      completed: false, disabled: disabled)
        guard (!disabled && completed) || latest != lastPublishedStatus else { return }
        lastPublishedStatus = latest
        enqueue([SyncWrite(kind: .status, data: !disabled && completed ?
            syncStatusPacket(active: activeTasks, quotaFailed: quotaFailed, completed: true, needsInput: needsInput) : latest)])
    }

    private func publishAgyStatus(completed: Bool = false, needsInput: Bool = false) {
        guard connected, !agyStatusUnsupported else { return }
        let configured = agy != nil
        let latest = agyStatusPacket(configured: configured, active: configured ? activeAgyTasks : nil, completed: false)
        guard completed || latest != lastPublishedAgyStatus else { return }
        lastPublishedAgyStatus = latest
        enqueue([SyncWrite(kind: .agyStatus, data: completed && configured ?
            agyStatusPacket(configured: true, active: activeAgyTasks, completed: true, needsInput: needsInput) : latest)])
    }

    private func refreshTasks() {
        guard !paused, !taskQuerying else { return }
        taskQuerying = true
        let epoch = generation
        let trackCodex = codex != nil
        let trackAgy = agy != nil
        taskQueue.async { [weak self] in
            guard let self else { return }
            let baseline = self.journalGeneration != epoch
            self.journalGeneration = epoch
            let state = trackCodex ? self.journal.scan(baseline: baseline) : CodexTaskStatus(active: nil)
            let agyState = trackAgy ? self.agyJournal.scan(baseline: baseline) : CodexTaskStatus(active: nil)
            DispatchQueue.main.async {
                self.taskQuerying = false
                guard !self.paused, self.generation == epoch else { return }
                let changed = self.localTasks != state.active || self.localAgyTasks != agyState.active
                self.localTasks = state.active
                self.localAgyTasks = agyState.active
                if self.connected {
                    self.publishStatus(completed: state.completed, needsInput: state.needsInput)
                    self.publishAgyStatus(completed: agyState.completed, needsInput: agyState.needsInput)
                }
                if changed { self.changed?() }
            }
        }
    }

    func refreshRemoteTasks() {
        guard let host = remoteHost, !paused, remoteQuery == nil else { return }
        let cancellation = QueryCancellation()
        remoteQuery = cancellation
        let epoch = generation
        DispatchQueue.global(qos: .utility).async { [weak self] in
            let snapshot = try? readRemoteTaskSnapshot(host: host, cancellation: cancellation)
            DispatchQueue.main.async {
                guard let self, self.remoteQuery === cancellation, self.generation == epoch else { return }
                self.remoteQuery = nil
                let count = self.codex != nil ? snapshot?.active : nil
                let agyCount = self.agy != nil ? snapshot?.agyActive : nil
                let unavailable = snapshot == nil
                let changed = self.remoteTasks != count || self.remoteAgyTasks != agyCount || self.remoteUnavailable != unavailable
                self.remoteTasks = count
                self.remoteAgyTasks = agyCount
                self.remoteUnavailable = unavailable
                let completed: (completed: Bool, needsInput: Bool) = self.codex != nil
                    ? self.remoteCompletion.consume(snapshot)
                    : (completed: false, needsInput: false)
                let agyCompleted: (completed: Bool, needsInput: Bool) = self.agy != nil
                    ? self.remoteAgyCompletion.consume(snapshot?.agyProjection)
                    : (completed: false, needsInput: false)
                if self.connected {
                    self.publishStatus(completed: completed.completed, needsInput: completed.needsInput)
                    self.publishAgyStatus(completed: agyCompleted.completed, needsInput: agyCompleted.needsInput)
                }
                if changed {
                    self.changed?()
                }
            }
        }
    }

    func refreshAgy(forceCredits: Bool = false) {
        guard !paused, !agyQuerying else { return }
        guard let agy else {
            if connected && !agyUnsupported {
                enqueue([SyncWrite(kind: .agyQuota, data: agyQuotaPacket(at: Date(), configured: false, data: nil))])
            }
            publishAgyStatus()
            return
        }
        agyQuerying = true
        let cancellation = QueryCancellation()
        agyQueryCancellation = cancellation
        let epoch = generation
        let now = Date()
        let includeCredits = forceCredits || lastAgyCreditsRead == nil || now.timeIntervalSince(lastAgyCreditsRead!) >= 600
        DispatchQueue.global(qos: .utility).async { [weak self] in
            let outcome = readAntigravityLimits(agy: agy, includeCredits: includeCredits, cancellation: cancellation)
            DispatchQueue.main.async {
                guard let self else { return }
                self.agyQuerying = false
                guard !self.paused, self.generation == epoch, self.agy == agy else { return }
                let date = Date()
                var next = outcome.data
                // 本次 usage 失败但之前有成功快照时，保留窗口并标记失败态。
                if next.usageFailed, let previous = self.latestAgy, previous.windows.contains(where: { $0.minutes > 0 }) {
                    next.windows = previous.windows
                }
                if next.credits != nil {
                    self.lastAgyCreditsRead = date
                } else if !includeCredits, let cachedCredits = self.latestAgy?.credits {
                    next.credits = cachedCredits
                }
                if !next.usageFailed { self.lastAgyRead = date }
                self.latestAgy = next
                if let err = outcome.error {
                    self.agyIssue = ("Gemini 读取失败：\(err.localizedDescription)", "Unable to read Gemini data: \(err.localizedDescription)")
                } else {
                    self.agyIssue = nil
                }
                var payload = outcome.data
                if payload.credits == nil && !includeCredits { payload.credits = next.credits }
                if self.connected && self.characteristic != nil && !self.agyUnsupported {
                    self.enqueue([SyncWrite(kind: .agyQuota, data: agyQuotaPacket(at: date, configured: true, data: payload))])
                }
                self.publishAgyStatus()
                self.changed?()
            }
        }
    }

    func refresh() {
        guard !paused, !querying else { return }
        guard let codex else {
            publishStatus()
            return
        }
        querying = true
        let cancellation = QueryCancellation()
        queryCancellation = cancellation
        let epoch = generation
        DispatchQueue.global(qos: .utility).async { [weak self] in
            let result = Result { try readLimits(codex: codex, cancellation: cancellation) }
            DispatchQueue.main.async {
                guard let self else { return }
                self.querying = false
                guard !self.paused, self.generation == epoch, self.codex == codex else { return }
                switch result {
                case .success(let value):
                    let date = Date(); self.latest = value; self.lastRead = date
                    self.quotaFailed = !value.windows.contains { $0.minutes > 0 }
                    if self.issue?.0.hasPrefix("Codex 读取失败") == true { self.issue = nil }
                    if self.connected && self.characteristic != nil {
                        var packets = [SyncWrite(kind: .quota, data: quotaPacket(at: date,
                            offset: TimeZone.current.secondsFromGMT(for: date) / 60, windows: value.windows))]
                        if !self.resetsUnsupported { packets.append(SyncWrite(kind: .resets, data: resetPacket(at: date, resets: value.resets))) }
                        self.enqueue(packets)
                    }
                    self.publishStatus()
                case .failure(let error):
                    self.quotaFailed = true
                    self.issue = ("Codex 读取失败：\(error.localizedDescription)", "Unable to read Codex data: \(error.localizedDescription)")
                    self.publishStatus()
                }
                self.changed?()
            }
        }
    }
}
