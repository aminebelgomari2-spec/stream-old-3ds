import ApplicationServices
import Foundation

// Ordre des bits : voir source/protocol.h
let buttonNames = ["A", "B", "X", "Y", "L", "R", "ZL", "ZR", "L3", "R3", "START", "SELECT",
                   "UP", "DOWN", "LEFT", "RIGHT", "MENU", "MOUSE_L", "MOUSE_R",
                   "SCROLL_UP", "SCROLL_DOWN", "ENTER"]

let keyCodes: [String: CGKeyCode] = [
    "a": 0, "s": 1, "d": 2, "f": 3, "h": 4, "g": 5, "z": 6, "x": 7, "c": 8, "v": 9, "b": 11,
    "q": 12, "w": 13, "e": 14, "r": 15, "y": 16, "t": 17, "1": 18, "2": 19, "3": 20, "4": 21,
    "6": 22, "5": 23, "9": 25, "7": 26, "8": 28, "0": 29, "o": 31, "u": 32, "i": 34, "p": 35,
    "l": 37, "j": 38, "k": 40, "n": 45, "m": 46,
    "return": 36, "tab": 48, "space": 49, "delete": 51, "escape": 53, "command": 55, "shift": 56,
    "option": 58, "control": 59, "left": 123, "right": 124, "down": 125, "up": 126,
]

struct PadState {
    var buttons: UInt32 = 0
    var cx: Double = 0, cy: Double = 0      // circle pad, -1...1, y vers le bas
    var sx: Double = 0, sy: Double = 0      // joystick tactile
    var mouseMode = false
}

final class InputInjector {
    let config: Config
    let dryRun: Bool
    private(set) var state = PadState()
    private var held = Set<String>()        // actions actuellement enfoncees
    private let source = CGEventSource(stateID: .hidSystemState)
    private var lastClick = Date.distantPast
    private var clickCount: Int64 = 1
    private var restX = 0.0, restY = 0.0, scrollRest = 0.0

    init(config: Config, dryRun: Bool) {
        self.config = config
        self.dryRun = dryRun
    }

    func apply(_ s: PadState) {
        state = s
        var want = Set<String>()
        let map = s.mouseMode ? config.mouse : config.game
        for (bit, name) in buttonNames.enumerated() where s.buttons & (1 << bit) != 0 {
            if let action = map[name] { want.insert(action) }
        }
        if !s.mouseMode && config.circlePad.count == 4 {
            if s.cy < -0.3 { want.insert(config.circlePad[0]) }
            if s.cy > 0.3 { want.insert(config.circlePad[1]) }
            if s.cx < -0.3 { want.insert(config.circlePad[2]) }
            if s.cx > 0.3 { want.insert(config.circlePad[3]) }
        }
        let released = held.subtracting(want), pressed = want.subtracting(held)
        for a in released { held.remove(a); emit(a, down: false) }
        for a in pressed.sorted() { held.insert(a); emit(a, down: true) }
    }

    func releaseAll() { apply(PadState()) }

    // appele environ 120 fois par seconde
    func tick(_ dt: Double) {
        var x = state.sx, y = state.sy
        if state.mouseMode { x += state.cx; y += state.cy }
        let mag = min(1, (x * x + y * y).squareRoot())
        if mag > 0.08 {
            let speed = state.mouseMode ? config.mouseSpeed : config.lookSpeed
            // courbe : precis au centre, rapide au bord
            let v = speed * (0.25 * mag + 0.75 * mag * mag * mag) * dt / max(0.001, (x * x + y * y).squareRoot())
            restX += x * v
            restY += y * v
            let dx = restX.rounded(.towardZero), dy = restY.rounded(.towardZero)
            restX -= dx
            restY -= dy
            if dx != 0 || dy != 0 { move(dx, dy) }
        }
        var scroll = 0.0
        if held.contains("scrollup") { scroll += 700 * dt }
        if held.contains("scrolldown") { scroll -= 700 * dt }
        if scroll != 0 && !dryRun {
            scrollRest += scroll
            let n = scrollRest.rounded(.towardZero)
            scrollRest -= n
            CGEvent(scrollWheelEvent2Source: source, units: .pixel, wheelCount: 1,
                    wheel1: Int32(n), wheel2: 0, wheel3: 0)?.post(tap: .cghidEventTap)
        }
    }

    func type(_ text: String) {
        if dryRun { print("TEXTE \(text)"); return }
        for ch in text {
            var utf16 = Array(String(ch).utf16)
            for down in [true, false] {
                let e = CGEvent(keyboardEventSource: source, virtualKey: 0, keyDown: down)
                e?.keyboardSetUnicodeString(stringLength: utf16.count, unicodeString: &utf16)
                e?.flags = []
                e?.post(tap: .cghidEventTap)
            }
            usleep(2000)
        }
    }

    private var flags: CGEventFlags {
        var f: CGEventFlags = []
        if held.contains("shift") { f.insert(.maskShift) }
        if held.contains("control") { f.insert(.maskControl) }
        if held.contains("option") { f.insert(.maskAlternate) }
        if held.contains("command") { f.insert(.maskCommand) }
        return f
    }

    private var cursor: CGPoint { CGEvent(source: nil)?.location ?? .zero }

    private func move(_ dx: Double, _ dy: Double) {
        if dryRun { print("SOURIS \(Int(dx)) \(Int(dy))"); return }
        var p = cursor
        let b = CGDisplayBounds(CGMainDisplayID())
        p.x = min(max(p.x + dx, b.minX), b.maxX - 1)
        p.y = min(max(p.y + dy, b.minY), b.maxY - 1)
        let type: CGEventType = held.contains("leftclick") ? .leftMouseDragged
            : held.contains("rightclick") ? .rightMouseDragged : .mouseMoved
        let button: CGMouseButton = held.contains("rightclick") ? .right : .left
        let e = CGEvent(mouseEventSource: source, mouseType: type, mouseCursorPosition: p, mouseButton: button)
        // les jeux lisent le deplacement relatif
        e?.setIntegerValueField(.mouseEventDeltaX, value: Int64(dx))
        e?.setIntegerValueField(.mouseEventDeltaY, value: Int64(dy))
        e?.flags = flags
        e?.post(tap: .cghidEventTap)
    }

    private func emit(_ action: String, down: Bool) {
        if dryRun { print("TOUCHE \(action) \(down ? "bas" : "haut")"); return }
        switch action {
        case "leftclick", "rightclick":
            let left = action == "leftclick"
            if down && left {
                clickCount = Date().timeIntervalSince(lastClick) < 0.4 ? clickCount + 1 : 1
                lastClick = Date()
            }
            let type: CGEventType = left ? (down ? .leftMouseDown : .leftMouseUp)
                                         : (down ? .rightMouseDown : .rightMouseUp)
            let e = CGEvent(mouseEventSource: source, mouseType: type, mouseCursorPosition: cursor,
                            mouseButton: left ? .left : .right)
            e?.setIntegerValueField(.mouseEventClickState, value: left ? clickCount : 1)
            e?.flags = flags
            e?.post(tap: .cghidEventTap)
        case "scrollup", "scrolldown":
            break // gere dans tick()
        default:
            guard let code = keyCodes[action] else { print("Touche inconnue dans la config : \(action)"); return }
            let e = CGEvent(keyboardEventSource: source, virtualKey: code, keyDown: down)
            e?.flags = flags
            e?.post(tap: .cghidEventTap)
        }
    }
}
