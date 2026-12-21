import UIKit

/// Minimap overlay, ported from the Android MiniMap (v1.3.0): the walkable
/// part of the field map the party is on, shrunk, with enterable places
/// (gold), doors (cyan), the quest marks (red; orange for a side event),
/// stairs, save points, inns, storage and shut chests as small signs, and
/// the party (green arrow). Floors have colours of their own in the core
/// image (low blue to high red); it is drawn as it comes. North up, or
/// turning with the camera. The full map is the same view over the whole
/// picture, north up, with a legend. Shows only while the party walks a
/// field map; never takes touches (the view controller closes the full
/// map on a screen tap). Names use the game's glyphs or the user's
/// imported font (GameFont). The view's frame is the map box itself
/// (square for the minimap, the picture inset for the full map), set by
/// the view controller.
final class MiniMapView: UIView {
    var rotate = true { didSet { setNeedsDisplay() } }
    /// Minimap reach in world units: 0 near, 1 normal, 2 far (Android
    /// REACH 250/400/700, the 미니맵 배율 setting).
    var zoom = 1 { didSet { setNeedsDisplay() } }
    private static let reach: [Float] = [250, 400, 700]
    /// The whole map over the picture, north up (Android setFull).
    private(set) var full = false
    func setFull(_ f: Bool) {
        full = f
        if f { poll() }
        setNeedsDisplay()
    }
    /// Whether the party is on a field map right now (for opening the
    /// full map / cycling the map button, Android minimapState() != null, now
    /// emu_view_minimap: the field of the frame on screen, so a field
    /// transition never leaves the previous map up (Android 1.3.14)).
    func onField() -> Bool {
        guard coreRunning else { return false }
        var s: [Float] = [0, 0, 0, 0]
        return emu_view_minimap(&s) != 0
    }
    /// Set once the core is running; polling before emu_init would read
    /// guest memory that does not exist yet.
    var coreRunning = false

    private struct Mark { var kind: Int; var x: Float; var z: Float; var name: String }
    private var mapImage: CGImage?
    private var mw = 0, mh = 0
    private var lastSerial: Float = -1
    private var marks: [Mark] = []
    private var px: Float = 0, pz: Float = 0, yaw: Float = 0, heading: Float = 0
    private var on = false
    private var bx0: Float = 0, bx1: Float = 0, bz0: Float = 0, bz1: Float = 0
    private var timer: Timer?

    override init(frame: CGRect) {
        super.init(frame: frame)
        backgroundColor = .clear
        isUserInteractionEnabled = false
        isOpaque = false
    }
    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }

    override func didMoveToWindow() {
        super.didMoveToWindow()
        timer?.invalidate()
        timer = nil
        if window != nil {
            timer = Timer.scheduledTimer(withTimeInterval: 0.1, repeats: true) { [weak self] _ in self?.poll() }
        }
    }

    private func poll() {
        guard coreRunning, !isHidden else { return }
        var s: [Float] = [0, 0, 0, 0]
        let ok = emu_view_minimap(&s) != 0
        let was = on
        on = ok
        if on {
            if s[0] != lastSerial { lastSerial = s[0]; reload() }
            // The arrow follows the way the party walks.
            let dx = s[1] - px, dz = s[2] - pz
            let d2 = dx * dx + dz * dz
            if d2 > 1.5 && d2 < 400 { heading = atan2(dx, dz) * 180 / .pi }
            px = s[1]; pz = s[2]; yaw = s[3]
            setNeedsDisplay()
        } else if was {
            setNeedsDisplay()
        }
    }

    private func reload() {
        let packed = emu_minimap_image(nil, 0)
        if packed == 0 { mapImage = nil; return }
        mw = Int(packed & 0xffff); mh = Int(packed >> 16)
        var pix = [UInt32](repeating: 0, count: mw * mh)
        _ = emu_minimap_image(&pix, Int32(pix.count))
        mapImage = MiniMapView.makeImage(argb: pix, w: mw, h: mh)
        // The walkable part's bounds, in world units.
        var x0 = mw, y0 = mh, x1 = -1, y1 = -1
        for y in 0..<mh { for x in 0..<mw where pix[y * mw + x] != 0 {
            if x < x0 { x0 = x }; if x > x1 { x1 = x }
            if y < y0 { y0 = y }; if y > y1 { y1 = y }
        } }
        if x1 < 0 {
            bx0 = -Float(mw) * 2.5; bx1 = Float(mw) * 2.5
            bz0 = -Float(mh) * 2.5; bz1 = Float(mh) * 2.5
        } else {
            bx0 = Float(x0) * 5 - Float(mw) * 2.5; bx1 = Float(x1 + 1) * 5 - Float(mw) * 2.5
            bz1 = Float(mh) * 2.5 - Float(y0) * 5; bz0 = Float(mh) * 2.5 - Float(y1 + 1) * 5
        }
        marks.removeAll()
        // 256 marks in the core, quest marks last: 16K like Android's
        // JNI buffer, so a busy map cannot truncate them away.
        var buf = [CChar](repeating: 0, count: 16384)
        let n = Int(emu_minimap_marks(&buf, Int32(buf.count)))
        if n > 0 {
            let bytes = buf[0..<min(n, buf.count)].map { UInt8(bitPattern: $0) }
            for line in CoreText.decodeCP949(bytes).split(separator: "\n") {
                // kind 1 place, 2 quest (name M/T/S), 3 door, 4 stairs,
                // 5 save point, 6 inn, 7 storage, 8 shut chest; kinds
                // 4-8 carry no name, so their lines have only 3 fields.
                let f = line.split(separator: " ", maxSplits: 3)
                guard f.count >= 3, let kind = Int(f[0]), let x = Float(f[1]), let z = Float(f[2]) else { continue }
                marks.append(Mark(kind: kind, x: x, z: z, name: f.count > 3 ? String(f[3]) : ""))
            }
            // What matters most is drawn last, over the rest (Android rank).
            marks.sort { MiniMapView.rank($0.kind) < MiniMapView.rank($1.kind) }
        }
    }

    private static func rank(_ kind: Int) -> Int {
        switch kind {
        case 4: return 0
        case 3: return 1
        case 8: return 2
        case 7: return 3
        case 5: return 4
        case 6: return 5
        case 1: return 6
        default: return 7
        }
    }
    /// The small signs: 4 stairs, 5 save point, 6 inn, 7 storage, 8 chest.
    private static func signLetter(_ kind: Int) -> String {
        kind == 5 ? "저" : kind == 6 ? "숙" : kind == 7 ? "함" : "상"
    }
    private static func signColour(_ kind: Int) -> UIColor {
        switch kind {
        case 5: return UIColor(red: 0x3C / 255, green: 0x6C / 255, blue: 0xE8 / 255, alpha: 1)
        case 6: return UIColor(red: 0xB0 / 255, green: 0x4C / 255, blue: 0xC8 / 255, alpha: 1)
        case 7: return UIColor(red: 0x2E / 255, green: 0x8A / 255, blue: 0x5A / 255, alpha: 1)
        default: return UIColor(red: 0x9A / 255, green: 0x5A / 255, blue: 0x20 / 255, alpha: 1)
        }
    }
    private func drawSign(kind: Int, x: CGFloat, y: CGFloat, r: CGFloat, unit: CGFloat) {
        if kind == 4 {
            let t = UIBezierPath()
            t.move(to: CGPoint(x: x, y: y - r))
            t.addLine(to: CGPoint(x: x + r, y: y + r * 0.8))
            t.addLine(to: CGPoint(x: x - r, y: y + r * 0.8))
            t.close()
            UIColor(red: 1, green: 0xE6 / 255, blue: 0x3B / 255, alpha: 1).setFill()
            t.fill()
            UIColor(red: 0x14 / 255, green: 0x1B / 255, blue: 0x24 / 255, alpha: 1).setStroke()
            t.lineWidth = unit
            t.stroke()
            return
        }
        let q = CGRect(x: x - r, y: y - r, width: r * 2, height: r * 2)
        let box = UIBezierPath(roundedRect: q, cornerRadius: r * 0.35)
        MiniMapView.signColour(kind).setFill()
        box.fill()
        UIColor(red: 1, green: 0xF4 / 255, blue: 0xD0 / 255, alpha: 1).setStroke()
        box.lineWidth = unit
        box.stroke()
        let attrs: [NSAttributedString.Key: Any] = [
            .font: UIFont.boldSystemFont(ofSize: r * 1.5),
            .foregroundColor: UIColor.white,
        ]
        let letter = MiniMapView.signLetter(kind) as NSString
        let size = letter.size(withAttributes: attrs)
        letter.draw(at: CGPoint(x: x - size.width / 2, y: y - size.height / 2),
                    withAttributes: attrs)
    }

    /// Core pixels are ARGB; build a premultiplied RGBA CGImage.
    private static func makeImage(argb: [UInt32], w: Int, h: Int) -> CGImage? {
        var bytes = [UInt8](repeating: 0, count: w * h * 4)
        for i in 0..<(w * h) {
            let c = argb[i]
            let a = UInt32((c >> 24) & 0xff)
            bytes[i * 4 + 0] = UInt8(((c >> 16) & 0xff) * a / 255)
            bytes[i * 4 + 1] = UInt8(((c >> 8) & 0xff) * a / 255)
            bytes[i * 4 + 2] = UInt8((c & 0xff) * a / 255)
            bytes[i * 4 + 3] = UInt8(a)
        }
        guard let provider = CGDataProvider(data: Data(bytes) as CFData) else { return nil }
        return CGImage(width: w, height: h, bitsPerComponent: 8, bitsPerPixel: 32,
                       bytesPerRow: w * 4, space: CGColorSpaceCreateDeviceRGB(),
                       bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.premultipliedLast.rawValue),
                       provider: provider, decode: nil, shouldInterpolate: true, intent: .defaultIntent)
    }

    private func clampF(_ v: Float, _ lo: Float, _ hi: Float) -> Float {
        lo > hi ? (lo + hi) / 2 : min(hi, max(lo, v))
    }

    override func draw(_ rect: CGRect) {
        guard on, let img = mapImage, mw > 0, mh > 0, let ctx = UIGraphicsGetCurrentContext() else { return }
        let box = bounds
        let size = Float(min(box.width, box.height))
        // Android dp, in points: the full map scales its signs and text
        // down on a small picture so the legend still fits.
        let unit: CGFloat = full
            ? min(1, max(0.6, min(box.width / 460, box.height / 240)))
            : 1
        let worldW = Float(mw) * 5, worldH = Float(mh) * 5
        let legendSpace: CGFloat = full ? 28 * unit : 0
        let rotate = self.rotate && !full
        // Show the part around the party: a window of the map, not the
        // whole of a large one. The full map fits the walkable part.
        let cx: Float, cz: Float, sc: Float
        if full {
            cx = (bx0 + bx1) / 2
            cz = (bz0 + bz1) / 2
            sc = min(Float(box.width) / ((bx1 - bx0) * 1.06 + 20),
                     Float(box.height - legendSpace) / ((bz1 - bz0) * 1.06 + 20))
        } else {
            let reach = MiniMapView.reach[min(2, max(0, zoom))]
            let view = max(140, min(max(bx1 - bx0, bz1 - bz0) * 1.15, reach))
            if rotate { cx = px; cz = pz }   // turning: the party stays in the middle
            else {
                cx = clampF(px, bx0 - 20 + view / 2, bx1 + 20 - view / 2)
                cz = clampF(pz, bz0 - 20 + view / 2, bz1 + 20 - view / 2)
            }
            sc = size / view                 // points per world unit
        }
        // Camera facing as a map heading, degrees clockwise from north (Android: YAW_SIGN -1).
        let turn: Float = rotate ? yaw : 0   // rotate by -heading where heading = -yaw
        let rad = CGFloat(turn) * .pi / 180
        let cs = Float(cos(rad)), sn = Float(sin(rad))
        let center = CGPoint(x: box.midX, y: box.midY - legendSpace / 2)

        let frame = UIBezierPath(roundedRect: box, cornerRadius: 6 * unit)
        ctx.setFillColor(UIColor(red: 0x10 / 255, green: 0x08 / 255, blue: 0x06 / 255,
                                 alpha: full ? 0xF0 / 255 : 0xB0 / 255).cgColor)
        ctx.addPath(frame.cgPath)
        ctx.fillPath()
        ctx.saveGState()
        ctx.addPath(frame.cgPath)
        ctx.clip()
        // Map pixel (col, row) covers world x = col*5 - worldW/2 ..., row 0 = north.
        let left = Float(center.x) - (cx + worldW / 2) * sc
        let topY = Float(center.y) - (worldH / 2 - cz) * sc
        ctx.translateBy(x: center.x, y: center.y)
        ctx.rotate(by: rad)
        ctx.translateBy(x: -center.x, y: -center.y)
        // CGImage draws bottom-up in a flipped UIKit context; flip within the dest rect.
        let dest = CGRect(x: CGFloat(left), y: CGFloat(topY),
                          width: CGFloat(worldW * sc), height: CGFloat(worldH * sc))
        ctx.saveGState()
        ctx.translateBy(x: 0, y: dest.minY + dest.maxY)
        ctx.scaleBy(x: 1, y: -1)
        ctx.interpolationQuality = .low
        ctx.draw(img, in: dest)
        ctx.restoreGState()
        ctx.restoreGState()

        ctx.saveGState()
        ctx.clip(to: box)
        // Marks first, then the names over them: the quest marks' names,
        // then the nearest places' (Android onDraw).
        var placed: [CGRect] = []
        if full {
            placed.append(CGRect(x: box.minX, y: box.maxY - legendSpace,
                                 width: box.width, height: legendSpace))
        }
        var named: [(mark: Mark, x: CGFloat, y: CGFloat, r: CGFloat, d2: CGFloat)] = []
        for k in marks {
            let ex = (k.x - cx) * sc, ey = -(k.z - cz) * sc
            var x = Float(center.x) + ex * cs - ey * sn
            var y = Float(center.y) + ex * sn + ey * cs
            let out = !box.contains(CGPoint(x: CGFloat(x), y: CGFloat(y)))
            if full && !out && (k.kind >= 4 || k.kind == 2) {
                let gap = 8 * unit
                placed.append(CGRect(x: CGFloat(x) - gap, y: CGFloat(y) - gap,
                                     width: gap * 2, height: gap * 2))
            }
            if k.kind >= 4 {
                if !out {
                    drawSign(kind: k.kind, x: CGFloat(x), y: CGFloat(y),
                             r: (k.kind == 4 ? 4 : full ? 7 : 5.5) * unit, unit: unit)
                }
                continue
            }
            if out {   // beyond the window: a mark on the rim, no name (quest marks keep theirs)
                x = clampF(x, Float(box.minX) + 5 * Float(unit), Float(box.maxX) - 5 * Float(unit))
                y = clampF(y, Float(box.minY) + 5 * Float(unit), Float(box.maxY) - 5 * Float(unit))
            }
            let r: CGFloat = (k.kind == 3 ? 3.2 : k.kind == 2 ? 6.5 : 4.5) * unit
            // Quest marks: S (a side event) orange, M/T red.
            let fill: UIColor = k.kind == 2
                ? (k.name == "S"
                    ? UIColor(red: 1, green: 0x9A / 255, blue: 0x30 / 255, alpha: 1)
                    : UIColor(red: 1, green: 0x50 / 255, blue: 0x40 / 255, alpha: 1))
                : k.kind == 3 ? UIColor(red: 0x48 / 255, green: 0xD8 / 255, blue: 0xF0 / 255, alpha: 1)
                : UIColor(red: 0xF4 / 255, green: 0xCA / 255, blue: 0x60 / 255, alpha: 1)
            let diamond = UIBezierPath()
            diamond.move(to: CGPoint(x: CGFloat(x), y: CGFloat(y) - r))
            diamond.addLine(to: CGPoint(x: CGFloat(x) + r, y: CGFloat(y)))
            diamond.addLine(to: CGPoint(x: CGFloat(x), y: CGFloat(y) + r))
            diamond.addLine(to: CGPoint(x: CGFloat(x) - r, y: CGFloat(y)))
            diamond.close()
            fill.setFill(); diamond.fill()
            UIColor(red: 0x20 / 255, green: 0x10 / 255, blue: 0x08 / 255, alpha: 1).setStroke()
            diamond.lineWidth = 1.5 * unit; diamond.stroke()
            if (!out || k.kind == 2) && k.kind != 3 && !k.name.isEmpty {
                let dx = CGFloat(x) - center.x, dy = CGFloat(y) - center.y
                named.append((k, CGFloat(x), CGFloat(y), r, dx * dx + dy * dy))
            }
        }
        let order = named.indices.sorted { a, b in
            let ka = named[a].mark.kind == 2 ? 0 : 1
            let kb = named[b].mark.kind == 2 ? 0 : 1
            return ka != kb ? ka < kb : named[a].d2 < named[b].d2
        }
        var said = Set<String>()
        let nameFont = GameFont.shared.uiFont(
            size: full ? min(16 * unit, max(12 * unit, CGFloat(size) * 0.04))
                       : max(11, CGFloat(size) * 0.065))
        for i in order {
            let k = named[i].mark
            if k.kind != 2 && !said.insert(k.name).inserted { continue }  // two doors of one place: its name once
            // The quest goal is only called that: its script name says
            // nothing to a player. M main story, T to do first, S other.
            let name = k.kind == 2
                ? (k.name == "M" ? "메인 이벤트" : k.name == "T" ? "다음 할 일" : "이벤트")
                : k.name
            drawName(name, centerX: named[i].x, bottomY: named[i].y - named[i].r - unit,
                     font: nameFont, markR: named[i].r, must: k.kind == 2,
                     in: box, placed: &placed)
        }
        // The party: an arrow the way it walks.
        let ex = (px - cx) * sc, ey = -(pz - cz) * sc
        let ax = Float(center.x) + ex * cs - ey * sn
        let ay = Float(center.y) + ex * sn + ey * cs
        let r: CGFloat = 7 * unit
        ctx.translateBy(x: CGFloat(ax), y: CGFloat(ay))
        ctx.rotate(by: CGFloat(heading + turn) * .pi / 180)
        let arrow = UIBezierPath()
        arrow.move(to: CGPoint(x: 0, y: -r))
        arrow.addLine(to: CGPoint(x: r * 0.7, y: r * 0.7))
        arrow.addLine(to: CGPoint(x: 0, y: r * 0.3))
        arrow.addLine(to: CGPoint(x: -r * 0.7, y: r * 0.7))
        arrow.close()
        UIColor(red: 0x4C / 255, green: 1, blue: 0x7A / 255, alpha: 1).setFill(); arrow.fill()
        UIColor(red: 0x06 / 255, green: 0x20 / 255, blue: 0x0C / 255, alpha: 1).setStroke()
        arrow.lineWidth = 1.5 * unit; arrow.stroke()
        ctx.restoreGState()

        ctx.setStrokeColor(UIColor(red: 0xD3 / 255, green: 0xB6 / 255, blue: 0x46 / 255, alpha: 0xD0 / 255).cgColor)
        ctx.setLineWidth(2 * unit)
        ctx.addPath(frame.cgPath)
        ctx.strokePath()
        if full { drawLegend(unit: unit) }
        // Turning: a small N on the rim, the way north lies.
        if rotate {
            let rr = CGFloat(size) / 2 - 9
            let nx = center.x + rr * CGFloat(sn), ny = center.y - rr * CGFloat(cs)
            ctx.setFillColor(UIColor(red: 0x10 / 255, green: 0x08 / 255, blue: 0x06 / 255, alpha: 0.88).cgColor)
            ctx.fillEllipse(in: CGRect(x: nx - 7, y: ny - 7, width: 14, height: 14))
            let attrs: [NSAttributedString.Key: Any] = [
                .font: UIFont.boldSystemFont(ofSize: 10),
                .foregroundColor: UIColor(red: 1, green: 0x6A / 255, blue: 0x50 / 255, alpha: 1),
            ]
            let s = ("N" as NSString).size(withAttributes: attrs)
            ("N" as NSString).draw(at: CGPoint(x: nx - s.width / 2, y: ny - s.height / 2), withAttributes: attrs)
        }
    }

    /// Full-map legend (Android drawLegend): the signs, and the floor
    /// colours from low to high, matching the core image's palette.
    private func drawLegend(unit: CGFloat) {
        let box = bounds
        let kinds = [5, 6, 7, 8, 4]
        let names = ["저장", "여관", "보관함", "상자", "계단"]
        let font = UIFont.boldSystemFont(ofSize: 12 * unit)
        let attrs: [NSAttributedString.Key: Any] = [
            .font: font,
            .foregroundColor: UIColor(red: 1, green: 0xE9 / 255, blue: 0xA0 / 255, alpha: 1),
        ]
        func width(_ t: String) -> CGFloat { (t as NSString).size(withAttributes: attrs).width }
        var total: CGFloat = 0
        for n in names { total += 24 * unit + width(n) }
        let bar: CGFloat = 70 * unit
        total += width("낮음") + bar + width("높음") + 16 * unit
        var x = box.minX + 12 * unit
        let y = box.maxY - 14 * unit
        let bg = UIBezierPath(
            roundedRect: CGRect(x: box.minX + 4 * unit, y: y - 12 * unit,
                                width: min(box.maxX - 4 * unit, x + total + 4 * unit) - (box.minX + 4 * unit),
                                height: 24 * unit),
            cornerRadius: 4 * unit)
        UIColor(red: 0x10 / 255, green: 0x08 / 255, blue: 0x06 / 255, alpha: 0xD0 / 255).setFill()
        bg.fill()
        for (kind, name) in zip(kinds, names) {
            drawSign(kind: kind, x: x + 5 * unit, y: y, r: 5.5 * unit, unit: unit)
            let h = (name as NSString).size(withAttributes: attrs).height
            (name as NSString).draw(at: CGPoint(x: x + 14 * unit, y: y - h / 2), withAttributes: attrs)
            x += 24 * unit + width(name)
        }
        let palette: [(CGFloat, CGFloat, CGFloat)] = [
            (0x22, 0x5D, 0x8E), (0x6C, 0xD4, 0xF0), (0x62, 0xCE, 0x9E),
            (0xE2, 0xAE, 0x3C), (0xEE, 0x65, 0x43),
        ]
        let lh = ("낮음" as NSString).size(withAttributes: attrs).height
        ("낮음" as NSString).draw(at: CGPoint(x: x, y: y - lh / 2), withAttributes: attrs)
        x += width("낮음") + 4 * unit
        for (pr, pg, pb) in palette {
            UIColor(red: pr / 255, green: pg / 255, blue: pb / 255, alpha: 1).setFill()
            UIRectFill(CGRect(x: x, y: y - 5 * unit, width: bar / 5, height: 10 * unit))
            x += bar / 5
        }
        ("높음" as NSString).draw(at: CGPoint(x: x + 4 * unit, y: y - lh / 2), withAttributes: attrs)
    }

    /// A name over its mark, in the game's lettering when its glyphs are
    /// imported (and no user font overrides it), with a dark rim. Places
    /// close together would print their names on top of each other: a
    /// name that would cover one already written moves up or down a
    /// line, and is left out if there is no room (unless `must`).
    private func drawName(_ t: String, centerX: CGFloat, bottomY: CGFloat, font: UIFont,
                          markR: CGFloat, must: Bool, in box: CGRect,
                          placed: inout [CGRect]) {
        let nameColor = UIColor(red: 1, green: 0xE9 / 255, blue: 0xA0 / 255, alpha: 1)
        // A name wider than the frame shrinks to fit it instead of
        // spilling out (Android 1.3.3 map-data error handling).
        var height = font.pointSize * 1.15
        let room = max(1, box.width - 6)
        let natural = max(GameFont.shared.textWidth(t, height: height),
                          (t as NSString).size(withAttributes: [.font: font]).width)
        if natural > room { height *= room / natural }
        let img = GameFont.shared.nameImage(t, height: height, color: nameColor)
        let size: CGSize
        let drawFont = font.withSize(height / 1.15)
        let attrs: [NSAttributedString.Key: Any] = [.font: drawFont, .foregroundColor: nameColor]
        if let img { size = img.size }
        else { size = (t as NSString).size(withAttributes: attrs) }
        // Names stay inside the frame.
        let lx = max(box.minX + 3 + size.width / 2, min(centerX, box.maxX - 3 - size.width / 2))
        let h = size.height
        let tries: [CGFloat] = [0, -h, h + 2 * markR + 2, -2 * h, 2 * h + 2 * markR + 2, -3 * h]
        var rect: CGRect?
        for d in tries {
            let ly = max(box.minY + 3 + h, min(bottomY + d, box.maxY - 3))
            let q = CGRect(x: lx - size.width / 2, y: ly - h, width: size.width, height: h)
            if !placed.contains(where: { $0.intersects(q.insetBy(dx: -1, dy: -1)) }) {
                rect = q
                break
            }
        }
        if rect == nil {
            if !must { return }
            let ly = max(box.minY + 3 + h, min(bottomY, box.maxY - 3))
            rect = CGRect(x: lx - size.width / 2, y: ly - h, width: size.width, height: h)
        }
        guard let rect else { return }
        placed.append(rect)
        if let img {
            if let shadow = GameFont.shared.nameImage(
                t, height: height,
                color: UIColor(red: 0x10 / 255, green: 0x08 / 255, blue: 0x06 / 255, alpha: 0.88)) {
                for dx in [-1, 1] { for dy in [-1, 1] {
                    shadow.draw(at: CGPoint(x: rect.minX + CGFloat(dx), y: rect.minY + CGFloat(dy)))
                } }
            }
            img.draw(at: rect.origin)
            return
        }
        let shadow: [NSAttributedString.Key: Any] = [
            .font: drawFont,
            .foregroundColor: UIColor(red: 0x10 / 255, green: 0x08 / 255, blue: 0x06 / 255, alpha: 0.88),
        ]
        for dx in [-1, 1] { for dy in [-1, 1] {
            (t as NSString).draw(at: CGPoint(x: rect.minX + CGFloat(dx), y: rect.minY + CGFloat(dy)),
                                 withAttributes: shadow)
        } }
        (t as NSString).draw(at: rect.origin, withAttributes: attrs)
    }
}
