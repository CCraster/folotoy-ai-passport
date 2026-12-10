import CryptoKit
import Foundation

struct FirmwareUpdateError: LocalizedError {
    let errorDescription: String?
    init(_ zh: String, _ en: String) { errorDescription = appText(zh, en) }
}

struct FirmwareImage {
    let bytes: Data
    let id: Data
    var hexID: String { id.map { String(format: "%02x", $0) }.joined() }

    init(url: URL) throws {
        let file = try FileHandle(forReadingFrom: url)
        defer { try? file.close() }
        try self.init(bytes: file.read(upToCount: 3 * 1024 * 1024 + 1) ?? Data())
    }

    init(bytes: Data) throws {
        // Offsets match the ESP32 image header, first segment header and esp_app_desc_t.
        guard bytes.count >= 320, bytes.count <= 3 * 1024 * 1024,
              bytes[0] == 0xe9, bytes[12] == 5, bytes[13] == 0, bytes[23] == 1,
              bytes[32..<36].elementsEqual([0x32, 0x54, 0xcd, 0xab]),
              bytes[48..<53].elementsEqual("ota1-".utf8),
              bytes[80..<97].elementsEqual("folotoy_passport\0".utf8) else {
            throw FirmwareUpdateError("请选择支持 OTA 的 Passport 应用 .bin。", "Select an OTA-compatible Passport application .bin.")
        }
        guard SHA256.hash(data: bytes.dropLast(32)).elementsEqual(bytes.suffix(32)) else {
            throw FirmwareUpdateError("固件 SHA-256 校验失败。", "Firmware SHA-256 validation failed.")
        }
        self.bytes = bytes
        id = Data(bytes[176..<208])
    }
}

struct FirmwareProgress: Codable {
    enum Stage: String, Codable { case preparing, sending, rebooting, staged, verified, failed }
    let stage: Stage
    var percent: Int? = nil
    var firmwareID: String? = nil
    var detail: String? = nil
    var link: String? = nil
    var bufferBytes: Int? = nil
    var terminal: Bool { stage == .staged || stage == .verified || stage == .failed }
    var exitCode: Int32 { stage == .verified ? 0 : stage == .staged ? 3 : 1 }

    func printJSON() {
        if let data = try? JSONEncoder().encode(self) {
            print(String(decoding: data, as: UTF8.self))
            fflush(stdout)
        }
    }

    var message: String {
        switch stage {
        case .preparing: return appText("正在检查固件和连接…", "Checking firmware and connection…")
        case .sending: return appText("正在传输固件 \(percent ?? 0)%", "Sending firmware \(percent ?? 0)%")
        case .rebooting: return appText("正在等待卡片重启并核对固件…", "Waiting for the Passport to restart and verify firmware…")
        case .staged:
            return appText("固件已写入，卡片正在重启。重启后可重新打开设备配置核对。", "Firmware written. Reopen Device Setup after the Passport restarts to verify it.")
        case .verified: return appText("已确认卡片正在运行所选固件。", "The Passport is running the selected firmware.")
        case .failed: return detail ?? appText("固件更新失败。", "Firmware update failed.")
        }
    }
}

struct FirmwareRequest: Codable {
    enum Transport: String, Codable { case ble, wifi }
    let transport: Transport
    let path: String
    var address: String? = nil
    var code: String? = nil
}

// Leave enough time for a 3 MiB transfer over the acknowledged GATT fallback.
let bleFirmwareTimeout: TimeInterval = 20 * 60

// The app already owns the paired BLE connection. Requests and receipts stay in
// a per-command directory owned by the current macOS user.
enum FirmwareCommand {
    static let notification = Notification.Name(appIdentifier + ".firmware-update")

    static func directory(_ id: UUID) -> URL {
        supportURL.appendingPathComponent("firmware-cli").appendingPathComponent(id.uuidString)
    }

    static func run(_ request: FirmwareRequest) throws -> Int32 {
        let record = directory(UUID())
        let files = FileManager.default
        try files.createDirectory(at: record, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
        defer { try? files.removeItem(at: record) }
        try JSONEncoder().encode(request).write(to: record.appendingPathComponent("request.json"), options: .atomic)
        DistributedNotificationCenter.default().postNotificationName(notification, object: record.lastPathComponent,
                                                                       userInfo: nil, deliverImmediately: true)
        var last: Data?
        let started = ProcessInfo.processInfo.systemUptime
        while ProcessInfo.processInfo.systemUptime - started < bleFirmwareTimeout + 60 {
            if let bytes = try? Data(contentsOf: record.appendingPathComponent("result.json")),
               bytes != last {
                let result = try JSONDecoder().decode(FirmwareProgress.self, from: bytes)
                result.printJSON()
                if result.terminal { return result.exitCode }
                last = bytes
            }
            if last == nil && ProcessInfo.processInfo.systemUptime - started >= 10 {
                throw FirmwareUpdateError("请启动支持固件更新的 Passport Sync。", "Open a version of Passport Sync that supports firmware updates.")
            }
            Thread.sleep(forTimeInterval: 0.25)
        }
        throw FirmwareUpdateError("等待结果超时，请核对设备当前固件。", "Timed out waiting for the result. Check the device firmware.")
    }
}

func testFirmwareImage() throws {
    var bytes = Data(repeating: 0, count: 288)
    bytes[0] = 0xe9; bytes[12] = 5; bytes[23] = 1
    bytes.replaceSubrange(32..<36, with: [0x32, 0x54, 0xcd, 0xab])
    bytes.replaceSubrange(48..<53, with: "ota1-".utf8)
    bytes.replaceSubrange(80..<96, with: "folotoy_passport".utf8)
    bytes.replaceSubrange(176..<208, with: Data(repeating: 0xab, count: 32))
    bytes.append(contentsOf: SHA256.hash(data: bytes))
    let image = try FirmwareImage(bytes: bytes)
    precondition(image.hexID == String(repeating: "ab", count: 32))
    bytes[280] ^= 1
    precondition((try? FirmwareImage(bytes: bytes)) == nil)
    precondition((try? FirmwareImage(bytes: Data())) == nil)
    print("Firmware image checks passed: compatibility, identity, and SHA-256.")
}

final class WiFiFirmwareUpdate: NSObject, URLSessionTaskDelegate {
    private let base: URL
    private let code: String?
    private let progress: (FirmwareProgress) -> Void

    private lazy var session: URLSession = {
        let config = URLSessionConfiguration.ephemeral
        config.timeoutIntervalForRequest = 25
        config.timeoutIntervalForResource = 190
        config.connectionProxyDictionary = [:]
        return URLSession(configuration: config, delegate: self, delegateQueue: nil)
    }()

    init(address: String, code: String?, progress: @escaping (FirmwareProgress) -> Void) throws {
        guard let address = BackupWindow.cardAddress(address) else {
            throw FirmwareUpdateError("请输入卡片的局域网 IPv4 地址。", "Enter the Passport’s local IPv4 address.")
        }
        if let code, code.utf8.count != 6 || !code.utf8.allSatisfy({ (48...57).contains($0) }) {
            throw FirmwareUpdateError("访问码须为六位数字。", "Enter a six-digit access code.")
        }
        base = address
        self.code = code
        self.progress = progress
    }

    private func endpoint() async throws -> URL {
        var request = URLRequest(url: code == nil ? base : base.appendingPathComponent("unlock"))
        if let code {
            request.httpMethod = "POST"
            request.httpBody = Data("code=\(code)".utf8)
            request.setValue("application/x-www-form-urlencoded", forHTTPHeaderField: "Content-Type")
        }
        let (_, response) = try await session.data(for: request)
        guard let http = response as? HTTPURLResponse, http.statusCode == 303,
              let location = http.value(forHTTPHeaderField: "Location"),
              let redirected = URL(string: location, relativeTo: base)?.absoluteURL,
              redirected.scheme == base.scheme, redirected.host == base.host, redirected.port == base.port,
              redirected.path == "/", redirected.user == nil, redirected.password == nil,
              let query = URLComponents(url: redirected, resolvingAgainstBaseURL: false)?.queryItems,
              query.count == 1, query[0].name == "k", query[0].value?.utf8.count == 24,
              var endpoint = URLComponents(url: base, resolvingAgainstBaseURL: false) else {
            throw FirmwareUpdateError("请打开卡片的设备配置，核对地址和访问码。", "Open Device Setup on the Passport and check the address and access code.")
        }
        endpoint.path = "/firmware"
        endpoint.queryItems = query
        guard let url = endpoint.url else { throw URLError(.badURL) }
        return url
    }

    private func runningID(at url: URL) async throws -> String {
        let (data, response) = try await session.data(from: url)
        let id = String(decoding: data, as: UTF8.self)
        guard (response as? HTTPURLResponse)?.statusCode == 200, id.utf8.count == 64,
              id.utf8.allSatisfy({ (48...57).contains($0) || (97...102).contains($0) }) else {
            throw FirmwareUpdateError("卡片的 Wi-Fi 固件更新不可用。", "Wi-Fi firmware updates are unavailable on this Passport.")
        }
        return id
    }

    func status() async throws -> String {
        defer { session.finishTasksAndInvalidate() }
        return try await runningID(at: endpoint())
    }

    func upload(_ image: FirmwareImage) async throws -> FirmwareProgress {
        defer { session.finishTasksAndInvalidate() }
        let destination = try await endpoint()
        if try await runningID(at: destination) == image.hexID {
            return FirmwareProgress(stage: .verified, firmwareID: image.hexID)
        }
        var request = URLRequest(url: destination)
        request.httpMethod = "POST"
        request.setValue("application/octet-stream", forHTTPHeaderField: "Content-Type")
        let (data, response) = try await session.upload(for: request, from: image.bytes)
        guard (response as? HTTPURLResponse)?.statusCode == 202 else {
            let reason = String(decoding: data.prefix(120), as: UTF8.self)
            throw FirmwareUpdateError("设备拒绝更新。\(reason)", "The Passport rejected the update. \(reason)")
        }
        return FirmwareProgress(stage: .staged, percent: 100, firmwareID: image.hexID)
    }

    func urlSession(_ session: URLSession, task: URLSessionTask, willPerformHTTPRedirection response: HTTPURLResponse,
                    newRequest request: URLRequest, completionHandler: @escaping (URLRequest?) -> Void) {
        completionHandler(nil)
    }

    func urlSession(_ session: URLSession, task: URLSessionTask, didSendBodyData bytesSent: Int64,
                    totalBytesSent: Int64, totalBytesExpectedToSend: Int64) {
        guard task.originalRequest?.url?.path == "/firmware", totalBytesExpectedToSend > 0 else { return }
        progress(FirmwareProgress(stage: .sending, percent: Int(totalBytesSent * 100 / totalBytesExpectedToSend)))
    }
}
