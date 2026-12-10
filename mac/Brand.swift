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

struct MenuBarSlot {
    let prefix: String
    let primary: Int?   // 5h 主窗口余量（0..100）
    let secondary: Int? // 7d 次窗口余量（0..100，可选）
    let primaryStale: Bool
    let secondaryStale: Bool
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

private func menuBarPrimaryInk() -> NSColor {
    let isDark = NSAppearance.currentDrawing().bestMatch(from: [.darkAqua, .aqua]) == .darkAqua
    return isDark ? .white : .black
}

private func menuBarValueColor(_ remaining: Int?, stale: Bool, accentWhenNormal: Bool) -> NSColor {
    let ink = menuBarPrimaryInk()
    guard let remaining, !stale else { return ink.withAlphaComponent(0.55) }
    if remaining <= 10 { return .systemRed }
    if remaining <= 20 { return .systemOrange }
    return accentWhenNormal ? accent : ink
}

private func menuBarAttributedLine(_ slot: MenuBarSlot, font: NSFont) -> NSAttributedString {
    let ink = menuBarPrimaryInk()
    let muted = ink.withAlphaComponent(0.55)
    let result = NSMutableAttributedString(
        string: "\(slot.prefix) ",
        attributes: [.font: font, .foregroundColor: slot.primary == nil && slot.secondary == nil ? muted : ink]
    )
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

// 渲染状态栏图标：支持双行紧排数值（默认，每行同时展示 5h/7d）、迷你进度条和仅图标三种样式，自适应浅/深色菜单栏。
func passportMenuBarImage(style: MenuBarDisplayStyle, top: MenuBarSlot, bottom: MenuBarSlot?,
                          hasActiveTasks: Bool) -> NSImage {
    if style == .iconOnly && !hasActiveTasks {
        return passportMenuSymbol()
    }
    let font = NSFont.monospacedDigitSystemFont(ofSize: 10, weight: .semibold)
    let width: CGFloat
    switch style {
    case .iconOnly: width = 20
    case .bars: width = 54
    case .stacked:
        let measure: (MenuBarSlot) -> CGFloat = { slot in
            let text: String
            if let p = slot.primary {
                text = slot.secondary.map { "\(slot.prefix) \(p)%/\($0)%" } ?? "\(slot.prefix) \(p)%"
            } else {
                text = "\(slot.prefix) --"
            }
            return (text as NSString).size(withAttributes: [.font: font]).width
        }
        let textWidth = max(measure(top), bottom.map(measure) ?? 0)
        width = ceil(23 + textWidth + 2)
    }
    let image = NSImage(size: NSSize(width: width, height: 22), flipped: false) { _ in
        let ink = menuBarPrimaryInk()
        let markRect = style == .iconOnly
            ? NSRect(x: 0.5, y: 1, width: 19, height: 19)
            : NSRect(x: 0.5, y: 1.5, width: 19, height: 19)
        drawPassportMark(in: markRect, color: ink)
        if hasActiveTasks {
            let dotRect = NSRect(x: 15, y: 1.5, width: 5, height: 5)
            accent.setFill()
            NSBezierPath(ovalIn: dotRect).fill()
        }
        switch style {
        case .iconOnly:
            break
        case .stacked:
            if let bottom {
                menuBarAttributedLine(top, font: font).draw(at: NSPoint(x: 23, y: 10.5))
                menuBarAttributedLine(bottom, font: font).draw(at: NSPoint(x: 23, y: -0.5))
            } else {
                menuBarAttributedLine(top, font: font).draw(at: NSPoint(x: 23, y: 5))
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
                if slot.secondary != nil {
                    drawOneBar(slot.primary, slot.primaryStale, NSRect(x: 23, y: y, width: 13, height: 4))
                    drawOneBar(slot.secondary, slot.secondaryStale, NSRect(x: 38, y: y, width: 13, height: 4))
                } else {
                    drawOneBar(slot.primary, slot.primaryStale, NSRect(x: 23, y: y, width: 28, height: 4))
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
