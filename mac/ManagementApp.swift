import AppKit
import Carbon
import QuartzCore
import ServiceManagement
import Darwin
import UniformTypeIdentifiers

let appIdentifier = "com.craster.passport-sync"
let supportURL = FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent("Library/Application Support/Passport Sync")
let appVersion = Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String ?? "development"
let sourceCommit = Bundle.main.object(forInfoDictionaryKey: "PassportSourceCommit") as? String ?? "unknown"

private extension MenuBarDisplayStyle {
    var title: String {
        switch self {
        case .stacked: return appText("双行数值", "Dual-line numbers")
        case .bars: return appText("迷你进度条", "Mini progress bars")
        case .iconOnly: return appText("仅图标", "Icon only")
        }
    }
}

// 用纯 NSView 承载毛玻璃图标按钮并归零 alignmentRectInsets，彻底避免不同 SF Symbol 外扩边距导致按钮高宽不一致。
private final class GlassIconButton: NSView {
    private let iconView = NSImageView()
    private weak var target: AnyObject?
    private let action: Selector
    var isEnabled = true {
        didSet { alphaValue = isEnabled ? 1.0 : 0.4 }
    }

    init(symbol: String, toolTip: String, target: AnyObject, action: Selector) {
        self.target = target
        self.action = action
        super.init(frame: NSRect(x: 0, y: 0, width: 26, height: 26))
        self.toolTip = toolTip
        wantsLayer = true
        layer?.cornerRadius = 7
        layer?.backgroundColor = NSColor(white: 1, alpha: 0.10).cgColor
        layer?.borderWidth = 1
        layer?.borderColor = NSColor(white: 1, alpha: 0.14).cgColor
        let config = NSImage.SymbolConfiguration(pointSize: 12, weight: .medium)
        iconView.image = NSImage(systemSymbolName: symbol, accessibilityDescription: toolTip)?.withSymbolConfiguration(config)
        iconView.contentTintColor = .labelColor
        iconView.translatesAutoresizingMaskIntoConstraints = false
        addSubview(iconView)
        translatesAutoresizingMaskIntoConstraints = false
        NSLayoutConstraint.activate([
            widthAnchor.constraint(equalToConstant: 26),
            heightAnchor.constraint(equalToConstant: 26),
            iconView.centerXAnchor.constraint(equalTo: centerXAnchor),
            iconView.centerYAnchor.constraint(equalTo: centerYAnchor),
        ])
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }
    override var intrinsicContentSize: NSSize { NSSize(width: 26, height: 26) }
    override var alignmentRectInsets: NSEdgeInsets { NSEdgeInsetsZero }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    override func mouseDown(with event: NSEvent) {
        guard isEnabled else { return }
        layer?.backgroundColor = NSColor(white: 1, alpha: 0.24).cgColor
    }

    override func mouseUp(with event: NSEvent) {
        layer?.backgroundColor = NSColor(white: 1, alpha: 0.10).cgColor
        guard isEnabled else { return }
        let point = convert(event.locationInWindow, from: nil)
        if bounds.contains(point), let target {
            NSApp.sendAction(action, to: target, from: self)
        }
    }
}

private func isCodexExecutable(_ path: String) -> Bool {
    guard path.hasPrefix("/") else { return false }
    let file = URL(fileURLWithPath: path).resolvingSymlinksInPath()
    let attributes = try? file.resourceValues(forKeys: [.isRegularFileKey])
    return attributes?.isRegularFile == true && FileManager.default.isExecutableFile(atPath: file.path)
}

private func defaultCodexExecutable() -> String? {
    let home = FileManager.default.homeDirectoryForCurrentUser
    let path = ProcessInfo.processInfo.environment["PATH"] ?? ""
    let candidates = path.split(separator: ":").map { String($0) + "/codex" } + [
        "/opt/homebrew/bin/codex", "/usr/local/bin/codex", home.appendingPathComponent(".local/bin/codex").path,
    ]
    return candidates.first(where: isCodexExecutable)
}

func loginState() -> String {
    switch SMAppService.mainApp.status {
    case .enabled: return appText("已开启", "On")
    case .requiresApproval: return appText("等待系统允许", "Awaiting system approval")
    case .notRegistered: return appText("已关闭", "Off")
    case .notFound: return appText("找不到登录启动项", "Login item not found")
    @unknown default: return appText("状态未知", "Unknown")
    }
}

final class ManagementApp: NSObject, NSApplicationDelegate, NSWindowDelegate, NSMenuDelegate {
    private var engine: PassportSync!
    private var window: NSWindow!
    private var statusItem: NSStatusItem!
    private var statusMenu: NSMenu!
    private var popoverPanel: NSPanel!
    private var popoverSurface: NSVisualEffectView?
    private var popoverGlobalMonitor: Any?
    private var popoverLocalMonitor: Any?
    private var popoverOpen = false
    private var popoverAnimationID = 0
    private var popoverConnectionLabel = NSTextField(labelWithString: "—")
    private var popoverCodexCard: NSStackView?
    private var popoverCodexTaskLabel = NSTextField(labelWithString: "")
    private var popoverCodexRowsStack = NSStackView()
    private var popoverCodexRows: [WindowRow] = []
    private var popoverCodexEmptyLabel = NSTextField(labelWithString: "")
    private var popoverResetLabel = NSTextField(labelWithString: "")
    private var popoverGeminiCard: NSStackView?
    private var popoverGeminiTaskLabel = NSTextField(labelWithString: "")
    private var popoverGeminiRowsStack = NSStackView()
    private var popoverGeminiRows: [WindowRow] = []
    private var popoverGeminiEmptyLabel = NSTextField(labelWithString: "")
    private var popoverCreditsLabel = NSTextField(labelWithString: "")
    private var popoverFooterLabel = NSTextField(labelWithString: "")
    private var popoverErrorLabel = NSTextField(wrappingLabelWithString: "")
    private var popoverSyncButton: GlassIconButton?
    private var backupWindow: BackupWindow?
    private final class WindowRow {
        let container: NSStackView
        let titleLabel = NSTextField(labelWithString: "")
        let percentLabel = NSTextField(labelWithString: "")
        let meter = QuotaMeter()

        init() {
            titleLabel.font = .systemFont(ofSize: 12)
            titleLabel.textColor = .secondaryLabelColor
            titleLabel.lineBreakMode = .byTruncatingTail
            percentLabel.font = .monospacedDigitSystemFont(ofSize: 14, weight: .semibold)
            percentLabel.textColor = accent
            percentLabel.alignment = .right
            percentLabel.setContentHuggingPriority(.required, for: .horizontal)
            percentLabel.setContentCompressionResistancePriority(.required, for: .horizontal)
            meter.heightAnchor.constraint(equalToConstant: 5).isActive = true
            let header = PassportUI.row([titleLabel, NSView(), percentLabel], spacing: 8)
            container = PassportUI.column([header, meter], spacing: 5)
            header.widthAnchor.constraint(equalTo: container.widthAnchor).isActive = true
            meter.widthAnchor.constraint(equalTo: container.widthAnchor).isActive = true
        }
    }

    private var mainStack: NSStackView?
    private var codexCardView: NSStackView?
    private var geminiCardView: NSStackView?
    private var taskLabel = NSTextField(labelWithString: "—")
    private var agyTaskLabel = NSTextField(labelWithString: "—")
    private var connectionLabel = NSTextField(labelWithString: "—")
    private var syncLabel = NSTextField(labelWithString: "—")
    private var codexRows: [WindowRow] = []
    private var codexEmptyLabel = NSTextField(labelWithString: "")
    private var resetLabel = NSTextField(labelWithString: "—")
    private var expiryLabel = NSTextField(wrappingLabelWithString: "")
    private var nextExpiryLabel = NSTextField(labelWithString: "")
    private var agyRows: [WindowRow] = []
    private var agyEmptyLabel = NSTextField(labelWithString: "")
    private var agyCreditsLabel = NSTextField(labelWithString: "—")
    private var agyCreditsNote = NSTextField(labelWithString: "")
    private var loginSwitch: NSSwitch!
    private var errorLabel = NSTextField(wrappingLabelWithString: "")
    private var runtimeLabel = NSTextField(labelWithString: "")
    private var pauseButton: NSButton!
    private var syncButton: NSButton!
    private var lastDiagnostic = ""
    private var lockFD: Int32 = -1
    private var terminateSignal: DispatchSourceSignal?
    private var firmwareOperation: UUID?
    private var firmwareProgress: FirmwareProgress?

    func applicationDidFinishLaunching(_ notification: Notification) {
        do {
            try FileManager.default.createDirectory(at: supportURL, withIntermediateDirectories: true)
            lockFD = open(supportURL.appendingPathComponent("app.lock").path, O_CREAT | O_RDWR | O_CLOEXEC, 0o600)
            guard lockFD >= 0 else { throw POSIXError(.EACCES) }
            guard flock(lockFD, LOCK_EX | LOCK_NB) == 0 else {
                DistributedNotificationCenter.default().postNotificationName(Notification.Name(appIdentifier + ".show"), object: nil)
                NSApp.terminate(nil); return
            }
            let savedCodex = resolveSavedCodexPath()
            let savedAgy = resolveSavedAgyPath()
            var codex = savedCodex
            let hasExplicitCodexOff = UserDefaults.standard.string(forKey: "codexPath") == ""
            let needsSetup = codex == nil && savedAgy == nil && !hasExplicitCodexOff
            if needsSetup {
                NSApp.setActivationPolicy(.regular)
                NSApp.activate(ignoringOtherApps: true)
                codex = requestCodexPath()
                if codex == nil && savedAgy == nil {
                    NSApp.terminate(nil); return
                }
            }
            buildWindow()
            configureSync(codex, agy: savedAgy)
            signal(SIGTERM, SIG_IGN)
            terminateSignal = DispatchSource.makeSignalSource(signal: SIGTERM, queue: .main)
            terminateSignal?.setEventHandler { NSApp.terminate(nil) }
            terminateSignal?.resume()
            buildMenu()
            DistributedNotificationCenter.default().addObserver(self, selector: #selector(showWindow), name: Notification.Name(appIdentifier + ".show"), object: nil)
            DistributedNotificationCenter.default().addObserver(self, selector: #selector(receiveFirmwareCommand(_:)),
                                                                 name: FirmwareCommand.notification, object: nil,
                                                                 suspensionBehavior: .deliverImmediately)
            update()
            let login = NSAppleEventManager.shared().currentAppleEvent?
                .paramDescriptor(forKeyword: keyAEPropData)?.enumCodeValue == keyAELaunchedAsLogInItem
            if !CommandLine.arguments.contains("--background") && !login { showWindow() }
        } catch { alert(error.localizedDescription); NSApp.terminate(nil) }
    }

    private func requestCodexPath(current: String? = nil) -> String? {
        let field = NSTextField(string: current ?? defaultCodexExecutable() ?? "")
        field.placeholderString = "/opt/homebrew/bin/codex"
        field.setAccessibilityLabel(appText("Codex CLI 路径", "Codex CLI path"))
        let instructions = appText("填写 Codex CLI 完整路径以同步 Codex 额度、重置卡与任务；留空关闭 Codex 同步。", "Enter the full path to the Codex CLI to sync Codex quota, reset cards and tasks. Leave empty to disable.")
        var detail = instructions
        while PassportDialog(title: appText("连接 Codex CLI", "Connect Codex CLI"), detail: detail, content: field, confirm: appText("保存", "Save"), cancel: appText("取消", "Cancel")).run() {
            let path = field.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
            if path.isEmpty || isCodexExecutable(path) { return path }
            detail = appText("该位置没有可执行文件。\n\(instructions)", "No executable was found at that path.\n\(instructions)")
        }
        return nil
    }

    private func resolveSavedCodexPath() -> String? {
        if let saved = UserDefaults.standard.string(forKey: "codexPath") {
            return saved.isEmpty ? nil : (isCodexExecutable(saved) ? saved : nil)
        }
        return defaultCodexExecutable()
    }

    private func resolveSavedAgyPath() -> String? {
        if let saved = UserDefaults.standard.string(forKey: "agyPath") {
            return saved.isEmpty ? nil : (isCodexExecutable(saved) ? saved : nil)
        }
        return defaultAntigravityExecutable()
    }

    private func configureSync(_ codex: String?, agy: String? = nil) {
        engine?.changed = nil
        engine?.stop()
        if let codex { UserDefaults.standard.set(codex, forKey: "codexPath") }
        engine = PassportSync(codex: codex, agy: agy ?? resolveSavedAgyPath())
        engine.changed = { [weak self] in self?.update() }
    }

    private func divider(horizontal: Bool, translucent: Bool = false) -> NSView {
        let line = NSView()
        line.wantsLayer = true
        line.layer?.backgroundColor = (translucent ? NSColor(white: 1, alpha: 0.12) : PassportUI.border).cgColor
        if horizontal { line.heightAnchor.constraint(equalToConstant: 1).isActive = true }
        else { line.widthAnchor.constraint(equalToConstant: 1).isActive = true }
        return line
    }

    // 同一服务的额度、补充资源与进行中任务聚合在一张宽卡内，保持就近归属。
    private func serviceCard(title: String, taskBadge: NSTextField, left: [NSView], right: [NSView],
                             rows: [WindowRow], bodyMinHeight: CGFloat) -> NSStackView {
        taskBadge.font = .monospacedDigitSystemFont(ofSize: 12, weight: .medium)
        taskBadge.textColor = .secondaryLabelColor
        taskBadge.lineBreakMode = .byTruncatingMiddle
        taskBadge.widthAnchor.constraint(lessThanOrEqualToConstant: 360).isActive = true
        let titleRow = PassportUI.row([
            PassportUI.label(title, size: 15, color: .labelColor, weight: .semibold),
            NSView(),
            taskBadge,
        ])
        let hLine = divider(horizontal: true)
        let leftColumn = PassportUI.column(left, spacing: 10)
        let rightColumn = PassportUI.column(right, spacing: 8)
        let vLine = divider(horizontal: false)
        let bodyRow = PassportUI.row([leftColumn, vLine, rightColumn], spacing: 18)
        bodyRow.alignment = .top
        let card = PassportUI.card([titleRow, hLine, bodyRow], inset: 16)
        card.spacing = 12
        titleRow.widthAnchor.constraint(equalTo: card.widthAnchor, constant: -32).isActive = true
        hLine.widthAnchor.constraint(equalTo: card.widthAnchor, constant: -32).isActive = true
        bodyRow.widthAnchor.constraint(equalTo: card.widthAnchor, constant: -32).isActive = true
        leftColumn.widthAnchor.constraint(equalTo: rightColumn.widthAnchor).isActive = true
        for row in rows {
            row.container.widthAnchor.constraint(equalTo: leftColumn.widthAnchor).isActive = true
        }
        vLine.heightAnchor.constraint(equalTo: bodyRow.heightAnchor).isActive = true
        bodyRow.heightAnchor.constraint(greaterThanOrEqualToConstant: bodyMinHeight).isActive = true
        return card
    }

    private func buildWindow() {
        taskLabel = NSTextField(labelWithString: "—")
        agyTaskLabel = NSTextField(labelWithString: "—")
        connectionLabel = NSTextField(labelWithString: "—")
        syncLabel = NSTextField(labelWithString: "—")
        codexRows = [WindowRow(), WindowRow()]
        codexEmptyLabel = NSTextField(labelWithString: "")
        codexEmptyLabel.font = .systemFont(ofSize: 12); codexEmptyLabel.textColor = .secondaryLabelColor
        resetLabel = NSTextField(labelWithString: "—")
        expiryLabel = NSTextField(wrappingLabelWithString: "")
        nextExpiryLabel = NSTextField(labelWithString: "")
        agyRows = [WindowRow(), WindowRow()]
        agyEmptyLabel = NSTextField(labelWithString: "")
        agyEmptyLabel.font = .systemFont(ofSize: 12); agyEmptyLabel.textColor = .secondaryLabelColor
        agyCreditsLabel = NSTextField(labelWithString: "—")
        agyCreditsNote = NSTextField(labelWithString: "")
        errorLabel = NSTextField(wrappingLabelWithString: "")
        runtimeLabel = NSTextField(labelWithString: "")
        window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 660, height: 590),
                          styleMask: [.titled, .closable, .miniaturizable], backing: .buffered, defer: false)
        window.title = "Passport Sync"; window.delegate = self; window.isReleasedWhenClosed = false
        window.titleVisibility = .hidden
        PassportUI.style(window)
        window.center()
        let content = window.contentView!
        let stack = PassportUI.column([], spacing: 14)
        mainStack = stack
        stack.translatesAutoresizingMaskIntoConstraints = false; content.addSubview(stack)
        NSLayoutConstraint.activate([stack.leadingAnchor.constraint(equalTo: content.leadingAnchor, constant: 26),
            stack.trailingAnchor.constraint(equalTo: content.trailingAnchor, constant: -26),
            stack.topAnchor.constraint(equalTo: content.topAnchor, constant: 16)])
        let mark = NSImageView(image: NSImage(size: NSSize(width: 40, height: 40), flipped: false) { rect in
            drawPassportMark(in: rect.insetBy(dx: 2, dy: 2), color: accent); return true
        })
        mark.widthAnchor.constraint(equalToConstant: 40).isActive = true
        mark.heightAnchor.constraint(equalToConstant: 40).isActive = true
        connectionLabel.font = .systemFont(ofSize: 12, weight: .medium)
        connectionLabel.textColor = accent
        let heading = PassportUI.row([mark, PassportUI.column([PassportUI.label("Passport Sync", size: 25, color: .labelColor), PassportUI.label("FoloToy AI Passport", size: 11)], spacing: 3), NSView(), connectionLabel])
        stack.addArrangedSubview(heading); heading.widthAnchor.constraint(equalTo: stack.widthAnchor).isActive = true

        resetLabel.font = .monospacedDigitSystemFont(ofSize: 30, weight: .medium); resetLabel.textColor = .labelColor
        nextExpiryLabel.font = .systemFont(ofSize: 12); nextExpiryLabel.textColor = .labelColor
        expiryLabel.font = .systemFont(ofSize: 11); expiryLabel.textColor = .secondaryLabelColor
        expiryLabel.maximumNumberOfLines = 2
        let codexCard = serviceCard(
            title: "Codex",
            taskBadge: taskLabel,
            left: [PassportUI.label(appText("剩余额度", "QUOTA LEFT"), size: 11), codexRows[0].container, codexRows[1].container, codexEmptyLabel],
            right: [PassportUI.label(appText("可用重置卡", "RESET CARDS"), size: 11), resetLabel, nextExpiryLabel, expiryLabel],
            rows: codexRows,
            bodyMinHeight: 112
        )
        codexCardView = codexCard
        stack.addArrangedSubview(codexCard); codexCard.widthAnchor.constraint(equalTo: stack.widthAnchor).isActive = true

        agyCreditsLabel.font = .monospacedDigitSystemFont(ofSize: 30, weight: .medium); agyCreditsLabel.textColor = .labelColor
        agyCreditsNote.font = .systemFont(ofSize: 11); agyCreditsNote.textColor = .secondaryLabelColor
        let geminiCard = serviceCard(
            title: "Gemini",
            taskBadge: agyTaskLabel,
            left: [PassportUI.label(appText("剩余额度", "QUOTA LEFT"), size: 11), agyRows[0].container, agyRows[1].container, agyEmptyLabel],
            right: [PassportUI.label(appText("AI 点数", "AI CREDITS"), size: 11), agyCreditsLabel, agyCreditsNote],
            rows: agyRows,
            bodyMinHeight: 96
        )
        geminiCardView = geminiCard
        stack.addArrangedSubview(geminiCard); geminiCard.widthAnchor.constraint(equalTo: stack.widthAnchor).isActive = true

        syncButton = PassportUI.button(appText("立即同步", "Sync Now"), self, #selector(syncNow), primary: true)
        pauseButton = PassportUI.button(appText("暂停同步", "Pause Sync"), self, #selector(togglePause))
        syncLabel.font = .monospacedDigitSystemFont(ofSize: 11, weight: .regular); syncLabel.textColor = .secondaryLabelColor
        let actions = PassportUI.row([syncButton, pauseButton, NSView(), syncLabel], spacing: 10)
        stack.addArrangedSubview(actions); actions.widthAnchor.constraint(equalTo: stack.widthAnchor).isActive = true

        errorLabel.font = .systemFont(ofSize: 12); errorLabel.textColor = .systemOrange
        errorLabel.maximumNumberOfLines = 2; stack.addArrangedSubview(errorLabel)
        errorLabel.widthAnchor.constraint(equalTo: stack.widthAnchor).isActive = true
        runtimeLabel.font = .systemFont(ofSize: 11); runtimeLabel.textColor = .tertiaryLabelColor
        let setup = PassportUI.button(appText("设备配置…", "Device Setup…"), self, #selector(showDeviceSetup))
        let firmware = PassportUI.button(appText("固件更新…", "Firmware Update…"), self, #selector(showFirmwareUpdate))
        let settings = PassportUI.button(appText("应用设置…", "App Settings…"), self, #selector(showAppSettings))
        let footer = PassportUI.row([runtimeLabel, NSView(), firmware, setup, settings])
        stack.addArrangedSubview(footer); footer.widthAnchor.constraint(equalTo: stack.widthAnchor).isActive = true
    }
    private func command(_ title: String, _ symbol: String, _ action: Selector) -> NSMenuItem {
        let item = NSMenuItem(title: title, action: action, keyEquivalent: "")
        item.target = self
        item.image = NSImage(systemSymbolName: symbol, accessibilityDescription: nil)
        return item
    }

    private func managementMenu() -> NSMenuItem {
        let title = appText("管理", "Management")
        let item = NSMenuItem(title: title, action: nil, keyEquivalent: "")
        let submenu = NSMenu(title: title)
        submenu.items = [
            command(appText("诊断信息", "Diagnostics"), "waveform.path", #selector(diagnostics)),
            .separator(),
            command(appText("停用后台", "Disable Background Sync"), "stop.circle", #selector(stopApp)),
            command(appText("卸载…", "Uninstall…"), "trash", #selector(uninstall)),
        ]
        item.submenu = submenu
        return item
    }

    private func buildMenu() {
        statusItem = NSStatusBar.system.statusItem(withLength: NSStatusItem.variableLength)
        if let button = statusItem.button {
            button.image = passportMenuSymbol()
            button.imagePosition = .imageOnly
            button.target = self
            button.action = #selector(statusItemClicked(_:))
            button.sendAction(on: [.leftMouseUp, .rightMouseUp])
        }
        statusMenu = NSMenu()
        statusMenu.delegate = self
        menuNeedsUpdate(statusMenu)
        buildPopover()
    }

    private func popoverIconButton(symbol: String, toolTip: String, action: Selector) -> GlassIconButton {
        GlassIconButton(symbol: symbol, toolTip: toolTip, target: self, action: action)
    }

    // 生成九宫格圆角蒙版供 NSVisualEffectView 裁切底层模糊与阴影，彻底消除无边框窗口的 1px 直角外框。
    private func roundedMaskImage(cornerRadius: CGFloat) -> NSImage {
        let edge = cornerRadius * 2 + 2
        let image = NSImage(size: NSSize(width: edge, height: edge), flipped: false) { rect in
            NSColor.black.setFill()
            NSBezierPath(roundedRect: rect, xRadius: cornerRadius, yRadius: cornerRadius).fill()
            return true
        }
        image.capInsets = NSEdgeInsets(top: cornerRadius, left: cornerRadius, bottom: cornerRadius, right: cornerRadius)
        image.resizingMode = .stretch
        return image
    }

    // 围绕顶部中心缩放的 3D 变换（不改变 layer.anchorPoint，避免与 AutoLayout frame 冲突）。
    private func topAnchoredScaleTransform(_ scale: CGFloat, bounds: CGRect) -> CATransform3D {
        let cx = bounds.midX
        let topY = bounds.maxY
        var t = CATransform3DIdentity
        t = CATransform3DTranslate(t, cx, topY, 0)
        t = CATransform3DScale(t, scale, scale, 1)
        t = CATransform3DTranslate(t, -cx, -topY, 0)
        return t
    }

    // 左键状态栏图标弹出的烟熏毛玻璃圆角浮窗：保留 macOS 原生背景模糊质感，同时通过深色半透明压底保证白底网页上也清晰可读。
    private func buildPopover() {
        let wasShown = popoverOpen
        closePopover(animated: false)
        let panel = NSPanel(contentRect: NSRect(x: 0, y: 0, width: 340, height: 320),
                            styleMask: [.borderless, .nonactivatingPanel], backing: .buffered, defer: false)
        panel.isOpaque = false
        panel.backgroundColor = .clear
        panel.hasShadow = true
        panel.level = .statusBar
        panel.collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary, .transient]
        panel.hidesOnDeactivate = false
        panel.isReleasedWhenClosed = false
        panel.appearance = NSAppearance(named: .darkAqua)

        popoverConnectionLabel = NSTextField(labelWithString: "—")
        popoverConnectionLabel.font = .systemFont(ofSize: 11, weight: .medium)
        popoverConnectionLabel.textColor = accent
        popoverCodexTaskLabel = NSTextField(labelWithString: "")
        popoverCodexTaskLabel.font = .monospacedDigitSystemFont(ofSize: 11, weight: .medium)
        popoverCodexTaskLabel.textColor = .secondaryLabelColor
        popoverCodexRowsStack = PassportUI.column([], spacing: 8)
        popoverCodexRows = [WindowRow(), WindowRow()]
        popoverCodexEmptyLabel = NSTextField(labelWithString: "")
        popoverCodexEmptyLabel.font = .systemFont(ofSize: 11)
        popoverCodexEmptyLabel.textColor = .secondaryLabelColor
        popoverResetLabel = NSTextField(labelWithString: "")
        popoverResetLabel.font = .systemFont(ofSize: 11)
        popoverResetLabel.textColor = .secondaryLabelColor

        popoverGeminiTaskLabel = NSTextField(labelWithString: "")
        popoverGeminiTaskLabel.font = .monospacedDigitSystemFont(ofSize: 11, weight: .medium)
        popoverGeminiTaskLabel.textColor = .secondaryLabelColor
        popoverGeminiRowsStack = PassportUI.column([], spacing: 8)
        popoverGeminiRows = [WindowRow(), WindowRow()]
        popoverGeminiEmptyLabel = NSTextField(labelWithString: "")
        popoverGeminiEmptyLabel.font = .systemFont(ofSize: 11)
        popoverGeminiEmptyLabel.textColor = .secondaryLabelColor
        popoverCreditsLabel = NSTextField(labelWithString: "")
        popoverCreditsLabel.font = .systemFont(ofSize: 11)
        popoverCreditsLabel.textColor = .secondaryLabelColor

        popoverFooterLabel = NSTextField(labelWithString: "")
        popoverFooterLabel.font = .monospacedDigitSystemFont(ofSize: 11, weight: .regular)
        popoverFooterLabel.textColor = .secondaryLabelColor
        popoverErrorLabel = NSTextField(wrappingLabelWithString: "")
        popoverErrorLabel.font = .systemFont(ofSize: 11)
        popoverErrorLabel.textColor = .systemOrange
        popoverErrorLabel.maximumNumberOfLines = 2

        let syncBtn = popoverIconButton(symbol: "arrow.clockwise", toolTip: appText("立即同步", "Sync Now"), action: #selector(syncNow))
        popoverSyncButton = syncBtn
        let moreBtn = popoverIconButton(symbol: "ellipsis", toolTip: appText("更多操作", "More actions"), action: #selector(showPopoverMenu(_:)))
        let header = PassportUI.row([
            PassportUI.label("Passport Sync", size: 13, color: .labelColor, weight: .semibold),
            popoverConnectionLabel,
            NSView(),
            syncBtn,
            moreBtn,
        ], spacing: 6)

        let contentWidth: CGFloat = 316
        let innerCardWidth: CGFloat = contentWidth - 24

        func compactCard(title: String, taskBadge: NSTextField, rowsStack: NSStackView,
                         rows: [WindowRow], extraLabel: NSTextField) -> NSStackView {
            let head = PassportUI.row([
                PassportUI.label(title, size: 13, color: .labelColor, weight: .semibold),
                NSView(),
                taskBadge,
            ], spacing: 8)
            let sep = divider(horizontal: true, translucent: true)
            let card = PassportUI.card([head, rowsStack, sep, extraLabel], inset: 12)
            card.spacing = 8
            card.layer?.cornerRadius = 12
            card.layer?.backgroundColor = NSColor(white: 1, alpha: 0.065).cgColor
            card.layer?.borderColor = NSColor(white: 1, alpha: 0.13).cgColor
            head.widthAnchor.constraint(equalToConstant: innerCardWidth).isActive = true
            rowsStack.widthAnchor.constraint(equalToConstant: innerCardWidth).isActive = true
            sep.widthAnchor.constraint(equalToConstant: innerCardWidth).isActive = true
            extraLabel.widthAnchor.constraint(equalToConstant: innerCardWidth).isActive = true
            for row in rows {
                row.container.widthAnchor.constraint(equalToConstant: innerCardWidth).isActive = true
            }
            return card
        }

        let codexCard = compactCard(title: "Codex", taskBadge: popoverCodexTaskLabel,
                                    rowsStack: popoverCodexRowsStack, rows: popoverCodexRows,
                                    extraLabel: popoverResetLabel)
        popoverCodexCard = codexCard
        let geminiCard = compactCard(title: "Gemini", taskBadge: popoverGeminiTaskLabel,
                                     rowsStack: popoverGeminiRowsStack, rows: popoverGeminiRows,
                                     extraLabel: popoverCreditsLabel)
        popoverGeminiCard = geminiCard

        let openMain = NSButton(title: appText("打开主窗口 ↗", "Open Window ↗"), target: self, action: #selector(openMainWindowFromPopover))
        openMain.isBordered = false
        openMain.font = .systemFont(ofSize: 11, weight: .medium)
        openMain.contentTintColor = accent
        let footer = PassportUI.row([popoverFooterLabel, NSView(), openMain], spacing: 8)

        let container = PassportUI.column([header, codexCard, geminiCard, popoverErrorLabel, footer], spacing: 10)
        container.translatesAutoresizingMaskIntoConstraints = false
        let rootView = NSView()
        rootView.wantsLayer = true
        rootView.layer?.backgroundColor = NSColor.clear.cgColor

        let surface = NSVisualEffectView()
        surface.translatesAutoresizingMaskIntoConstraints = false
        surface.material = .hudWindow
        surface.blendingMode = .behindWindow
        surface.state = .active
        surface.maskImage = roundedMaskImage(cornerRadius: 14)
        surface.wantsLayer = true

        // 叠一层半透明烟熏深色压底与玻璃高光描边：既有毛玻璃通透感，又避免浅色桌面透白发灰。
        let tintLayer = NSView()
        tintLayer.translatesAutoresizingMaskIntoConstraints = false
        tintLayer.wantsLayer = true
        tintLayer.layer?.backgroundColor = NSColor(srgbRed: 0.055, green: 0.062, blue: 0.070, alpha: 0.70).cgColor
        tintLayer.layer?.cornerRadius = 14
        tintLayer.layer?.borderWidth = 1
        tintLayer.layer?.borderColor = NSColor(white: 1, alpha: 0.16).cgColor
        surface.addSubview(tintLayer)
        surface.addSubview(container)
        rootView.addSubview(surface)
        NSLayoutConstraint.activate([
            surface.leadingAnchor.constraint(equalTo: rootView.leadingAnchor),
            surface.trailingAnchor.constraint(equalTo: rootView.trailingAnchor),
            surface.topAnchor.constraint(equalTo: rootView.topAnchor),
            surface.bottomAnchor.constraint(equalTo: rootView.bottomAnchor),
            tintLayer.leadingAnchor.constraint(equalTo: surface.leadingAnchor),
            tintLayer.trailingAnchor.constraint(equalTo: surface.trailingAnchor),
            tintLayer.topAnchor.constraint(equalTo: surface.topAnchor),
            tintLayer.bottomAnchor.constraint(equalTo: surface.bottomAnchor),
            container.leadingAnchor.constraint(equalTo: surface.leadingAnchor, constant: 12),
            container.trailingAnchor.constraint(equalTo: surface.trailingAnchor, constant: -12),
            container.topAnchor.constraint(equalTo: surface.topAnchor, constant: 12),
            container.bottomAnchor.constraint(equalTo: surface.bottomAnchor, constant: -12),
            container.widthAnchor.constraint(equalToConstant: contentWidth),
            header.widthAnchor.constraint(equalTo: container.widthAnchor),
            codexCard.widthAnchor.constraint(equalTo: container.widthAnchor),
            geminiCard.widthAnchor.constraint(equalTo: container.widthAnchor),
            popoverErrorLabel.widthAnchor.constraint(equalTo: container.widthAnchor),
            footer.widthAnchor.constraint(equalTo: container.widthAnchor),
        ])

        panel.contentView = rootView
        popoverPanel = panel
        popoverSurface = surface
        if wasShown, let button = statusItem?.button {
            showPopover(relativeTo: button)
        }
    }

    private func targetPopoverFrame(relativeTo button: NSStatusBarButton) -> NSRect {
        guard let panel = popoverPanel, let rootView = panel.contentView else { return .zero }
        rootView.layoutSubtreeIfNeeded()
        let fitting = rootView.fittingSize
        let size = NSSize(width: max(340, ceil(fitting.width)), height: max(120, ceil(fitting.height)))
        guard let buttonWindow = button.window else {
            return NSRect(origin: panel.frame.origin, size: size)
        }
        let buttonRect = buttonWindow.convertToScreen(button.convert(button.bounds, to: nil))
        let screenFrame = (buttonWindow.screen ?? NSScreen.main)?.visibleFrame ?? NSRect(x: 0, y: 0, width: 1440, height: 900)
        let rawX = round(buttonRect.midX - size.width / 2)
        let x = min(max(rawX, screenFrame.minX + 8), screenFrame.maxX - size.width - 8)
        let y = round(buttonRect.minY - size.height - 4)
        return NSRect(origin: NSPoint(x: x, y: y), size: size)
    }

    private func positionPopover(relativeTo button: NSStatusBarButton) {
        let frame = targetPopoverFrame(relativeTo: button)
        guard frame.width > 0 else { return }
        popoverPanel?.setFrame(frame, display: true)
        popoverPanel?.invalidateShadow()
    }

    private func showPopover(relativeTo button: NSStatusBarButton) {
        popoverOpen = true
        popoverAnimationID += 1
        updatePopover()
        let finalFrame = targetPopoverFrame(relativeTo: button)
        popoverPanel.setFrame(finalFrame, display: true)
        popoverPanel.invalidateShadow()
        popoverPanel.alphaValue = 0
        popoverPanel.orderFrontRegardless()
        if let layer = popoverSurface?.layer {
            layer.removeAllAnimations()
            layer.transform = CATransform3DIdentity
            let from = topAnchoredScaleTransform(0.95, bounds: layer.bounds)
            let spring = CASpringAnimation(keyPath: "transform")
            spring.fromValue = NSValue(caTransform3D: from)
            spring.toValue = NSValue(caTransform3D: CATransform3DIdentity)
            spring.stiffness = 420
            spring.damping = 30
            spring.mass = 0.85
            spring.duration = spring.settlingDuration
            layer.add(spring, forKey: "popoverOpen")
        }
        NSAnimationContext.runAnimationGroup { context in
            context.duration = 0.14
            context.timingFunction = CAMediaTimingFunction(name: .easeOut)
            popoverPanel.animator().alphaValue = 1
        }
        installPopoverMonitors()
    }

    private func closePopover(animated: Bool = true) {
        popoverOpen = false
        removePopoverMonitors()
        guard let panel = popoverPanel, panel.isVisible else { return }
        popoverAnimationID += 1
        let token = popoverAnimationID
        guard animated else {
            popoverSurface?.layer?.removeAllAnimations()
            popoverSurface?.layer?.transform = CATransform3DIdentity
            panel.orderOut(nil)
            panel.alphaValue = 1
            return
        }
        if let layer = popoverSurface?.layer {
            let to = topAnchoredScaleTransform(0.97, bounds: layer.bounds)
            let scale = CABasicAnimation(keyPath: "transform")
            scale.fromValue = NSValue(caTransform3D: CATransform3DIdentity)
            scale.toValue = NSValue(caTransform3D: to)
            scale.duration = 0.12
            scale.timingFunction = CAMediaTimingFunction(name: .easeIn)
            scale.fillMode = .forwards
            scale.isRemovedOnCompletion = false
            layer.add(scale, forKey: "popoverClose")
        }
        NSAnimationContext.runAnimationGroup({ context in
            context.duration = 0.12
            context.timingFunction = CAMediaTimingFunction(name: .easeIn)
            panel.animator().alphaValue = 0
        }, completionHandler: { [weak self] in
            guard let self, self.popoverAnimationID == token, !self.popoverOpen else { return }
            self.popoverSurface?.layer?.removeAllAnimations()
            self.popoverSurface?.layer?.transform = CATransform3DIdentity
            self.popoverPanel?.orderOut(nil)
            self.popoverPanel?.alphaValue = 1
        })
    }

    private func installPopoverMonitors() {
        removePopoverMonitors()
        popoverGlobalMonitor = NSEvent.addGlobalMonitorForEvents(matching: [.leftMouseDown, .rightMouseDown]) { [weak self] _ in
            self?.closePopover()
        }
        popoverLocalMonitor = NSEvent.addLocalMonitorForEvents(matching: [.leftMouseDown, .rightMouseDown, .keyDown]) { [weak self] event in
            guard let self, self.popoverOpen else { return event }
            if event.type == .keyDown {
                if event.keyCode == 53 {
                    self.closePopover()
                    return nil
                }
                return event
            }
            if event.window !== self.popoverPanel && event.window !== self.statusItem?.button?.window {
                self.closePopover()
            }
            return event
        }
    }

    private func removePopoverMonitors() {
        if let monitor = popoverGlobalMonitor {
            NSEvent.removeMonitor(monitor)
            popoverGlobalMonitor = nil
        }
        if let monitor = popoverLocalMonitor {
            NSEvent.removeMonitor(monitor)
            popoverLocalMonitor = nil
        }
    }

    @objc private func statusItemClicked(_ sender: NSStatusBarButton) {
        let event = NSApp.currentEvent
        let isRightClick = event?.type == .rightMouseUp || event?.modifierFlags.contains(.control) == true
        if isRightClick {
            closePopover(animated: false)
            // 通过临时绑定 statusItem.menu 借用系统原生锚点弹出右键菜单，避免出现顶部滚动箭头。
            statusItem.menu = statusMenu
            sender.performClick(nil)
            return
        }
        if popoverOpen {
            closePopover()
        } else {
            showPopover(relativeTo: sender)
        }
    }

    @objc private func showPopoverMenu(_ sender: NSView) {
        menuNeedsUpdate(statusMenu)
        statusMenu.popUp(positioning: nil, at: NSPoint(x: 0, y: -4), in: sender)
    }

    @objc private func openMainWindowFromPopover() {
        closePopover()
        showWindow()
    }

    func menuNeedsUpdate(_ menu: NSMenu) {
        menu.autoenablesItems = false
        menu.items = statusMenuItems(paused: engine.paused, connected: engine.connected)
    }

    func menuDidClose(_ menu: NSMenu) {
        if menu === statusMenu {
            statusItem?.menu = nil
        }
    }

    private func statusMenuItems(paused: Bool, connected: Bool) -> [NSMenuItem] {
        let sync = command(appText("立即同步", "Sync Now"), "arrow.clockwise", #selector(syncNow))
        sync.isEnabled = !paused
        return [
            command(appText("打开 Passport Sync", "Open Passport Sync"), "rectangle.on.rectangle", #selector(showWindow)),
            .separator(), sync,
            command(paused ? appText("恢复同步", "Resume Sync") : appText("暂停同步", "Pause Sync"), paused ? "play" : "pause", #selector(togglePause)),
            .separator(),
            command(appText("设备配置…", "Device Setup…"), "slider.horizontal.3", #selector(showDeviceSetup)),
            command(appText("备份与恢复…", "Backup & Restore…"), "externaldrive", #selector(showBackup)),
            command(appText("固件更新…", "Firmware Update…"), "arrow.down.circle", #selector(showFirmwareUpdate)),
            command(appText("应用设置…", "App Settings…"), "gearshape", #selector(showAppSettings)),
            managementMenu(),
        ]
    }

    @objc func showWindow() {
        guard window != nil else { return }
        NSApp.setActivationPolicy(.regular); window.makeKeyAndOrderFront(nil); NSApp.activate(ignoringOtherApps: true)
    }
    func applicationShouldHandleReopen(_ sender: NSApplication, hasVisibleWindows flag: Bool) -> Bool { showWindow(); return true }
    func windowWillClose(_ notification: Notification) {
        if backupWindow == nil { NSApp.setActivationPolicy(.accessory) }
    }

    @objc private func showDeviceSetup() { showDevice(.setup) }
    @objc private func showBackup() { showDevice(.backup) }

    @objc private func showFirmwareUpdate() {
        showWindow()
        if firmwareOperation != nil { return }
        let title = appText("固件更新", "Firmware Update")
        let transport = NSPopUpButton()
        transport.addItems(withTitles: [appText("蓝牙", "Bluetooth"), "Wi-Fi"])
        guard PassportDialog(title: title,
                             detail: appText("选择传输方式，然后选择 Passport 应用固件。", "Choose a connection and select the Passport application image."),
                             content: transport, confirm: appText("选取固件…", "Choose Firmware…"),
                             cancel: appText("取消", "Cancel")).run() else { return }
        let panel = NSOpenPanel()
        panel.title = title
        panel.allowedContentTypes = [UTType(filenameExtension: "bin") ?? .data]
        guard panel.runModal() == .OK, let image = panel.url else { return }
        let mode: FirmwareRequest.Transport = transport.indexOfSelectedItem == 0 ? .ble : .wifi
        var request = FirmwareRequest(transport: mode, path: image.path)
        if mode == .wifi {
            let address = NSTextField(string: "")
            address.placeholderString = "http://192.168.1.10"
            let code = NSSecureTextField(string: "")
            code.placeholderString = appText("六位访问码", "Six-digit access code")
            let detail = appText("打开卡片的「设备配置」并输入屏幕地址和访问码。已连接卡片热点时可留空访问码。",
                                 "Open Device Setup on the Passport and enter its address and access code. Leave the code blank when connected to its hotspot.")
            guard PassportDialog(title: title, detail: detail, content: PassportUI.column([address, code], spacing: 8),
                                 confirm: appText("开始更新", "Update"), cancel: appText("取消", "Cancel")).run() else { return }
            request.address = address.stringValue
            request.code = code.stringValue.isEmpty ? nil : code.stringValue
        }
        startFirmware(request) { [weak self] state in
            if state.terminal { self?.alert(state.message) }
        }
    }

    @objc private func receiveFirmwareCommand(_ notification: Notification) {
        guard let name = notification.object as? String, let id = UUID(uuidString: name) else { return }
        let directory = FirmwareCommand.directory(id)
        let request = directory.appendingPathComponent("request.json")
        guard let bytes = try? Data(contentsOf: request), bytes.count <= 8192,
              let update = try? JSONDecoder().decode(FirmwareRequest.self, from: bytes),
              (try? FileManager.default.removeItem(at: request)) != nil else { return }
        startFirmware(update) { state in
            let encoded = try? JSONEncoder().encode(state)
            try? encoded?.write(to: directory.appendingPathComponent("result.json"), options: .atomic)
        }
    }

    private func startFirmware(_ request: FirmwareRequest, report: @escaping (FirmwareProgress) -> Void) {
        guard firmwareOperation == nil else {
            report(FirmwareProgress(stage: .failed, detail: appText("固件更新正在进行。", "A firmware update is already in progress.")))
            return
        }
        let operation = UUID()
        firmwareOperation = operation
        let progress: (FirmwareProgress) -> Void = { [weak self] state in
            guard let self, self.firmwareOperation == operation else { return }
            self.firmwareProgress = state
            if state.terminal { self.firmwareOperation = nil }
            self.update()
            report(state)
        }
        progress(FirmwareProgress(stage: .preparing))
        do {
            let image = try FirmwareImage(url: URL(fileURLWithPath: request.path))
            if request.transport == .ble {
                try engine.updateFirmware(image, report: progress)
            } else {
                let wifi = try WiFiFirmwareUpdate(address: request.address ?? "", code: request.code) { state in
                    DispatchQueue.main.async { progress(state) }
                }
                Task { @MainActor in
                    do { progress(try await wifi.upload(image)) }
                    catch { progress(FirmwareProgress(stage: .failed, firmwareID: image.hexID, detail: error.localizedDescription)) }
                }
            }
        } catch {
            progress(FirmwareProgress(stage: .failed, detail: error.localizedDescription))
        }
    }

    private func showDevice(_ destination: BackupWindow.Destination) {
        NSApp.setActivationPolicy(.regular)
        NSApp.activate(ignoringOtherApps: true)
        if let backupWindow {
            backupWindow.show(destination)
            return
        }
        guard let address = BackupWindow.requestAddress(destination) else {
            if !window.isVisible { NSApp.setActivationPolicy(.accessory) }
            return
        }
        let backup = BackupWindow(address: address, destination: destination)
        backup.closed = { [weak self] in
            guard let self else { return }
            self.backupWindow = nil
            if !self.window.isVisible { NSApp.setActivationPolicy(.accessory) }
        }
        backupWindow = backup
        backup.window.makeKeyAndOrderFront(nil)
    }
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { false }
    func applicationDidBecomeActive(_ notification: Notification) { if engine != nil { update() } }

    @objc func showAppSettings() {
        showWindow()
        let language = NSPopUpButton()
        language.addItems(withTitles: AppLanguage.allCases.map(\.title))
        language.selectItem(at: AppLanguage.allCases.firstIndex(of: AppLanguage.saved()) ?? 0)
        let menuStyle = NSPopUpButton()
        menuStyle.addItems(withTitles: MenuBarDisplayStyle.allCases.map(\.title))
        menuStyle.selectItem(at: MenuBarDisplayStyle.allCases.firstIndex(of: MenuBarDisplayStyle.saved()) ?? 0)
        let launch = NSSwitch()
        launch.target = self
        launch.action = #selector(toggleLogin)
        launch.state = SMAppService.mainApp.status == .enabled ? .on : .off
        loginSwitch = launch
        defer { loginSwitch = nil }

        let languageRow = PassportUI.row([
            PassportUI.label(appText("界面语言", "App language"), color: .labelColor), NSView(), language,
        ])
        let menuStyleRow = PassportUI.row([
            PassportUI.label(appText("状态栏显示", "Menu bar display"), color: .labelColor), NSView(), menuStyle,
        ])
        let loginRow = PassportUI.row([
            PassportUI.label(appText("登录 Mac 时自动启动", "Launch at login"), color: .labelColor), NSView(), launch,
        ])
        let cli = PassportUI.button(appText("Codex CLI…", "Codex CLI…"), self, #selector(editCodexPath))
        let agyCli = PassportUI.button(appText("Antigravity CLI…", "Antigravity CLI…"), self, #selector(editAgyPath))
        let ssh = PassportUI.button(appText("SSH 任务来源…", "SSH Task Source…"), self, #selector(editRemoteSource))
        let systemLogin = PassportUI.button(appText("系统登录项", "System Login Items"), self, #selector(openLoginSettings))
        let contents = PassportUI.column([languageRow, menuStyleRow, loginRow, cli, agyCli, ssh, systemLogin], spacing: 12)
        languageRow.widthAnchor.constraint(equalTo: contents.widthAnchor).isActive = true
        menuStyleRow.widthAnchor.constraint(equalTo: contents.widthAnchor).isActive = true
        loginRow.widthAnchor.constraint(equalTo: contents.widthAnchor).isActive = true
        let dialog = PassportDialog(title: appText("应用设置", "App Settings"),
            detail: appText("应用语言与卡片语言分别保存。", "App and device languages are saved separately."),
            content: contents, confirm: appText("完成", "Done"))
        guard dialog.run() else { return }
        if MenuBarDisplayStyle.allCases.indices.contains(menuStyle.indexOfSelectedItem) {
            let chosenStyle = MenuBarDisplayStyle.allCases[menuStyle.indexOfSelectedItem]
            if chosenStyle != MenuBarDisplayStyle.saved() {
                chosenStyle.save()
                update()
            }
        }
        guard AppLanguage.allCases.indices.contains(language.indexOfSelectedItem) else { return }
        let chosen = AppLanguage.allCases[language.indexOfSelectedItem]
        guard chosen != AppLanguage.saved() else { return }
        chosen.save()
        let old = window!
        buildWindow()
        buildPopover()
        window.setFrameOrigin(old.frame.origin)
        old.delegate = nil
        old.close()
        NSApp.mainMenu = PassportMain.mainMenu()
        backupWindow?.refreshLanguage()
        update()
        showWindow()
    }

    private func formatted(_ date: Date?, full: Bool = false) -> String {
        guard let date else { return appText("尚未同步", "No sync yet") }
        let formatter = DateFormatter(); formatter.dateFormat = full ? "MM/dd HH:mm" : "HH:mm:ss"
        return formatter.string(from: date)
    }
    private func windowTint(_ window: QuotaWindow, stale: Bool) -> NSColor {
        let now = Date().timeIntervalSince1970
        if stale || (window.resetAt > 0 && now >= Double(window.resetAt)) { return .secondaryLabelColor }
        if window.remaining <= 10 { return .systemRed }
        return window.remaining <= 20 ? .systemOrange : accent
    }

    private func formatWindowTitle(_ window: QuotaWindow) -> String {
        let dur: String
        if window.minutes % 1440 == 0 { dur = "\(window.minutes / 1440)d" }
        else if window.minutes % 60 == 0 { dur = "\(window.minutes / 60)h" }
        else { dur = "\(window.minutes)m" }
        guard window.resetAt > 0 else { return dur }
        let now = Date()
        let resetDate = Date(timeIntervalSince1970: Double(window.resetAt))
        if now >= resetDate { return dur + " · " + appText("等待刷新", "Awaiting refresh") }
        let cal = Calendar.current
        let wday = cal.component(.weekday, from: resetDate) - 1
        let zhWeek = ["周日", "周一", "周二", "周三", "周四", "周五", "周六"]
        let enWeek = ["Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"]
        let wk = appText(zhWeek[wday], enWeek[wday])
        let fmt = DateFormatter()
        if window.minutes >= 1440 {
            fmt.dateFormat = "MM/dd"
            let day = fmt.string(from: resetDate)
            fmt.dateFormat = "HH:mm"
            return "\(dur) · \(day)(\(wk)) \(fmt.string(from: resetDate))" + appText(" 重置", "")
        }
        fmt.dateFormat = "HH:mm"
        return "\(dur) · \(fmt.string(from: resetDate))" + appText(" 重置", "")
    }

    private func updateWindowRows(_ rows: [WindowRow], emptyLabel: NSTextField,
                                  windows: [QuotaWindow], stale: Bool, emptyText: String) {
        let active = windows.filter { $0.minutes > 0 }
        emptyLabel.stringValue = emptyText
        emptyLabel.isHidden = !active.isEmpty
        for (idx, row) in rows.enumerated() {
            guard idx < active.count else {
                row.container.isHidden = true
                continue
            }
            let win = active[idx]
            let tint = windowTint(win, stale: stale)
            row.container.isHidden = false
            row.titleLabel.stringValue = formatWindowTitle(win)
            row.percentLabel.stringValue = "\(win.remaining)%"
            row.percentLabel.textColor = tint
            row.meter.value = Double(win.remaining)
            row.meter.barColor = tint
        }
    }

    private func isCodexDataStale(now: Date = Date()) -> Bool {
        engine.paused || engine.quotaFailed || (engine.lastRead.map { now.timeIntervalSince($0) >= 300 } ?? true)
    }

    private func isAgyDataStale(now: Date = Date()) -> Bool {
        engine.paused || engine.latestAgy?.usageFailed == true || (engine.lastAgyRead.map { now.timeIntervalSince($0) >= 300 } ?? true)
    }

    private func update() {
        let now = Date()
        connectionLabel.stringValue = engine.paused ? appText("已暂停", "Paused") : engine.connectionTitle
        let latestRead = [engine.lastSync, engine.lastRead, engine.lastAgyRead].compactMap { $0 }.max()
        syncLabel.stringValue = engine.lastSync.map { appText("同步于 ", "Synced at ") + formatted($0) }
            ?? latestRead.map { appText("读取于 ", "Read at ") + formatted($0) }
            ?? appText("等待首次同步", "Waiting for first sync")
        let codexStale = isCodexDataStale(now: now)
        updateWindowRows(codexRows, emptyLabel: codexEmptyLabel,
                         windows: engine.latest?.windows ?? [], stale: codexStale,
                         emptyText: appText("等待 Codex 数据", "Waiting for Codex data"))

        let agyStale = isAgyDataStale(now: now)
        let agyEmpty = engine.agy == nil
            ? appText("未配置 agy CLI（可在应用设置开启）", "agy CLI not configured")
            : appText("等待 Gemini 数据", "Waiting for Gemini data")
        updateWindowRows(agyRows, emptyLabel: agyEmptyLabel,
                         windows: engine.latestAgy?.windows ?? [], stale: agyStale, emptyText: agyEmpty)
        if engine.agy == nil {
            agyCreditsLabel.stringValue = "—"
            agyCreditsNote.stringValue = appText("未启用 Gemini 同步", "Gemini sync disabled")
        } else if let credits = engine.latestAgy?.credits {
            agyCreditsLabel.stringValue = "\(credits)"
            agyCreditsNote.stringValue = appText("Google One AI Credits 余额", "Google One AI Credits balance")
        } else {
            agyCreditsLabel.stringValue = "—"
            agyCreditsNote.stringValue = appText("等待同步", "Waiting for sync")
        }
        resetLabel.stringValue = engine.latest?.resets.map { appText("\($0.availableCount) 张", "\($0.availableCount)") } ?? "—"
        if let resets = engine.latest?.resets {
            let dates = resets.credits?.filter { $0.status == "available" }.compactMap(\.expiresAt).sorted() ?? []
            if let next = dates.first {
                let prefix = resets.complete ? appText("最近", "Next expiry") : appText("最近已知", "Last known expiry")
                let time = formatted(Date(timeIntervalSince1970: Double(next)), full: true)
                nextExpiryLabel.stringValue = appText(prefix + " " + time + " 到期", prefix + " · " + time)
                let remaining = Double(next) - Date().timeIntervalSince1970
                nextExpiryLabel.textColor = remaining <= 86400 ? .systemRed : remaining <= 3 * 86400 ? .systemOrange : .labelColor
                expiryLabel.stringValue = dates.dropFirst().prefix(2).map { formatted(Date(timeIntervalSince1970: Double($0)), full: true) + appText(" 到期", " expires") }.joined(separator: "\n")
            } else {
                nextExpiryLabel.stringValue = resets.availableCount == 0 ? appText("暂无可用重置卡", "No reset cards") : appText("到期时间暂不可用", "Expiry unavailable")
                nextExpiryLabel.textColor = .secondaryLabelColor; expiryLabel.stringValue = ""
            }
        } else { nextExpiryLabel.stringValue = appText("等待同步", "Waiting for sync"); expiryLabel.stringValue = "" }
        pauseButton.title = engine.paused ? appText("恢复同步", "Resume Sync") : appText("暂停同步", "Pause Sync")
        syncButton.isEnabled = !engine.paused
        loginSwitch?.state = SMAppService.mainApp.status == .enabled ? .on : .off
        let codexEnabled = engine.codex != nil
        let agyEnabled = engine.agy != nil
        codexCardView?.isHidden = !codexEnabled
        geminiCardView?.isHidden = !agyEnabled
        let approval = SMAppService.mainApp.status == .requiresApproval ? appText("请在系统登录项中允许 Passport Sync", "Allow Passport Sync in System Login Items.") : nil
        let noServices = !codexEnabled && !agyEnabled ? appText("尚未启用 Codex 或 Gemini，请在「应用设置」中配置至少一个 CLI。", "Neither Codex nor Gemini is enabled. Configure at least one CLI in App Settings.") : nil
        let hint = engine.connectionHint
        errorLabel.stringValue = firmwareOperation != nil ? firmwareProgress?.message ?? "" : noServices ?? hint ?? engine.error ?? engine.agyError ?? approval ?? ""
        errorLabel.textColor = (hint == nil && noServices == nil) ? .systemOrange : .secondaryLabelColor
        errorLabel.isHidden = errorLabel.stringValue.isEmpty
        if let stack = mainStack {
            window.contentView?.layoutSubtreeIfNeeded()
            let targetHeight = max(260, ceil(stack.fittingSize.height + 32))
            if abs(window.contentRect(forFrameRect: window.frame).height - targetHeight) > 4 {
                var frame = window.frame
                let delta = targetHeight - window.contentRect(forFrameRect: frame).height
                frame.origin.y -= delta
                frame.size.height += delta
                window.setFrame(frame, display: true)
            }
        }
        connectionLabel.stringValue = "● " + connectionLabel.stringValue
        connectionLabel.textColor = engine.connected && !engine.paused ? accent : .secondaryLabelColor
        runtimeLabel.stringValue = "v\(appVersion)  ·  \(sourceCommit.prefix(7))"
        let local = engine.localTasks.map(String.init) ?? "—"
        if let host = engine.remoteHost {
            let remote = engine.remoteTasks.map(String.init) ?? (engine.remoteUnavailable ? appText("未同步", "Unavailable") : "—")
            taskLabel.stringValue = appText("进行中 · Mac \(local) · \(host) \(remote)", "Active · Mac \(local) · \(host) \(remote)")
        } else {
            taskLabel.stringValue = appText("进行中 \(local)", "Active \(local)")
        }
        taskLabel.toolTip = taskLabel.stringValue
        taskLabel.textColor = engine.remoteUnavailable ? .systemOrange : (engine.activeTasks ?? 0) > 0 ? accent : .secondaryLabelColor
        if engine.agy == nil {
            agyTaskLabel.stringValue = appText("未启用", "Off")
            agyTaskLabel.textColor = .secondaryLabelColor
        } else {
            let localAgy = engine.localAgyTasks.map(String.init) ?? "—"
            if let host = engine.remoteHost {
                let remoteAgy = engine.remoteAgyTasks.map(String.init) ?? (engine.remoteUnavailable ? appText("未同步", "Unavailable") : "—")
                agyTaskLabel.stringValue = appText("进行中 · Mac \(localAgy) · \(host) \(remoteAgy)", "Active · Mac \(localAgy) · \(host) \(remoteAgy)")
            } else {
                agyTaskLabel.stringValue = appText("进行中 \(localAgy)", "Active \(localAgy)")
            }
            agyTaskLabel.textColor = engine.remoteUnavailable ? .systemOrange : (engine.activeAgyTasks ?? 0) > 0 ? accent : .secondaryLabelColor
        }
        agyTaskLabel.toolTip = agyTaskLabel.stringValue
        let tasks = engine.activeTasks.map { appText(" · Codex \($0)", " · Codex \($0)") } ?? ""
        let agyTasks = engine.activeAgyTasks.map { appText(" · Gemini \($0)", " · Gemini \($0)") } ?? ""
        updateStatusBar(codexStale: codexStale, agyStale: agyStale, tasks: tasks, agyTasks: agyTasks)
        updatePopover()
        persistDiagnostic()
    }

    private func menuBarSlot(prefix: String, windows: [QuotaWindow], stale: Bool) -> MenuBarSlot {
        let now = Date().timeIntervalSince1970
        let active = windows.filter { $0.minutes > 0 }
        let first = active.first
        let second = active.count > 1 ? active[1] : nil
        let firstStale = stale || (first.map { $0.resetAt > 0 && now >= Double($0.resetAt) } ?? false)
        let secondStale = stale || (second.map { $0.resetAt > 0 && now >= Double($0.resetAt) } ?? false)
        return MenuBarSlot(
            prefix: prefix,
            primary: first.map { Int($0.remaining) },
            secondary: second.map { Int($0.remaining) },
            primaryStale: firstStale,
            secondaryStale: secondStale
        )
    }

    private func singleServiceMenuSlots(windows: [QuotaWindow], stale: Bool) -> (MenuBarSlot, MenuBarSlot?) {
        let active = windows.filter { $0.minutes > 0 }
        let now = Date().timeIntervalSince1970
        let s0 = stale || (active.first.map { $0.resetAt > 0 && now >= Double($0.resetAt) } ?? false)
        let s1 = stale || (active.count > 1 && active[1].resetAt > 0 && now >= Double(active[1].resetAt))
        let top = MenuBarSlot(prefix: "5h", primary: active.first.map { Int($0.remaining) }, secondary: nil, primaryStale: s0, secondaryStale: false)
        let bottom = active.count > 1
            ? MenuBarSlot(prefix: "7d", primary: Int(active[1].remaining), secondary: nil, primaryStale: s1, secondaryStale: false)
            : nil
        return (top, bottom)
    }

    private func updateStatusBar(codexStale: Bool, agyStale: Bool, tasks: String, agyTasks: String) {
        guard let button = statusItem?.button else { return }
        let style = MenuBarDisplayStyle.saved()
        let codexWindows = engine.latest?.windows ?? []
        let agyWindows = engine.latestAgy?.windows ?? []
        let codexEnabled = engine.codex != nil
        let agyEnabled = engine.agy != nil
        let hasActive = Int(engine.activeTasks ?? 0) + Int(engine.activeAgyTasks ?? 0) > 0
        let top: MenuBarSlot
        let bottom: MenuBarSlot?
        if codexEnabled && agyEnabled {
            top = menuBarSlot(prefix: "C", windows: codexWindows, stale: codexStale)
            bottom = menuBarSlot(prefix: "G", windows: agyWindows, stale: agyStale)
        } else if codexEnabled {
            (top, bottom) = singleServiceMenuSlots(windows: codexWindows, stale: codexStale)
        } else if agyEnabled {
            (top, bottom) = singleServiceMenuSlots(windows: agyWindows, stale: agyStale)
        } else {
            top = MenuBarSlot(prefix: "P", primary: nil, secondary: nil, primaryStale: true, secondaryStale: true)
            bottom = nil
        }
        button.image = passportMenuBarImage(style: codexEnabled || agyEnabled ? style : .iconOnly,
                                            top: top, bottom: bottom, hasActiveTasks: hasActive)
        button.toolTip = "Passport Sync · \(connectionLabel.stringValue) · \(syncLabel.stringValue)" + tasks + agyTasks
    }

    private func updatePopoverRows(stack: NSStackView, rows: [WindowRow], emptyLabel: NSTextField,
                                   windows: [QuotaWindow], stale: Bool, emptyText: String) {
        updateWindowRows(rows, emptyLabel: emptyLabel, windows: windows, stale: stale, emptyText: emptyText)
        let activeCount = windows.filter { $0.minutes > 0 }.count
        let desired: [NSView] = activeCount > 0 ? Array(rows.prefix(activeCount).map(\.container)) : [emptyLabel]
        if stack.arrangedSubviews.count != desired.count ||
            zip(stack.arrangedSubviews, desired).contains(where: { $0 !== $1 }) {
            for view in stack.arrangedSubviews {
                stack.removeArrangedSubview(view)
                view.removeFromSuperview()
            }
            for view in desired {
                stack.addArrangedSubview(view)
            }
        }
    }

    private func updatePopover() {
        guard popoverPanel != nil else { return }
        popoverConnectionLabel.stringValue = connectionLabel.stringValue
        popoverConnectionLabel.textColor = connectionLabel.textColor
        let showCodex = engine.codex != nil
        popoverCodexCard?.isHidden = !showCodex
        if showCodex {
            let codexStale = isCodexDataStale()
            updatePopoverRows(stack: popoverCodexRowsStack, rows: popoverCodexRows, emptyLabel: popoverCodexEmptyLabel,
                              windows: engine.latest?.windows ?? [], stale: codexStale,
                              emptyText: appText("等待 Codex 数据", "Waiting for Codex data"))
            popoverCodexTaskLabel.stringValue = taskLabel.stringValue
            popoverCodexTaskLabel.textColor = taskLabel.textColor
            if let resets = engine.latest?.resets {
                let countText = appText("重置卡 \(resets.availableCount) 张", "Reset cards: \(resets.availableCount)")
                let dates = resets.credits?.filter { $0.status == "available" }.compactMap(\.expiresAt).sorted() ?? []
                if let next = dates.first {
                    let time = formatted(Date(timeIntervalSince1970: Double(next)), full: true)
                    popoverResetLabel.stringValue = appText("\(countText) · 最近 \(time) 到期", "\(countText) · Next \(time)")
                    let remaining = Double(next) - Date().timeIntervalSince1970
                    popoverResetLabel.textColor = remaining <= 86400 ? .systemRed : remaining <= 3 * 86400 ? .systemOrange : .secondaryLabelColor
                } else {
                    popoverResetLabel.stringValue = countText
                    popoverResetLabel.textColor = .secondaryLabelColor
                }
            } else {
                popoverResetLabel.stringValue = appText("重置卡等待同步", "Reset cards pending")
                popoverResetLabel.textColor = .secondaryLabelColor
            }
        }

        let showGemini = engine.agy != nil
        popoverGeminiCard?.isHidden = !showGemini
        if showGemini {
            let agyStale = isAgyDataStale()
            updatePopoverRows(stack: popoverGeminiRowsStack, rows: popoverGeminiRows, emptyLabel: popoverGeminiEmptyLabel,
                              windows: engine.latestAgy?.windows ?? [], stale: agyStale,
                              emptyText: appText("等待 Gemini 数据", "Waiting for Gemini data"))
            popoverGeminiTaskLabel.stringValue = agyTaskLabel.stringValue
            popoverGeminiTaskLabel.textColor = agyTaskLabel.textColor
            if let credits = engine.latestAgy?.credits {
                popoverCreditsLabel.stringValue = appText("AI 点数 \(credits)", "AI Credits \(credits)")
                popoverCreditsLabel.textColor = credits > 0 ? .labelColor : .secondaryLabelColor
            } else {
                popoverCreditsLabel.stringValue = appText("AI 点数等待同步", "AI Credits pending")
                popoverCreditsLabel.textColor = .secondaryLabelColor
            }
        }

        popoverErrorLabel.stringValue = errorLabel.stringValue
        popoverErrorLabel.textColor = errorLabel.textColor
        popoverErrorLabel.isHidden = errorLabel.isHidden
        popoverFooterLabel.stringValue = syncLabel.stringValue
        popoverSyncButton?.isEnabled = !engine.paused
        if popoverOpen && popoverPanel.isVisible, let button = statusItem?.button {
            positionPopover(relativeTo: button)
        }
    }
    private func persistDiagnostic(stopped: Bool = false) {
        let record: [String: Any] = ["pid": ProcessInfo.processInfo.processIdentifier, "version": appVersion,
            "commit": sourceCommit, "connection": stopped ? "已停用" : (engine.paused ? "已暂停" : engine.connection),
            "paused": engine.paused, "lastSync": engine.lastSync?.timeIntervalSince1970 as Any? ?? NSNull(),
            "lastRead": engine.lastRead?.timeIntervalSince1970 as Any? ?? NSNull(),
            "lastAgyRead": engine.lastAgyRead?.timeIntervalSince1970 as Any? ?? NSNull(),
            "codexPath": engine.codex as Any? ?? NSNull(),
            "agyPath": engine.agy as Any? ?? NSNull(),
            "agyCredits": engine.latestAgy?.credits as Any? ?? NSNull(),
            "agyError": engine.agyError as Any? ?? NSNull(),
            "activeTasks": engine.activeTasks as Any? ?? NSNull(),
            "localTasks": engine.localTasks as Any? ?? NSNull(),
            "remoteSSHHost": engine.remoteHost as Any? ?? NSNull(),
            "remoteTasks": engine.remoteTasks as Any? ?? NSNull(),
            "remoteUnavailable": engine.remoteUnavailable,
            "cardTasks": engine.acknowledgedTasks as Any? ?? NSNull(),
            "agyActiveTasks": engine.activeAgyTasks as Any? ?? NSNull(),
            "agyLocalTasks": engine.localAgyTasks as Any? ?? NSNull(),
            "agyRemoteTasks": engine.remoteAgyTasks as Any? ?? NSNull(),
            "agyCardTasks": engine.acknowledgedAgyTasks as Any? ?? NSNull(),
            "lastCompletionAcknowledged": engine.lastCompletionAcknowledged?.timeIntervalSince1970 as Any? ?? NSNull(),
            "lastAgyCompletionAcknowledged": engine.lastAgyCompletionAcknowledged?.timeIntervalSince1970 as Any? ?? NSNull(),
            "login": loginState(), "error": engine.error as Any? ?? NSNull()]
        do {
            let data = try JSONSerialization.data(withJSONObject: record, options: [.prettyPrinted, .sortedKeys])
            try data.write(to: supportURL.appendingPathComponent("status.json"), options: .atomic)
            let line = "\(connectionLabel.stringValue) | \(formatted(engine.lastSync)) | \(engine.error ?? "OK")"
            if line != lastDiagnostic {
                lastDiagnostic = line
                let log = supportURL.appendingPathComponent("sync.log")
                var contents = (try? Data(contentsOf: log)) ?? Data()
                if contents.count > 128 * 1024 { contents = Data(contents.suffix(64 * 1024)) }
                contents.append(Data("\(ISO8601DateFormatter().string(from: Date())) \(line)\n".utf8))
                try contents.write(to: log, options: .atomic)
            }
        } catch { errorLabel.stringValue = appText("诊断记录保存失败：\(error.localizedDescription)", "Unable to save diagnostics: \(error.localizedDescription)") }
    }
    private func alert(_ message: String) {
        _ = PassportDialog(title: "Passport Sync", detail: message).run()
    }
    @objc private func syncNow() { engine.refresh(); engine.refreshAgy(forceCredits: true); engine.refreshRemoteTasks() }
    @objc private func togglePause() { engine.setPaused(!engine.paused) }
    @objc private func toggleLogin() {
        do {
            if SMAppService.mainApp.status == .enabled { try SMAppService.mainApp.unregister() }
            else { try SMAppService.mainApp.register() }
        } catch { alert(appText("登录启动设置失败：\(error.localizedDescription)", "Unable to update login launch: \(error.localizedDescription)")) }
        update()
    }
    @objc private func openLoginSettings() { SMAppService.openSystemSettingsLoginItems() }
    @objc private func editCodexPath() {
        let current = engine.codex ?? ""
        guard let path = requestCodexPath(current: current.isEmpty ? defaultCodexExecutable() : current) else { return }
        if path.isEmpty {
            UserDefaults.standard.set("", forKey: "codexPath")
            engine.setCodexPath(nil)
        } else {
            UserDefaults.standard.set(path, forKey: "codexPath")
            engine.setCodexPath(path)
        }
        update()
    }
    @objc private func editAgyPath() {
        let field = NSTextField(string: engine.agy ?? defaultAntigravityExecutable() ?? "")
        field.placeholderString = "~/.local/bin/agy"
        field.setAccessibilityLabel(appText("Antigravity CLI 路径", "Antigravity CLI path"))
        let instructions = appText("填写 agy 可执行文件完整路径以同步 Gemini 额度、AI 点数与任务；留空关闭 Gemini 同步。", "Enter the full path to the agy CLI to sync Gemini quota, AI Credits and tasks. Leave empty to disable.")
        var detail = instructions
        while PassportDialog(title: appText("连接 Antigravity CLI", "Connect Antigravity CLI"), detail: detail, content: field,
                             confirm: appText("保存", "Save"), cancel: appText("取消", "Cancel")).run() {
            let path = field.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
            if path.isEmpty {
                UserDefaults.standard.set("", forKey: "agyPath")
                engine.setAgyPath(nil)
                return
            }
            if isCodexExecutable(path) {
                UserDefaults.standard.set(path, forKey: "agyPath")
                engine.setAgyPath(path)
                return
            }
            detail = appText("该位置没有可执行文件。\n\(instructions)", "No executable was found at that path.\n\(instructions)")
        }
    }
    @objc private func editRemoteSource() {
        let field = NSTextField(string: engine.remoteHost ?? "")
        field.placeholderString = appText("SSH 别名或主机名", "SSH alias or hostname")
        field.setAccessibilityLabel(appText("SSH 别名或主机名", "SSH alias or hostname"))
        var detail = appText("填写终端可以免交互连接的 SSH 别名或主机名。留空仅统计这台 Mac。", "Enter an SSH alias or hostname that connects without interactive prompts. Leave it empty to count tasks on this Mac.")
        while PassportDialog(title: appText("SSH 任务来源", "SSH Task Source"), detail: detail, content: field,
                             confirm: appText("保存", "Save"), cancel: appText("取消", "Cancel")).run() {
            let host = field.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
            if host.isEmpty || isValidSSHHost(host) {
                engine.setRemoteHost(host.isEmpty ? nil : host)
                return
            }
            detail = appText("请输入 SSH 别名或主机名。用户名、端口和跳板机可在 ~/.ssh/config 配置。", "Enter an SSH alias or hostname. Configure user, port and jump host in ~/.ssh/config.")
        }
    }
    @objc private func diagnostics() {
        let rows: [(String, String)] = [
            (appText("版本", "Version"), "\(appVersion) · \(sourceCommit.prefix(7))"),
            (appText("卡片", "Device"), engine.connectionTitle),
            (appText("最近同步", "Last sync"), formatted(engine.lastSync, full: true)),
            (appText("进行中的 Codex 任务", "Active Codex tasks"), taskLabel.stringValue),
            (appText("进行中的 Gemini 任务", "Active Gemini tasks"), agyTaskLabel.stringValue),
            (appText("Codex 同步", "Codex sync"), engine.codex ?? appText("未启用", "Off")),
            (appText("Gemini 同步", "Gemini sync"), engine.agy ?? appText("未启用", "Off")),
            (appText("卡片已确认", "Confirmed by device"), "Codex \(engine.acknowledgedTasks.map(String.init) ?? "—") · Gemini \(engine.acknowledgedAgyTasks.map(String.init) ?? "—")"),
            (appText("完成提醒", "Completion alert"), [engine.lastCompletionAcknowledged, engine.lastAgyCompletionAcknowledged].compactMap { $0 }.max().map { formatted($0, full: true) } ?? "—"),
            (appText("登录启动", "Launch at login"), loginState()),
        ]
        let details = rows.map { $0.0 + "  " + $0.1 }.joined(separator: "\n") + "\n" +
            (engine.error ?? engine.agyError ?? appText("运行正常", "Running normally"))
        if PassportDialog(title: appText("运行诊断", "Sync Diagnostics"), detail: details, confirm: appText("打开日志目录", "Open Logs Folder"), cancel: appText("关闭", "Close")).run() {
            NSWorkspace.shared.open(supportURL)
        }
    }
    @objc private func stopApp() {
        do {
            if SMAppService.mainApp.status != .notRegistered { try SMAppService.mainApp.unregister() }
            engine.setPaused(true); persistDiagnostic(stopped: true); NSApp.terminate(nil)
        } catch { alert(appText("停用失败：\(error.localizedDescription)", "Unable to disable background sync: \(error.localizedDescription)")) }
    }
    @objc private func uninstall() {
        let clear = NSButton(checkboxWithTitle: appText("同时清理本机配对选择、偏好和日志", "Also clear local pairing selections, preferences and logs"), target: nil, action: nil)
        guard PassportDialog(title: appText("卸载 Passport Sync", "Uninstall Passport Sync"), detail: appText("停止同步并移除登录启动和应用。", "Stop sync and remove the application and its login item."),
                             content: clear, confirm: appText("卸载", "Uninstall"), cancel: appText("取消", "Cancel"), destructive: true).run() else { return }
        do {
            guard Bundle.main.bundleURL.path == "/Applications/Passport Sync.app" else {
                throw NSError(domain: appIdentifier, code: 2, userInfo: [NSLocalizedDescriptionKey: appText("请从应用程序目录打开已安装版本再卸载。", "Open the installed copy in Applications before uninstalling.")])
            }
            if SMAppService.mainApp.status != .notRegistered { try SMAppService.mainApp.unregister() }
            engine.setPaused(true); persistDiagnostic(stopped: true)
            try FileManager.default.trashItem(at: Bundle.main.bundleURL, resultingItemURL: nil)
            if clear.state == .on {
                UserDefaults.standard.removePersistentDomain(forName: appIdentifier)
                try FileManager.default.removeItem(at: supportURL)
            }
            NSApp.terminate(nil)
        } catch { self.alert(appText("卸载未完成：\(error.localizedDescription)", "Unable to complete uninstall: \(error.localizedDescription)")) }
    }
    func applicationWillTerminate(_ notification: Notification) {
        removePopoverMonitors()
        if engine != nil { engine.stop() }
    }
}

@main struct PassportMain {
    static func mainMenu() -> NSMenu {
        let menu = NSMenu()
        let applicationItem = NSMenuItem()
        applicationItem.submenu = NSMenu(title: "Passport Sync")
        let preferences = NSMenuItem(title: appText("应用设置…", "App Settings…"),
                                     action: #selector(ManagementApp.showAppSettings), keyEquivalent: ",")
        preferences.target = NSApp.delegate
        applicationItem.submenu?.addItem(preferences)
        applicationItem.submenu?.addItem(.separator())
        applicationItem.submenu?.addItem(withTitle: appText("退出 Passport Sync", "Quit Passport Sync"), action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
        menu.addItem(applicationItem)

        // AppKit dispatches editing shortcuts through the menu to the first responder, including modal fields.
        let edit = NSMenu(title: appText("编辑", "Edit"))
        edit.addItem(withTitle: appText("剪切", "Cut"), action: #selector(NSText.cut(_:)), keyEquivalent: "x")
        edit.addItem(withTitle: appText("复制", "Copy"), action: #selector(NSText.copy(_:)), keyEquivalent: "c")
        edit.addItem(withTitle: appText("粘贴", "Paste"), action: #selector(NSText.paste(_:)), keyEquivalent: "v")
        edit.addItem(withTitle: appText("全选", "Select All"), action: #selector(NSText.selectAll(_:)), keyEquivalent: "a")
        let editItem = NSMenuItem()
        editItem.submenu = edit
        menu.addItem(editItem)
        return menu
    }

    static func main() throws {
        let args = CommandLine.arguments
        if args.contains("--self-test") { testAppLanguage(); try testQuotaData(); try testFirmwareImage(); return }
        if args.count == 3 && args[1] == "--check-firmware" {
            do {
                let image = try FirmwareImage(url: URL(fileURLWithPath: args[2]))
                print("{\"firmwareID\":\"\(image.hexID)\",\"bytes\":\(image.bytes.count)}")
                return
            } catch { fputs("\(error.localizedDescription)\n", stderr); exit(1) }
        }
        if args.dropFirst().first == "--firmware-update" {
            guard args.count >= 4, let mode = FirmwareRequest.Transport(rawValue: args[2]),
                  (mode == .ble ? args.count == 4 : args.count == 5) else {
                fputs("Usage: PassportSync --firmware-update ble FILE | --firmware-update wifi FILE ADDRESS\n", stderr)
                exit(2)
            }
            let code = ProcessInfo.processInfo.environment["PASSPORT_OTA_CODE"]
            let file = URL(fileURLWithPath: args[3]).standardizedFileURL
            if mode == .wifi {
                Task {
                    do {
                        let image = try FirmwareImage(url: file)
                        let wifi = try WiFiFirmwareUpdate(address: args[4], code: code) { $0.printJSON() }
                        FirmwareProgress(stage: .preparing, firmwareID: image.hexID).printJSON()
                        let result = try await wifi.upload(image)
                        result.printJSON()
                        exit(result.exitCode)
                    } catch {
                        FirmwareProgress(stage: .failed, detail: error.localizedDescription).printJSON()
                        exit(1)
                    }
                }
                dispatchMain()
            }
            let request = FirmwareRequest(transport: .ble, path: file.path)
            do { exit(try FirmwareCommand.run(request)) }
            catch { fputs("\(error.localizedDescription)\n", stderr); exit(1) }
        }
        if args.count == 3 && args[1] == "--firmware-status" {
            Task {
                do {
                    let wifi = try WiFiFirmwareUpdate(address: args[2], code: ProcessInfo.processInfo.environment["PASSPORT_OTA_CODE"]) { _ in }
                    let id = try await wifi.status()
                    print("{\"firmwareID\":\"\(id)\"}")
                    exit(0)
                } catch { fputs("\(error.localizedDescription)\n", stderr); exit(1) }
            }
            dispatchMain()
        }
        if args.count == 3 && args[1] == "--check-codex" {
            let data = try readLimits(codex: args[2])
            print("Codex: \(data.windows.filter { $0.minutes > 0 }.count) window(s), resets: \(data.resets.map { String($0.availableCount) } ?? "unknown")")
            return
        }
        if args.count == 3 && args[1] == "--check-agy" {
            let outcome = readAntigravityLimits(agy: args[2])
            let count = outcome.data.windows.filter { $0.minutes > 0 }.count
            print("Gemini: \(count) window(s), credits: \(outcome.data.credits.map(String.init) ?? "unknown"), error: \(outcome.error?.localizedDescription ?? "none")")
            return
        }
        if args.count == 3 && args[1] == "--configure" {
            guard isCodexExecutable(args[2]) else { exit(2) }
            UserDefaults.standard.set(args[2], forKey: "codexPath"); return
        }
        if args.contains("--register-login") {
            if SMAppService.mainApp.status != .enabled { try SMAppService.mainApp.register() }
            print(loginState()); return
        }
        if args.contains("--unregister-login") {
            if SMAppService.mainApp.status != .notRegistered { try SMAppService.mainApp.unregister() }; return
        }
        if args.contains("--login-enabled") {
            print(SMAppService.mainApp.status == .enabled || SMAppService.mainApp.status == .requiresApproval ? "true" : "false")
            return
        }
        if args.contains("--status") {
            var record = (try? JSONSerialization.jsonObject(with: Data(contentsOf: supportURL.appendingPathComponent("status.json")))) as? [String: Any] ?? [:]
            record["login"] = loginState()
            record["running"] = (record["pid"] as? Int32).map { kill($0, 0) == 0 } ?? false
            print(String(data: try JSONSerialization.data(withJSONObject: record, options: [.prettyPrinted, .sortedKeys]), encoding: .utf8)!)
            return
        }
        let app = NSApplication.shared; let delegate = ManagementApp()
        app.setActivationPolicy(.accessory); app.delegate = delegate; app.mainMenu = mainMenu()
        withExtendedLifetime(delegate) { app.run() }
    }
}
