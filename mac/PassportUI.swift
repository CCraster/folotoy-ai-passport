import AppKit
import QuartzCore
import Symbols

/// 统一图标按钮：用纯 NSView 承载居中的 NSImageView 并归零 alignmentRectInsets，
/// 避免不同 SF Symbol 外扩边距导致相邻图标按钮高宽不一致。
final class PassportIconButton: NSView {
    private let iconView = NSImageView()
    private weak var target: AnyObject?
    private let action: Selector
    private let normalBackground: NSColor
    private let hoverBackground: NSColor
    private let borderColor: NSColor
    private var hovered = false
    private var tracking: NSTrackingArea?

    private let size: CGFloat

    var isEnabled = true {
        didSet { alphaValue = isEnabled ? 1.0 : 0.4 }
    }

    override var intrinsicContentSize: NSSize { NSSize(width: size, height: size) }
    override var alignmentRectInsets: NSEdgeInsets { NSEdgeInsetsZero }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    // NSImageView 继承自 NSControl，点击图标中心会被其内置鼠标追踪吞掉；
    // 在此统一把按钮区域内的全部命中归属到 PassportIconButton 自身。
    override func hitTest(_ point: NSPoint) -> NSView? {
        guard !isHidden, alphaValue > 0 else { return nil }
        let local = convert(point, from: superview)
        return bounds.contains(local) ? self : nil
    }

    init(symbol: String, size: CGFloat = 28, iconSize: CGFloat = 13,
         background: NSColor = PassportUI.elevatedSurface,
         hoverBackground: NSColor = NSColor(white: 1, alpha: 0.14),
         border: NSColor = PassportUI.border,
         tint: NSColor = .labelColor,
         tooltip: String, target: AnyObject, action: Selector) {
        self.size = size
        self.target = target
        self.action = action
        self.normalBackground = background
        self.hoverBackground = hoverBackground
        self.borderColor = border
        super.init(frame: NSRect(x: 0, y: 0, width: size, height: size))
        translatesAutoresizingMaskIntoConstraints = false
        wantsLayer = true
        layer?.cornerRadius = PassportUI.Corner.control
        layer?.borderWidth = 1
        layer?.borderColor = borderColor.cgColor
        layer?.backgroundColor = normalBackground.cgColor
        toolTip = tooltip
        setAccessibilityElement(true)
        setAccessibilityRole(.button)
        setAccessibilityLabel(tooltip)

        iconView.translatesAutoresizingMaskIntoConstraints = false
        iconView.wantsLayer = true
        iconView.unregisterDraggedTypes()
        iconView.imageScaling = .scaleNone
        iconView.contentTintColor = tint
        setSymbol(symbol, iconSize: iconSize, tooltip: tooltip)
        addSubview(iconView)
        NSLayoutConstraint.activate([
            widthAnchor.constraint(equalToConstant: size),
            heightAnchor.constraint(equalToConstant: size),
            iconView.centerXAnchor.constraint(equalTo: centerXAnchor),
            iconView.centerYAnchor.constraint(equalTo: centerYAnchor),
            iconView.widthAnchor.constraint(equalToConstant: size),
            iconView.heightAnchor.constraint(equalToConstant: size),
        ])
    }

    required init?(coder: NSCoder) { nil }

    func setSymbol(_ symbol: String, iconSize: CGFloat = 13, tooltip: String? = nil) {
        let cfg = NSImage.SymbolConfiguration(pointSize: iconSize, weight: .medium)
        iconView.image = NSImage(systemSymbolName: symbol, accessibilityDescription: tooltip ?? toolTip)?
            .withSymbolConfiguration(cfg)
        if let tooltip {
            toolTip = tooltip
            setAccessibilityLabel(tooltip)
        }
    }

    override func layout() {
        super.layout()
        if #unavailable(macOS 15.0), let layer = iconView.layer {
            CATransaction.begin()
            CATransaction.setDisableActions(true)
            layer.anchorPoint = CGPoint(x: 0.5, y: 0.5)
            layer.position = CGPoint(x: iconView.frame.midX, y: iconView.frame.midY)
            CATransaction.commit()
        }
    }

    func spinOnce() {
        if #available(macOS 15.0, *) {
            iconView.addSymbolEffect(.rotate.clockwise.byLayer, options: .nonRepeating)
            return
        }
        guard let layer = iconView.layer else { return }
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        layer.anchorPoint = CGPoint(x: 0.5, y: 0.5)
        layer.position = CGPoint(x: iconView.frame.midX, y: iconView.frame.midY)
        CATransaction.commit()
        let anim = CABasicAnimation(keyPath: "transform.rotation.z")
        anim.fromValue = 0
        anim.toValue = -2 * CGFloat.pi
        anim.duration = 0.55
        anim.timingFunction = CAMediaTimingFunction(name: .easeInEaseOut)
        layer.add(anim, forKey: "passport.spin")
    }

    override func updateTrackingAreas() {
        super.updateTrackingAreas()
        if let tracking { removeTrackingArea(tracking) }
        let area = NSTrackingArea(rect: bounds, options: [.mouseEnteredAndExited, .activeAlways], owner: self)
        addTrackingArea(area)
        tracking = area
    }

    override func mouseEntered(with event: NSEvent) {
        hovered = true
        if isEnabled { layer?.backgroundColor = hoverBackground.cgColor }
    }

    override func mouseExited(with event: NSEvent) {
        hovered = false
        layer?.backgroundColor = normalBackground.cgColor
    }

    override func mouseDown(with event: NSEvent) {
        guard isEnabled else { return }
        layer?.backgroundColor = NSColor(white: 1, alpha: 0.22).cgColor
    }

    override func mouseUp(with event: NSEvent) {
        layer?.backgroundColor = (hovered && isEnabled ? hoverBackground : normalBackground).cgColor
        guard isEnabled else { return }
        let point = convert(event.locationInWindow, from: nil)
        if bounds.contains(point), let target {
            NSApp.sendAction(action, to: target, from: self)
        }
    }
}

/// 统一连接状态胶囊（彩色圆点 + 状态文字），用于主窗口顶部与浮窗保持一致语义。
final class PassportStatusPill: NSView {
    private let dot = NSView()
    private let label = NSTextField(labelWithString: "—")

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        translatesAutoresizingMaskIntoConstraints = false
        wantsLayer = true
        layer?.cornerRadius = 12
        layer?.backgroundColor = PassportUI.elevatedSurface.cgColor
        layer?.borderWidth = 1
        layer?.borderColor = PassportUI.border.cgColor

        dot.translatesAutoresizingMaskIntoConstraints = false
        dot.wantsLayer = true
        dot.layer?.cornerRadius = 3.5
        dot.layer?.backgroundColor = NSColor.secondaryLabelColor.cgColor

        label.translatesAutoresizingMaskIntoConstraints = false
        label.font = .systemFont(ofSize: 12, weight: .medium)
        label.textColor = .secondaryLabelColor
        label.setContentHuggingPriority(.required, for: .horizontal)

        let stack = PassportUI.row([dot, label], spacing: 6)
        stack.translatesAutoresizingMaskIntoConstraints = false
        addSubview(stack)
        NSLayoutConstraint.activate([
            heightAnchor.constraint(equalToConstant: 24),
            dot.widthAnchor.constraint(equalToConstant: 7),
            dot.heightAnchor.constraint(equalToConstant: 7),
            stack.leadingAnchor.constraint(equalTo: leadingAnchor, constant: 10),
            stack.trailingAnchor.constraint(equalTo: trailingAnchor, constant: -10),
            stack.centerYAnchor.constraint(equalTo: centerYAnchor),
        ])
    }

    required init?(coder: NSCoder) { nil }

    func update(text: String, active: Bool) {
        label.stringValue = text
        let tint: NSColor = active ? accent : .secondaryLabelColor
        dot.layer?.backgroundColor = tint.cgColor
        label.textColor = active ? accent : .secondaryLabelColor
    }
}

enum PassportUI {
    enum Corner {
        static let popover: CGFloat = 14
        static let card: CGFloat = 12
        static let control: CGFloat = 8
    }

    enum Space {
        static let window: CGFloat = 20
        static let card: CGFloat = 14
        static let section: CGFloat = 14
        static let row: CGFloat = 10
        static let control: CGFloat = 8
    }

    enum ButtonKind {
        case primary, secondary, subtle, destructive
    }

    // 视觉令牌：与状态栏烟熏毛玻璃浮窗保持同一深炭色系与柔和描边。
    static let background = NSColor(srgbRed: 0.055, green: 0.067, blue: 0.075, alpha: 1)
    static let surface = NSColor(srgbRed: 0.086, green: 0.106, blue: 0.118, alpha: 1)
    static let elevatedSurface = NSColor(srgbRed: 0.122, green: 0.145, blue: 0.161, alpha: 1)
    static let border = NSColor(white: 1, alpha: 0.10)
    static let dividerColor = NSColor(white: 1, alpha: 0.08)
    static let warning = NSColor.systemOrange
    static let danger = NSColor(srgbRed: 1, green: 0.42, blue: 0.45, alpha: 1)

    static func style(_ window: NSWindow) {
        window.titlebarAppearsTransparent = true
        window.appearance = NSAppearance(named: .darkAqua)
        window.backgroundColor = background
    }

    static func label(_ title: String, size: CGFloat = 13, color: NSColor = .secondaryLabelColor,
                      weight: NSFont.Weight = .regular, wraps: Bool = false) -> NSTextField {
        let view = wraps ? NSTextField(wrappingLabelWithString: title) : NSTextField(labelWithString: title)
        view.font = .systemFont(ofSize: size, weight: weight)
        view.textColor = color
        return view
    }

    static func sectionTitle(_ title: String) -> NSTextField {
        let view = label(title, size: 11, color: .secondaryLabelColor, weight: .semibold)
        return view
    }

    static func divider(horizontal: Bool = true, translucent: Bool = false) -> NSView {
        let line = NSView()
        line.wantsLayer = true
        line.layer?.backgroundColor = (translucent ? NSColor(white: 1, alpha: 0.12) : dividerColor).cgColor
        if horizontal { line.heightAnchor.constraint(equalToConstant: 1).isActive = true }
        else { line.widthAnchor.constraint(equalToConstant: 1).isActive = true }
        return line
    }

    static func button(_ title: String, _ target: AnyObject, _ action: Selector,
                       kind: ButtonKind = .secondary, compact: Bool = false) -> NSButton {
        let button = NSButton(title: title, target: target, action: action)
        button.bezelStyle = .rounded
        button.isBordered = false
        button.wantsLayer = true
        button.layer?.cornerRadius = Corner.control
        switch kind {
        case .primary:
            button.layer?.backgroundColor = accent.cgColor
            button.contentTintColor = .black
        case .secondary:
            button.layer?.backgroundColor = elevatedSurface.cgColor
            button.layer?.borderWidth = 1
            button.layer?.borderColor = border.cgColor
            button.contentTintColor = .labelColor
        case .subtle:
            button.layer?.backgroundColor = NSColor(white: 1, alpha: 0.05).cgColor
            button.layer?.borderWidth = 1
            button.layer?.borderColor = border.cgColor
            button.contentTintColor = .labelColor
        case .destructive:
            button.layer?.backgroundColor = danger.cgColor
            button.contentTintColor = .black
        }
        let font = NSFont.systemFont(ofSize: compact ? 12 : 13, weight: .medium)
        button.font = font
        let height: CGFloat = compact ? 28 : 30
        button.heightAnchor.constraint(equalToConstant: height).isActive = true
        let titleWidth = (title as NSString).size(withAttributes: [.font: font]).width
        let minWidth: CGFloat = compact ? 64 : 84
        button.widthAnchor.constraint(greaterThanOrEqualToConstant: max(minWidth, ceil(titleWidth) + (compact ? 20 : 24))).isActive = true
        return button
    }

    // 兼容旧调用签名。
    static func button(_ title: String, _ target: AnyObject, _ action: Selector,
                       primary: Bool, destructive: Bool = false) -> NSButton {
        let kind: ButtonKind = destructive ? .destructive : (primary ? .primary : .secondary)
        return button(title, target, action, kind: kind)
    }

    static func inputField(value: String = "", placeholder: String = "", accessibilityLabel: String? = nil) -> NSTextField {
        let field = NSTextField(string: value)
        styleInput(field, placeholder: placeholder, accessibilityLabel: accessibilityLabel)
        return field
    }

    static func secureInputField(value: String = "", placeholder: String = "", accessibilityLabel: String? = nil) -> NSSecureTextField {
        let field = NSSecureTextField(string: value)
        styleInput(field, placeholder: placeholder, accessibilityLabel: accessibilityLabel)
        return field
    }

    private static func styleInput(_ field: NSTextField, placeholder: String, accessibilityLabel: String?) {
        field.placeholderString = placeholder
        if let accessibilityLabel { field.setAccessibilityLabel(accessibilityLabel) }
        field.font = .systemFont(ofSize: 13)
        field.textColor = .labelColor
        field.isBezeled = true
        field.bezelStyle = .roundedBezel
        field.drawsBackground = true
        field.backgroundColor = elevatedSurface
        field.focusRingType = .default
        field.heightAnchor.constraint(greaterThanOrEqualToConstant: 28).isActive = true
    }

    static func row(_ views: [NSView], spacing: CGFloat = Space.row) -> NSStackView {
        let stack = NSStackView(views: views)
        stack.orientation = .horizontal
        stack.alignment = .centerY
        stack.spacing = spacing
        return stack
    }

    static func column(_ views: [NSView], spacing: CGFloat = Space.row) -> NSStackView {
        let stack = NSStackView(views: views)
        stack.orientation = .vertical
        stack.alignment = .leading
        stack.spacing = spacing
        return stack
    }

    static func card(_ views: [NSView], inset: CGFloat = Space.card, spacing: CGFloat = 12) -> NSStackView {
        let stack = column(views, spacing: spacing)
        stack.edgeInsets = NSEdgeInsets(top: inset, left: inset, bottom: inset, right: inset)
        stack.wantsLayer = true
        stack.layer?.backgroundColor = surface.cgColor
        stack.layer?.cornerRadius = Corner.card
        stack.layer?.borderWidth = 1
        stack.layer?.borderColor = border.cgColor
        return stack
    }

    /// 自动插入 1px 内部分割线的分组设置卡片。
    static func groupedCard(_ rows: [NSView], horizontalInset: CGFloat = Space.card, verticalInset: CGFloat = 10) -> NSStackView {
        var arranged: [NSView] = []
        for (idx, item) in rows.enumerated() {
            if idx > 0 { arranged.append(divider(horizontal: true)) }
            arranged.append(item)
        }
        let card = column(arranged, spacing: 10)
        card.edgeInsets = NSEdgeInsets(top: verticalInset, left: horizontalInset, bottom: verticalInset, right: horizontalInset)
        card.wantsLayer = true
        card.layer?.backgroundColor = surface.cgColor
        card.layer?.cornerRadius = Corner.card
        card.layer?.borderWidth = 1
        card.layer?.borderColor = border.cgColor
        for item in arranged {
            item.widthAnchor.constraint(equalTo: card.widthAnchor, constant: -horizontalInset * 2).isActive = true
        }
        return card
    }

    /// 标准设置行：左侧标题 + 可选副标题（用于内联展示当前配置摘要），右侧放置控件或操作按钮。
    static func settingRow(title: String, subtitle: NSTextField? = nil, control: NSView) -> NSStackView {
        let titleLabel = label(title, size: 13, color: .labelColor, weight: .medium)
        let left: NSView
        if let subtitle {
            subtitle.font = .systemFont(ofSize: 11.5)
            subtitle.textColor = .secondaryLabelColor
            subtitle.lineBreakMode = .byTruncatingMiddle
            left = column([titleLabel, subtitle], spacing: 2)
        } else {
            left = titleLabel
        }
        left.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
        control.setContentHuggingPriority(.required, for: .horizontal)
        let r = row([left, NSView(), control], spacing: 12)
        r.heightAnchor.constraint(greaterThanOrEqualToConstant: subtitle == nil ? 30 : 38).isActive = true
        return r
    }

    static func fill(_ view: NSView, in parent: NSView, inset: CGFloat) {
        view.translatesAutoresizingMaskIntoConstraints = false
        parent.addSubview(view)
        NSLayoutConstraint.activate([
            view.leadingAnchor.constraint(equalTo: parent.leadingAnchor, constant: inset),
            view.trailingAnchor.constraint(equalTo: parent.trailingAnchor, constant: -inset),
            view.topAnchor.constraint(equalTo: parent.topAnchor, constant: inset),
            view.bottomAnchor.constraint(equalTo: parent.bottomAnchor, constant: -inset),
        ])
    }
}

final class PassportDialog: NSObject, NSWindowDelegate {
    let panel: NSPanel

    init(title: String, detail: String, content: NSView? = nil, confirm: String = appText("完成", "Done"),
         cancel: String? = nil, destructive: Bool = false) {
        panel = NSPanel(contentRect: .zero, styleMask: [.titled, .closable], backing: .buffered, defer: false)
        super.init()
        panel.title = title
        panel.titleVisibility = .hidden
        panel.isReleasedWhenClosed = false
        panel.delegate = self
        PassportUI.style(panel)
        let heading = PassportUI.label(title, size: 16, color: .labelColor, weight: .semibold)
        let description = PassportUI.label(detail, size: 13, color: .secondaryLabelColor, wraps: true)
        let cardViews: [NSView] = content.map { [description, $0] } ?? [description]
        let contents = PassportUI.card(cardViews, inset: PassportUI.Space.card, spacing: 12)
        let innerWidth: CGFloat = 412
        description.widthAnchor.constraint(equalToConstant: innerWidth).isActive = true
        if let content { content.widthAnchor.constraint(equalToConstant: innerWidth).isActive = true }
        var buttons: [NSView] = [NSView()]
        if let cancel {
            let dismiss = PassportUI.button(cancel, self, #selector(cancelDialog), kind: .secondary)
            dismiss.keyEquivalent = "\u{1b}"
            buttons.append(dismiss)
        }
        let proceed = PassportUI.button(confirm, self, #selector(confirmDialog),
                                        kind: destructive ? .destructive : .primary)
        if !destructive { proceed.keyEquivalent = "\r" }
        buttons.append(proceed)
        let actions = PassportUI.row(buttons, spacing: PassportUI.Space.control)
        let stack = PassportUI.column([heading, contents, actions], spacing: PassportUI.Space.section)
        contents.widthAnchor.constraint(equalToConstant: innerWidth + PassportUI.Space.card * 2).isActive = true
        actions.widthAnchor.constraint(equalTo: contents.widthAnchor).isActive = true
        PassportUI.fill(stack, in: panel.contentView!, inset: PassportUI.Space.window)
        let height = stack.fittingSize.height + PassportUI.Space.window * 2
        panel.setContentSize(NSSize(width: innerWidth + PassportUI.Space.card * 2 + PassportUI.Space.window * 2, height: height))
        panel.initialFirstResponder = content as? NSTextField
        panel.center()
    }

    func run() -> Bool {
        let result = NSApp.runModal(for: panel)
        panel.orderOut(nil)
        return result == .OK
    }

    func windowShouldClose(_ sender: NSWindow) -> Bool {
        cancelDialog()
        return false
    }

    @objc private func confirmDialog() { NSApp.stopModal(withCode: .OK) }
    @objc private func cancelDialog() { NSApp.stopModal(withCode: .cancel) }
}
