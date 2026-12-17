import UIKit
import CoreText

/// Fonts for the app's own text (minimap names), ported from the Android Font:
/// the game's 18x18 glyphs are read out of the user's game archive through
/// emu_asset once the core is initialised and cached in Documents; they are
/// never part of the app. A font file the user imports takes precedence, and
/// the bundled NeoDunggeunmo is the fallback until the glyphs are imported.
/// The core's font_dir argument is stored but unused by the core, so there is
/// nothing to hand back to it.
final class GameFont {
    static let shared = GameFont()
    private init() {}

    private static let hanSize = 2350 * 324
    private static let ascSize = 0x8700 + 0x200
    private static let jamoSize = 30132

    private var han: Data?
    private var asc: Data?
    private var imageCache: [String: UIImage] = [:]

    /// PostScript name of the user-imported font, if one is registered.
    private(set) var userFontName: String?
    /// PostScript name of the bundled NeoDunggeunmo, once registered.
    private(set) var bundledFontName: String?

    private var documents: URL {
        FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
    }
    private var cacheURL: URL { documents.appendingPathComponent("gamefont.bin") }

    var hasGameGlyphs: Bool { han != nil && asc != nil }

    // MARK: - Game glyphs

    func loadCached() {
        guard han == nil,
              let data = try? Data(contentsOf: cacheURL),
              data.count == GameFont.hanSize + GameFont.ascSize + GameFont.jamoSize
        else { return }
        han = data.subdata(in: 0..<GameFont.hanSize)
        asc = data.subdata(in: GameFont.hanSize..<(GameFont.hanSize + GameFont.ascSize))
        imageCache.removeAll()
    }

    /// Takes the glyphs out of the game archive (the core must be initialised).
    /// Runs on a background queue; calls completion on the main queue.
    func importFromGame(completion: @escaping () -> Void) {
        loadCached()
        if hasGameGlyphs { completion(); return }
        DispatchQueue.global(qos: .utility).async { [weak self] in
            guard let self else { return }
            let h = GameFont.asset("data/font/arcfont1.dat")
            let a = GameFont.asset("data/arcfonte.dat")
            let j = GameFont.asset("data/font/jamo.fnt")
            if let h, let a, let j,
               h.count == GameFont.hanSize, a.count == GameFont.ascSize, j.count == GameFont.jamoSize {
                var all = Data()
                all.append(h); all.append(a); all.append(j)
                try? all.write(to: self.cacheURL, options: .atomic)
            }
            DispatchQueue.main.async {
                self.loadCached()
                completion()
            }
        }
    }

    private static func asset(_ name: String) -> Data? {
        var ptr: UnsafeMutablePointer<UInt8>?
        let n = emu_asset(name, &ptr)
        guard n > 0, let ptr else { return nil }
        let data = Data(bytes: ptr, count: Int(n))
        free(ptr)
        return data
    }

    /// One glyph: alpha bytes, offset into them, column-major storage, width
    /// in pixels and advance. Mirrors the Android Font.glyph lookup.
    private func glyph(_ c: Character) -> (data: Data, offset: Int, cols: Bool, gw: Int, adv: Int)? {
        guard let asc, let han else { return nil }
        if let v = c.asciiValue, v >= 0x20, v < 0x7f {
            let p = 0x8700 + 4 * Int(v)
            let adv = Int(asc[p])
            if c == " " { return nil }
            return (asc, 270 * Int(v), true, min(15, adv), adv)
        }
        let enc = String.Encoding(rawValue: CFStringConvertEncodingToNSStringEncoding(0x0422))
        guard let bytes = String(c).data(using: enc), bytes.count == 2 else { return nil }
        let hi = Int(bytes[0]) - 0xb0
        let lo = Int(bytes[1]) - 0xa1
        guard hi >= 0, hi < 25, lo >= 0, lo < 94 else { return nil }
        return (han, (hi * 94 + lo) * 324, true, 18, 17)
    }

    private func advance(_ c: Character) -> Int {
        if c == " " {
            guard let asc else { return 8 }
            return Int(asc[0x8700 + 4 * 0x20])
        }
        return glyph(c)?.adv ?? 17
    }

    /// The text rendered in the game's lettering at the given height, tinted.
    /// Nil when the glyphs are not imported yet or a user font is in use.
    func nameImage(_ text: String, height: CGFloat, color: UIColor) -> UIImage? {
        guard hasGameGlyphs, userFontName == nil else { return nil }
        let key = "\(text)|\(Int(height * 10))|\(color.hashValue)"
        if let cached = imageCache[key] { return cached }
        let scale = height / 18
        let widthPx = text.reduce(0) { $0 + advance($1) }
        guard widthPx > 0 else { return nil }
        let size = CGSize(width: CGFloat(widthPx) * scale, height: height)
        let renderer = UIGraphicsImageRenderer(size: size)
        let image = renderer.image { rendererContext in
            let ctx = rendererContext.cgContext
            var x = 0
            for c in text {
                defer { x += advance(c) }
                guard let g = glyph(c) else { continue }
                for yy in 0..<18 {
                    for xx in 0..<g.gw {
                        let a = g.data[g.offset + (g.cols ? xx * 18 + yy : yy * 18 + xx)]
                        if a == 0 { continue }
                        ctx.setFillColor(color.withAlphaComponent(CGFloat(a) / 255).cgColor)
                        ctx.fill(CGRect(x: CGFloat(x + xx) * scale, y: CGFloat(yy) * scale,
                                        width: scale, height: scale))
                    }
                }
            }
        }
        if imageCache.count > 200 { imageCache.removeAll() }
        imageCache[key] = image
        return image
    }

    /// Width of text rendered at the given height, matching nameImage when
    /// the game glyphs are in use and uiFont otherwise (Android Font.width).
    func textWidth(_ text: String, height: CGFloat) -> CGFloat {
        if hasGameGlyphs, userFontName == nil {
            return CGFloat(text.reduce(0) { $0 + advance($1) }) * height / 18
        }
        return (text as NSString).size(withAttributes: [.font: uiFont(size: height)]).width
    }

    // MARK: - TrueType fonts (user import / bundled fallback)

    /// Registers a font file with the process and returns its PostScript name.
    @discardableResult
    func registerFont(at url: URL) -> String? {
        var error: Unmanaged<CFError>?
        if !CTFontManagerRegisterFontsForURL(url as CFURL, .process, &error) {
            NSLog("GameFont: register failed for %@ (%@)", url.lastPathComponent,
                  String(describing: error?.takeRetainedValue()))
        }
        guard let provider = CGDataProvider(url: url as CFURL),
              let font = CGFont(provider),
              let name = font.postScriptName as String?
        else { return nil }
        return name
    }

    func registerBundled() {
        guard bundledFontName == nil else { return }
        guard let url = Bundle.main.url(forResource: "neodgm", withExtension: "ttf") else {
            NSLog("GameFont: bundled neodgm.ttf not in the app bundle")
            return
        }
        bundledFontName = registerFont(at: url)
    }

    /// Re-registers the user font named in Prefs (after import or at launch).
    func refreshUserFont() {
        userFontName = nil
        guard let file = Prefs.shared.userFontFile, !file.isEmpty else { return }
        let url = documents.appendingPathComponent("Fonts").appendingPathComponent(file)
        guard FileManager.default.fileExists(atPath: url.path) else { return }
        userFontName = registerFont(at: url)
        imageCache.removeAll()
    }

    /// Font for minimap names when glyph rendering is not in use: the user's
    /// font first, then the bundled NeoDunggeunmo, then the system font.
    func uiFont(size: CGFloat) -> UIFont {
        if let name = userFontName, let f = UIFont(name: name, size: size) { return f }
        if let name = bundledFontName, let f = UIFont(name: name, size: size) { return f }
        return UIFont.boldSystemFont(ofSize: size)
    }
}
