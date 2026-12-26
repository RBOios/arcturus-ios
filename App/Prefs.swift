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

    /// Render resolution multiplier (emu_set_scale). Android default is 1;
    /// 2x quadruples the fragment work for little gain at 640x480, and the
    /// interpreter needs the GPU time back. A stored choice is respected.
    var scale: Int { get { min(4, max(1, int("scale", 1))) } set { ud.set(newValue, forKey: "scale") } }
    /// 0 keep aspect, 1 integer multiple, 2 stretch to fill.
    var aspect: Int { get { int("aspect", 0) } set { ud.set(newValue, forKey: "aspect") } }
    /// 0 nearest, 1 linear.
    var filter: Int { get { int("filter", 1) } set { ud.set(newValue, forKey: "filter") } }
    var minimap: Bool { get { bool("minimap", true) } set { ud.set(newValue, forKey: "minimap") } }
    /// 0 north up, 1 turns with the camera.
    var minimapRotate: Int { get { int("minimapRotate", 1) } set { ud.set(newValue, forKey: "minimapRotate") } }
    /// Minimap reach: 0 near, 1 normal, 2 far (Android minimapZoom).
    var minimapZoom: Int {
        get { min(2, max(0, int("minimapZoom", 1))) }
        set { ud.set(newValue, forKey: "minimapZoom") }
    }
    /// Where the picture goes on a wide screen: 0 the middle, 1 the top
    /// (Android place; its 2, the folding-phone pad-around-picture mode,
    /// has no iOS counterpart and reads as 1).
    var place: Int {
        get { min(1, max(0, int("place", 0))) }
        set { ud.set(newValue, forKey: "place") }
    }
    /// NPC talking reach: 0 as made, 1 wide, 2 very wide.
    var talkRange: Int { get { int("talkRange", 1) } set { ud.set(newValue, forKey: "talkRange") } }
    /// Pointer speed for stick mouse: 0 slow, 1 normal, 2 fast.
    var cursorSpeed: Int { get { int("cursorSpeed", 1) } set { ud.set(newValue, forKey: "cursorSpeed") } }
    var bgmVol: Int { get { min(10, max(0, int("bgmVol", 10))) } set { ud.set(newValue, forKey: "bgmVol") } }
    var seVol: Int { get { min(10, max(0, int("seVol", 10))) } set { ud.set(newValue, forKey: "seVol") } }
    /// Fast-forward multiplier.
    var ffSpeed: Int { get { int("ffSpeed", 3) } set { ud.set(newValue, forKey: "ffSpeed") } }
    /// Virtual pad: 0 auto (shown when no gamepad is connected), 1 on, 2 off
    /// (Android vpad). Migrates the old on/off switch: off stays off, on
    /// becomes auto, which is the Android default.
    var padMode: Int {
        get {
            if ud.object(forKey: "padMode") == nil {
                let mode = bool("padVisible", true) ? 0 : 2
                ud.set(mode, forKey: "padMode")
                return mode
            }
            let v = ud.integer(forKey: "padMode")
            return v < 0 || v > 2 ? 0 : v
        }
        set { ud.set(newValue, forKey: "padMode") }
    }
    /// Fast forward: 0 hold, 1 toggle (Android ffMode).
    var ffMode: Int { get { int("ffMode", 0) } set { ud.set(newValue, forKey: "ffMode") } }
    /// 0 small, 1 normal, 2 large.
    var padSize: Int { get { int("padSize", 1) } set { ud.set(newValue, forKey: "padSize") } }
    /// Percent, 20...100.
    var padOpacity: Int { get { min(100, max(20, int("padOpacity", 100))) } set { ud.set(newValue, forKey: "padOpacity") } }
    /// Left control: false = d-pad cross, true = analog stick.
    var leftStick: Bool { get { bool("leftStick", false) } set { ud.set(newValue, forKey: "leftStick") } }
    /// Save state automatically when backgrounded, resume from it on start.
    var autoResume: Bool { get { bool("autoResume", true) } set { ud.set(newValue, forKey: "autoResume") } }
    /// Dialogue / menu text size (Android 1.3.14 textSize): an index into
    /// TEXT_PERCENT under the Android keys. Out-of-range reads as 100%.
    static let textPercent = [100, 115, 130, 150]
    func textIndex(speech: Bool) -> Int {
        let i = int(speech ? "speechSize" : "menuSize", 0)
        return i >= 0 && i < Prefs.textPercent.count ? i : 0
    }
    func textSize(speech: Bool) -> Int { Prefs.textPercent[textIndex(speech: speech)] }
    func setTextIndex(speech: Bool, _ i: Int) {
        ud.set(i, forKey: speech ? "speechSize" : "menuSize")
    }
    /// 1.3.28 dialogue box at 100%: false = the game's original box,
    /// true = redraw it avoiding the pad buttons (Android speechAvoid,
    /// default original). Only offered at 100%; above that the enlarged
    /// dialogue always avoids the buttons.
    var speechAvoid: Bool {
        get { bool("speechAvoid", false) }
        set { ud.set(newValue, forKey: "speechAvoid") }
    }
    /// 1.3.28 cheats (Android Prefs cheats/cheatReward): a toggle mask
    /// (1 god, 2 magic/CP, 4 one-hit, 8 calm) and an index into
    /// cheatRewards. Everything defaults off / 1x and persists.
    static let cheatRewards = [1, 2, 5, 10]
    var cheats: Int {
        get { int("cheats", 0) & 15 }
        set { ud.set(newValue & 15, forKey: "cheats") }
    }
    var cheatReward: Int {
        get {
            let v = int("cheatReward", 0)
            return v >= 0 && v < Prefs.cheatRewards.count ? v : 0
        }
        set { ud.set(newValue, forKey: "cheatReward") }
    }
    var cheatsOn: Bool { cheats != 0 || cheatReward != 0 }
    /// Send the stored cheats to the core (Android applyCheats): once
    /// before emu_init at start, and after every cheat-page change.
    func applyCheats() {
        emu_set_cheats(Int32(cheats), Int32(Prefs.cheatRewards[cheatReward]))
    }
    /// One launch only (Android 1.3.14 skipNextResume): set from the error
    /// screen so the next launch starts at the title instead of resuming
    /// into the state that just failed. A manual state selection (the
    /// restart-with-save path) still takes precedence. Both sides flush
    /// synchronously (Android commit()): the app exits right after setting
    /// it, and the flag must not survive being taken.
    func skipNextResume() -> Bool {
        ud.set(true, forKey: "skipNextResume")
        return ud.synchronize()
    }
    func takeSkipResume() -> Bool {
        guard ud.bool(forKey: "skipNextResume") else { return false }
        ud.removeObject(forKey: "skipNextResume")
        ud.synchronize()
        return true
    }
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
                  var d = ud.dictionary(forKey: "gamepadMap") as? [String: Int]
            else { return GamepadManager.defaultMap }
            // SELECT, START and the spare buttons joined the map with the
            // Android virtual pad; give maps saved before that their
            // defaults once. (They have no physical button to clear them
            // with, so filling only missing ones cannot resurrect a
            // cleared assignment. START was missing from the defaults
            // until build #28, which left the virtual START dead and the
            // app menu unreachable, so this also repairs those maps.)
            for id in ["select", "start", "s1", "s2", "s3", "s4", "enter", "keypadEnter"] where d[id] == nil {
                d[id] = GamepadManager.defaultMap[id]
            }
            return d
        }
        set { ud.set(newValue, forKey: "gamepadMap") }
    }

    /// Moved/resized/hidden virtual-pad controls, one layout per orientation,
    /// in the Android VPad storage format ("i,ox,oy,s,h;...") under the
    /// Android keys. The pre-VPad iOS layout (padLayoutPortrait/Landscape)
    /// described different controls, so it is not migrated; it is left in
    /// UserDefaults untouched and simply no longer read.
    func vpadLayout(upright: Bool) -> String? {
        ud.string(forKey: upright ? "vpadLayoutV" : "vpadLayoutH")
    }
    func setVpadLayout(upright: Bool, _ v: String?) {
        let key = upright ? "vpadLayoutV" : "vpadLayoutH"
        if let v { ud.set(v, forKey: key) } else { ud.removeObject(forKey: key) }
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
