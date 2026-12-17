import AppKit

let accent = NSColor(srgbRed: 0.196, green: 0.941, blue: 0.549, alpha: 1)

// 三处都使用同一个字标路径，状态栏交给系统着色。
func drawPassportMark(in rect: NSRect, color: NSColor) {
    NSGraphicsContext.saveGraphicsState()
    let transform = NSAffineTransform()
    transform.translateX(by: rect.minX, yBy: rect.minY)
    transform.scaleX(by: rect.width / 24, yBy: rect.height / 24)
    transform.concat()
    color.setStroke()
    color.setFill()
    let center = NSPoint(x: 12, y: 12)
    let ring = NSBezierPath()
    ring.lineWidth = 1.7
    ring.lineCapStyle = .round
    ring.appendArc(withCenter: center, radius: 9.35, startAngle: 20, endAngle: 153, clockwise: false)
    ring.move(to: NSPoint(x: 3.36, y: 8.42))
    ring.appendArc(withCenter: center, radius: 9.35, startAngle: 202.5, endAngle: 333, clockwise: false)
    ring.stroke()
    NSBezierPath(ovalIn: NSRect(x: 19.45, y: 13.95, width: 2.6, height: 2.6)).fill()
    NSBezierPath(ovalIn: NSRect(x: 1.95, y: 7.45, width: 2.6, height: 2.6)).fill()

    let letter = NSBezierPath()
    letter.lineWidth = 2.15
    letter.lineCapStyle = .round
    letter.lineJoinStyle = .round
    letter.move(to: NSPoint(x: 9.2, y: 7.1))
    letter.line(to: NSPoint(x: 9.2, y: 16.9))
    letter.line(to: NSPoint(x: 13, y: 16.9))
    letter.curve(to: NSPoint(x: 13, y: 11.4), controlPoint1: NSPoint(x: 17.25, y: 16.9), controlPoint2: NSPoint(x: 17.25, y: 11.4))
    letter.line(to: NSPoint(x: 9.2, y: 11.4))
    letter.stroke()
    NSGraphicsContext.restoreGraphicsState()
}

enum MenuBarDisplayStyle: String, CaseIterable {
    case stacked = "stacked"
    case bars = "bars"
    case iconOnly = "iconOnly"

    static func saved() -> MenuBarDisplayStyle {
        guard let raw = UserDefaults.standard.string(forKey: "menuBarStyle"),
              let style = MenuBarDisplayStyle(rawValue: raw) else { return .stacked }
        return style
    }

    func save() { UserDefaults.standard.set(rawValue, forKey: "menuBarStyle") }
}

enum MenuBarTaskIndicator: String, CaseIterable {
    case letterTint = "letterTint" // 方案 B：活跃服务的 C/G 字母变绿（零额外宽度）
    case rowDot = "rowDot"         // 方案 A：每行左侧固定占位独立小绿点

    static func saved() -> MenuBarTaskIndicator {
        guard let raw = UserDefaults.standard.string(forKey: "menuBarTaskIndicator"),
              let value = MenuBarTaskIndicator(rawValue: raw) else { return .letterTint }
        return value
    }

    func save() { UserDefaults.standard.set(rawValue, forKey: "menuBarTaskIndicator") }
}

struct MenuBarSlot {
    let prefix: String
    let primary: Int?   // 5h 主窗口余量（0..100）
    let secondary: Int? // 7d 次窗口余量（0..100，可选）
    let primaryStale: Bool
    let secondaryStale: Bool
    var isActive: Bool = false
}

func passportMenuSymbol() -> NSImage {
    let image = NSImage(size: NSSize(width: 20, height: 20), flipped: false) { rect in
        drawPassportMark(in: rect, color: .black)
        return true
    }
    image.accessibilityDescription = "Passport Sync"
    image.isTemplate = true
    return image
}

private func menuBarIsDark() -> Bool {
    NSAppearance.currentDrawing().bestMatch(from: [.darkAqua, .aqua]) == .darkAqua
}

private func menuBarPrimaryInk() -> NSColor {
    menuBarIsDark() ? .white : .black
}

// 浅色菜单栏使用高对比深翠绿，深色菜单栏使用亮薄荷绿，确保 C/G 字母与圆点在两种外观下都清晰醒目。
private func menuBarActiveGreen() -> NSColor {
    menuBarIsDark() ? accent : NSColor(srgbRed: 0.0, green: 0.62, blue: 0.32, alpha: 1)
}

private func menuBarValueColor(_ remaining: Int?, stale: Bool, accentWhenNormal: Bool) -> NSColor {
    let ink = menuBarPrimaryInk()
    guard let remaining, !stale else { return ink.withAlphaComponent(0.55) }
    if remaining <= 10 { return .systemRed }
    if remaining <= 20 { return .systemOrange }
    return accentWhenNormal ? menuBarActiveGreen() : ink
}

private func menuBarAttributedLine(_ slot: MenuBarSlot, font: NSFont, boldFont: NSFont,
                                   highlightPrefix: Bool) -> NSAttributedString {
    let ink = menuBarPrimaryInk()
    let muted = ink.withAlphaComponent(0.55)
    let useActiveTint = highlightPrefix && slot.isActive
    let prefixColor: NSColor
    if useActiveTint {
        prefixColor = menuBarActiveGreen()
    } else if slot.primary == nil && slot.secondary == nil {
        prefixColor = muted
    } else {
        prefixColor = ink
    }
    let result = NSMutableAttributedString(
        string: slot.prefix,
        attributes: [.font: useActiveTint ? boldFont : font, .foregroundColor: prefixColor]
    )
    result.append(NSAttributedString(string: " ", attributes: [.font: font, .foregroundColor: ink]))
    if let primary = slot.primary {
        let primaryColor = menuBarValueColor(primary, stale: slot.primaryStale, accentWhenNormal: false)
        if let secondary = slot.secondary {
            result.append(NSAttributedString(string: "\(primary)%", attributes: [.font: font, .foregroundColor: primaryColor]))
            result.append(NSAttributedString(string: "/", attributes: [.font: font, .foregroundColor: muted]))
            let secondaryColor = menuBarValueColor(secondary, stale: slot.secondaryStale, accentWhenNormal: false)
            result.append(NSAttributedString(string: "\(secondary)%", attributes: [.font: font, .foregroundColor: secondaryColor]))
        } else {
            result.append(NSAttributedString(string: "\(primary)%", attributes: [.font: font, .foregroundColor: primaryColor]))
        }
    } else {
        result.append(NSAttributedString(string: "--", attributes: [.font: font, .foregroundColor: muted]))
    }
    return result
}

// 渲染状态栏图标：双行数值模式下支持「字母变绿（方案 B）」与「每行独立绿点（方案 A）」切换；无字母样式使用分项圆点。
func passportMenuBarImage(style: MenuBarDisplayStyle, top: MenuBarSlot, bottom: MenuBarSlot?,
                          dualService: Bool = true,
                          taskIndicator: MenuBarTaskIndicator = .letterTint) -> NSImage {
    let anyActive = top.isActive || (bottom?.isActive == true)
    if style == .iconOnly && !anyActive {
        return passportMenuSymbol()
    }
    let font = NSFont.monospacedDigitSystemFont(ofSize: 10, weight: .semibold)
    let boldFont = NSFont.monospacedDigitSystemFont(ofSize: 10, weight: .bold)
    let stackedTextX: CGFloat = taskIndicator == .rowDot ? 30 : 23
    let width: CGFloat
    switch style {
    case .iconOnly: width = 20
    case .bars: width = 59
    case .stacked:
        let measure: (MenuBarSlot) -> CGFloat = { slot in
            let text: String
            if let p = slot.primary {
                text = slot.secondary.map { "\(slot.prefix) \(p)%/\($0)%" } ?? "\(slot.prefix) \(p)%"
            } else {
                text = "\(slot.prefix) --"
            }
            return (text as NSString).size(withAttributes: [.font: boldFont]).width
        }
        let textWidth = max(measure(top), bottom.map(measure) ?? 0)
        width = ceil(stackedTextX + textWidth + 2)
    }
    let image = NSImage(size: NSSize(width: width, height: 22), flipped: false) { _ in
        let ink = menuBarPrimaryInk()
        let activeColor = menuBarActiveGreen()
        let markRect = style == .iconOnly
            ? NSRect(x: 0.5, y: 1, width: 19, height: 19)
            : NSRect(x: 0.5, y: 1.5, width: 19, height: 19)
        drawPassportMark(in: markRect, color: ink)
        switch style {
        case .iconOnly:
            activeColor.setFill()
            if dualService && bottom != nil {
                if top.isActive {
                    NSBezierPath(ovalIn: NSRect(x: 15.2, y: 14.5, width: 4.4, height: 4.4)).fill()
                }
                if bottom?.isActive == true {
                    NSBezierPath(ovalIn: NSRect(x: 15.2, y: 2.0, width: 4.4, height: 4.4)).fill()
                }
            } else if anyActive {
                NSBezierPath(ovalIn: NSRect(x: 15, y: 1.5, width: 5, height: 5)).fill()
            }
        case .stacked:
            let highlightPrefix = taskIndicator == .letterTint
            let dotSize: CGFloat = 4.4
            // 用字体真实 descender 与 capHeight 计算大写字母 C/G 的视觉垂直中心，避免绿点偏下。
            let capMidOffset = -font.descender + (font.capHeight - dotSize) / 2
            let drawDotIfNeeded: (Bool, CGFloat) -> Void = { active, lineOriginY in
                guard taskIndicator == .rowDot, active else { return }
                activeColor.setFill()
                let dotY = lineOriginY + capMidOffset + 0.5
                NSBezierPath(ovalIn: NSRect(x: 22.8, y: dotY, width: dotSize, height: dotSize)).fill()
            }
            if let bottom {
                drawDotIfNeeded(top.isActive, 10.5)
                drawDotIfNeeded(bottom.isActive, -0.5)
                menuBarAttributedLine(top, font: font, boldFont: boldFont, highlightPrefix: highlightPrefix)
                    .draw(at: NSPoint(x: stackedTextX, y: 10.5))
                menuBarAttributedLine(bottom, font: font, boldFont: boldFont, highlightPrefix: highlightPrefix)
                    .draw(at: NSPoint(x: stackedTextX, y: -0.5))
            } else {
                drawDotIfNeeded(top.isActive, 5)
                menuBarAttributedLine(top, font: font, boldFont: boldFont, highlightPrefix: highlightPrefix)
                    .draw(at: NSPoint(x: stackedTextX, y: 5))
            }
        case .bars:
            let drawOneBar: (Int?, Bool, NSRect) -> Void = { remaining, stale, track in
                ink.withAlphaComponent(0.22).setFill()
                NSBezierPath(roundedRect: track, xRadius: 2, yRadius: 2).fill()
                if let remaining, remaining > 0 {
                    let fillWidth = max(3, track.width * CGFloat(min(remaining, 100)) / 100)
                    menuBarValueColor(remaining, stale: stale, accentWhenNormal: true).setFill()
                    NSBezierPath(roundedRect: NSRect(x: track.minX, y: track.minY, width: fillWidth, height: track.height),
                                 xRadius: 2, yRadius: 2).fill()
                }
            }
            let drawSlotBars: (MenuBarSlot, CGFloat) -> Void = { slot, y in
                if slot.isActive {
                    activeColor.setFill()
                    NSBezierPath(ovalIn: NSRect(x: 22.5, y: y + 0.2, width: 3.6, height: 3.6)).fill()
                }
                if slot.secondary != nil {
                    drawOneBar(slot.primary, slot.primaryStale, NSRect(x: 28, y: y, width: 13, height: 4))
                    drawOneBar(slot.secondary, slot.secondaryStale, NSRect(x: 43, y: y, width: 13, height: 4))
                } else {
                    drawOneBar(slot.primary, slot.primaryStale, NSRect(x: 28, y: y, width: 28, height: 4))
                }
            }
            if let bottom {
                drawSlotBars(top, 13)
                drawSlotBars(bottom, 5)
            } else {
                drawSlotBars(top, 9)
            }
        }
        return true
    }
    image.accessibilityDescription = "Passport Sync"
    image.isTemplate = false
    return image
}

final class QuotaMeter: NSView {
    var value: Double = 0 { didSet { needsDisplay = true } }
    var barColor: NSColor = accent { didSet { needsDisplay = true } }
    override func draw(_ dirtyRect: NSRect) {
        NSColor(white: 1, alpha: 0.14).setFill()
        NSBezierPath(roundedRect: bounds, xRadius: 3, yRadius: 3).fill()
        guard value > 0 else { return }
        barColor.setFill()
        NSBezierPath(roundedRect: NSRect(x: 0, y: 0, width: bounds.width * min(value, 100) / 100, height: bounds.height), xRadius: 3, yRadius: 3).fill()
    }
}
