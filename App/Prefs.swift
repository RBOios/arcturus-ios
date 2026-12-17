import Foundation

/// App settings, mirroring the Android Prefs defaults where they apply to iOS.
/// Stored in UserDefaults; every setter persists immediately.
final class Prefs {
    static let shared = Prefs()
    private let ud = UserDefaults.standard
    private init() {}

    private func int(_ key: String, _ def: Int) -> Int {
        ud.object(forKey: key) == nil ? def : ud.integer(forKey: key)
    }
    private func bool(_ key: String, _ def: Bool) -> Bool {
        ud.object(forKey: key) == nil ? def : ud.bool(forKey: key)
    }

    /// Render resolution multiplier (emu_set_scale). Core default is 2, which is
    /// what milestone 2 ran with, so keep 2 until the user changes it.
    var scale: Int { get { min(4, max(1, int("scale", 2))) } set { ud.set(newValue, forKey: "scale") } }
    /// 0 keep aspect, 1 integer multiple, 2 stretch to fill.
    var aspect: Int { get { int("aspect", 0) } set { ud.set(newValue, forKey: "aspect") } }
    /// 0 nearest, 1 linear.
    var filter: Int { get { int("filter", 1) } set { ud.set(newValue, forKey: "filter") } }
    var minimap: Bool { get { bool("minimap", true) } set { ud.set(newValue, forKey: "minimap") } }
    /// 0 north up, 1 turns with the camera.
    var minimapRotate: Int { get { int("minimapRotate", 1) } set { ud.set(newValue, forKey: "minimapRotate") } }
    /// NPC talking reach: 0 as made, 1 wide, 2 very wide.
    var talkRange: Int { get { int("talkRange", 1) } set { ud.set(newValue, forKey: "talkRange") } }
    /// Pointer speed for stick mouse: 0 slow, 1 normal, 2 fast.
    var cursorSpeed: Int { get { int("cursorSpeed", 1) } set { ud.set(newValue, forKey: "cursorSpeed") } }
    var bgmVol: Int { get { min(10, max(0, int("bgmVol", 10))) } set { ud.set(newValue, forKey: "bgmVol") } }
    var seVol: Int { get { min(10, max(0, int("seVol", 10))) } set { ud.set(newValue, forKey: "seVol") } }
    /// Fast-forward multiplier.
    var ffSpeed: Int { get { int("ffSpeed", 3) } set { ud.set(newValue, forKey: "ffSpeed") } }
    var padVisible: Bool { get { bool("padVisible", true) } set { ud.set(newValue, forKey: "padVisible") } }
    /// 0 small, 1 normal, 2 large.
    var padSize: Int { get { int("padSize", 1) } set { ud.set(newValue, forKey: "padSize") } }
    /// Percent, 20...100.
    var padOpacity: Int { get { min(100, max(20, int("padOpacity", 100))) } set { ud.set(newValue, forKey: "padOpacity") } }
    /// Left control: false = d-pad cross, true = analog stick.
    var leftStick: Bool { get { bool("leftStick", false) } set { ud.set(newValue, forKey: "leftStick") } }
    /// Save state automatically when backgrounded, resume from it on start.
    var autoResume: Bool { get { bool("autoResume", true) } set { ud.set(newValue, forKey: "autoResume") } }
    /// The sticks move the mouse pointer everywhere (emu_mouse_enable).
    var mouseMode: Bool { get { bool("mouseMode", false) } set { ud.set(newValue, forKey: "mouseMode") } }
    /// Current quick save/load slot, 1...10.
    var slot: Int { get { min(10, max(1, int("slot", 1))) } set { ud.set(newValue, forKey: "slot") } }

    /// Screen orientation: 0 auto, 1 landscape, 2 portrait (Android orient).
    var orientation: Int {
        get { let v = int("orientation", 0); return v < 0 || v > 2 ? 0 : v }
        set { ud.set(newValue, forKey: "orientation") }
    }
    /// File name of the user-imported font in Documents/Fonts, if any.
    var userFontFile: String? {
        get { ud.string(forKey: "userFontFile") }
        set { ud.set(newValue, forKey: "userFontFile") }
    }
    /// Physical button id -> PadAction. Defaults to the Android mapping.
    var gamepadMap: [String: Int] {
        get {
            guard ud.object(forKey: "gamepadMap") != nil,
                  let d = ud.dictionary(forKey: "gamepadMap") as? [String: Int]
            else { return GamepadManager.defaultMap }
            return d
        }
        set { ud.set(newValue, forKey: "gamepadMap") }
    }

    /// Moved/scaled/hidden virtual-pad controls, one layout per orientation,
    /// like the Android VPad editor. Entry: dx, dy (fractions of the screen),
    /// scale, hidden (0/1). Only controls the user changed are stored.
    func padLayout(portrait: Bool) -> [String: [String: Double]] {
        let key = portrait ? "padLayoutPortrait" : "padLayoutLandscape"
        guard let data = ud.data(forKey: key),
              let obj = try? JSONSerialization.jsonObject(with: data),
              let dict = obj as? [String: [String: Double]]
        else { return [:] }
        return dict
    }
    func setPadLayout(portrait: Bool, _ layout: [String: [String: Double]]) {
        let key = portrait ? "padLayoutPortrait" : "padLayoutLandscape"
        if layout.isEmpty {
            ud.removeObject(forKey: key)
        } else if let data = try? JSONSerialization.data(withJSONObject: layout) {
            ud.set(data, forKey: key)
        }
    }

    /// The game's own screen mode, read once at emu_init: changing it needs a restart.
    static let gameResolutions: [(Int, Int)] = [(640, 480), (800, 600), (1024, 768), (1280, 720), (1280, 960)]
    static let gameResolutionNames = ["640x480 (원본)", "800x600", "1024x768", "1280x720 (HD)", "1280x960"]
    var gameRes: Int {
        get { let v = int("gameRes", 0); return v < 0 || v >= Prefs.gameResolutions.count ? 0 : v }
        set { ud.set(newValue, forKey: "gameRes") }
    }
}

/// Text coming out of the core (minimap marks, MessageBox) is CP949.
enum CoreText {
    static func decodeCP949(_ bytes: [UInt8]) -> String {
        // kCFStringEncodingDOSKorean = 0x0422
        let enc = String.Encoding(rawValue: CFStringConvertEncodingToNSStringEncoding(0x0422))
        return String(data: Data(bytes), encoding: enc) ?? String(decoding: bytes, as: UTF8.self)
    }
}
