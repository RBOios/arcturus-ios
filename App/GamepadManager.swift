import Foundation
import GameController

/// App-level actions a physical button can trigger, same numbering as the
/// Android Prefs: 100 + PAD function for game functions, small numbers for
/// app functions.
enum PadAction {
    static let ff = 3, ffToggle = 4, qsave = 5, qload = 6, slotPrev = 7, slotNext = 8
    static let menu = 9, mouse = 10, minimap = 11, fullmap = 12, journal = 13
    static func pad(_ f: Int) -> Int { 100 + f }

    /// (action, Korean name) in the Android button-settings order.
    static let all: [(Int, String)] = [
        (pad(4), "결정 · 말하기"), (pad(5), "취소 · 창 닫기"),
        (pad(19), "다이어리 / 오른쪽 클릭"), (pad(17), "지역 지도 (F5)"),
        (pad(10), "마우스 왼쪽 버튼"), (pad(11), "마우스 오른쪽 버튼"),
        (mouse, "스틱으로 포인터 조작 켜기/끄기"), (ff, "배속"),
        (minimap, "지도 (끄기→미니맵→전체)"), (fullmap, "전체 지도"), (journal, "퀘스트 일지"),
        (qsave, "빠른 저장"), (qload, "빠른 불러오기"),
        (slotPrev, "이전 저장 슬롯"), (slotNext, "다음 저장 슬롯"), (menu, "앱 메뉴"),
        (pad(0), "이동 위"), (pad(3), "이동 아래"), (pad(1), "이동 왼쪽"), (pad(2), "이동 오른쪽"),
        (pad(6), "카메라 왼쪽 회전"), (pad(7), "카메라 오른쪽 회전"),
        (pad(8), "카메라 위로"), (pad(9), "카메라 아래로"),
        (pad(15), "나침반 목표 이전 (F3)"), (pad(16), "나침반 목표 다음 (F4)"),
        (pad(13), "게임 화면으로 (F1)"), (pad(14), "다이어리 (F2)"),
        (pad(18), "스페이스"), (pad(12), "게임 끝내기 화면 (ESC)"),
    ]
}

/// Physical gamepad input through the GameController framework, mapped to
/// PadAction values. Sticks are reported with down as +y, like the virtual
/// pad sends them (GameController reports up as +y, so y is negated).
final class GamepadManager {
    static let shared = GamepadManager()
    private init() {}

    /// (id, display name) for every mappable physical button.
    static let buttons: [(String, String)] = [
        ("a", "A"), ("b", "B"), ("x", "X"), ("y", "Y"),
        ("l1", "L1"), ("r1", "R1"), ("l2", "L2"), ("r2", "R2"),
        ("l3", "L3"), ("r3", "R3"), ("menu", "Menu"),
        // Virtual-pad only (no physical button on iOS), listed so the button
        // settings show their assignments like Android does.
        ("select", "SELECT"), ("start", "START"),
        ("s1", "S1"), ("s2", "S2"), ("s3", "S3"), ("s4", "S4"),
        ("dpadUp", "십자 위"), ("dpadDown", "십자 아래"),
        ("dpadLeft", "십자 왼쪽"), ("dpadRight", "십자 오른쪽"),
        // Hardware keyboard (Android 1.3.5): Enter confirms. The d-pad
        // centre has no iOS counterpart to expose.
        ("enter", "Enter"), ("keypadEnter", "숫자판 Enter"),
    ]
    static func buttonName(_ id: String) -> String {
        buttons.first { $0.0 == id }?.1 ?? id
    }

    /// Android default mapping, adapted to the buttons iOS exposes.
    static let defaultMap: [String: Int] = [
        "dpadUp": PadAction.pad(0), "dpadDown": PadAction.pad(3),
        "dpadLeft": PadAction.pad(1), "dpadRight": PadAction.pad(2),
        "a": PadAction.pad(4), "b": PadAction.pad(5),
        "y": PadAction.pad(10), "x": PadAction.pad(19),
        "l1": PadAction.qload, "r1": PadAction.mouse,
        "l2": PadAction.minimap, "r2": PadAction.ff,
        "l3": PadAction.pad(17), "r3": PadAction.pad(10),
        "menu": PadAction.menu,
        "select": PadAction.ffToggle,
        /* the on-screen pad's START (Android KEYCODE_BUTTON_START) */
        "start": PadAction.menu,
        /* the on-screen pad's spare buttons */
        "s1": PadAction.qsave, "s2": PadAction.pad(15),
        "s3": PadAction.pad(16), "s4": PadAction.pad(12),
        "enter": PadAction.pad(4), "keypadEnter": PadAction.pad(4),
    ]

    var onAction: ((Int, Bool) -> Void)?
    /// Raw button id, before the button-settings mapping. The first-run
    /// screen answers the physical A/B themselves, like Android's menu keys.
    var onRawButton: ((String, Bool) -> Void)?
    var onSticks: ((Float, Float, Float, Float) -> Void)?
    /// While set, the next physical press is consumed for button assignment.
    var onCapture: ((String) -> Void)?
    var onConnectionChange: ((Bool) -> Void)?

    private(set) var controller: GCController?
    var isConnected: Bool { controller != nil }
    var controllerName: String? { controller?.vendorName }

    private var lx: Float = 0, ly: Float = 0, rx: Float = 0, ry: Float = 0

    func start() {
        NotificationCenter.default.addObserver(
            self, selector: #selector(connected(_:)),
            name: .GCControllerDidConnect, object: nil)
        NotificationCenter.default.addObserver(
            self, selector: #selector(disconnected(_:)),
            name: .GCControllerDidDisconnect, object: nil)
        if let first = GCController.controllers().first { attach(first) }
        NotificationCenter.default.addObserver(
            self, selector: #selector(keyboardConnected(_:)),
            name: .GCKeyboardDidConnect, object: nil)
        attachKeyboard()
    }

    /* Hardware keyboard: Enter and keypad Enter confirm, through the same
       capture / raw / mapped path as a pad button (Android 1.3.5). */
    private var keysDown = Set<String>()
    @objc private func keyboardConnected(_ note: Notification) { attachKeyboard() }
    private func attachKeyboard() {
        guard let input = GCKeyboard.coalesced?.keyboardInput else { return }
        input.keyChangedHandler = { [weak self] _, _, keyCode, pressed in
            guard let self else { return }
            let id: String
            switch keyCode {
            case .returnOrEnter: id = "enter"
            case .keypadEnter: id = "keypadEnter"
            default: return
            }
            // One press, one event: repeats never re-fire (Android menu
            // key-repeat guard).
            if pressed {
                guard keysDown.insert(id).inserted else { return }
            } else {
                keysDown.remove(id)
            }
            if pressed, let capture = self.onCapture {
                self.onCapture = nil
                capture(id)
                return
            }
            self.onRawButton?(id, pressed)
            if let action = Prefs.shared.gamepadMap[id] {
                self.onAction?(action, pressed)
            }
        }
    }

    @objc private func connected(_ note: Notification) {
        guard let c = note.object as? GCController else { return }
        if controller == nil { attach(c) }
        onConnectionChange?(true)
    }

    @objc private func disconnected(_ note: Notification) {
        guard let c = note.object as? GCController, c === controller else { return }
        controller = nil
        lx = 0; ly = 0; rx = 0; ry = 0
        onSticks?(0, 0, 0, 0)
        onConnectionChange?(false)
        if let next = GCController.controllers().first { attach(next) }
    }

    private func attach(_ c: GCController) {
        controller = c
        guard let pad = c.extendedGamepad else { return }
        let inputs: [(String, GCControllerButtonInput)] = [
            ("a", pad.buttonA), ("b", pad.buttonB),
            ("x", pad.buttonX), ("y", pad.buttonY),
            ("l1", pad.leftShoulder), ("r1", pad.rightShoulder),
            ("l2", pad.leftTrigger), ("r2", pad.rightTrigger),
            ("menu", pad.buttonMenu),
            ("dpadUp", pad.dpad.up), ("dpadDown", pad.dpad.down),
            ("dpadLeft", pad.dpad.left), ("dpadRight", pad.dpad.right),
        ]
        for (id, input) in inputs { wire(id, input) }
        if let b = pad.leftThumbstickButton { wire("l3", b) }
        if let b = pad.rightThumbstickButton { wire("r3", b) }

        pad.leftThumbstick.valueChangedHandler = { [weak self] _, x, y in
            guard let self else { return }
            self.lx = self.dead(x); self.ly = self.dead(-y)
            self.sendSticks()
        }
        pad.rightThumbstick.valueChangedHandler = { [weak self] _, x, y in
            guard let self else { return }
            self.rx = self.dead(x); self.ry = self.dead(-y)
            self.sendSticks()
        }
        onConnectionChange?(true)
    }

    private func wire(_ id: String, _ input: GCControllerButtonInput) {
        input.pressedChangedHandler = { [weak self] _, _, pressed in
            guard let self else { return }
            if pressed, let capture = self.onCapture {
                self.onCapture = nil
                capture(id)
                return
            }
            self.onRawButton?(id, pressed)
            if let action = Prefs.shared.gamepadMap[id] {
                self.onAction?(action, pressed)
            }
        }
    }

    private func dead(_ v: Float) -> Float { abs(v) < 0.15 ? 0 : v }
    private func sendSticks() { onSticks?(lx, ly, rx, ry) }
}
