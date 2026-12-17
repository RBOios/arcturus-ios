import UIKit

/// Minimap overlay, ported from the Android MiniMap: the walkable part of the field
/// map the party is on, shrunk, with enterable places (gold), the quest goal (red),
/// NPCs (cyan) and the party (green arrow). North up, or turning with the camera.
/// Shows only while the party walks a field map; never takes touches.
/// Names use the game's glyphs or the user's imported font (GameFont).
/// The view's frame is the square box itself (set by the view controller).
final class MiniMapView: UIView {
    var rotate = true { didSet { setNeedsDisplay() } }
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
        let ok = emu_minimap_state(&s) != 0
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
        var buf = [CChar](repeating: 0, count: 8192)
        let n = Int(emu_minimap_marks(&buf, Int32(buf.count)))
        if n > 0 {
            let bytes = buf[0..<min(n, buf.count)].map { UInt8(bitPattern: $0) }
            for line in CoreText.decodeCP949(bytes).split(separator: "\n") {
                let f = line.split(separator: " ", maxSplits: 3)
                guard f.count == 4, let kind = Int(f[0]), let x = Float(f[1]), let z = Float(f[2]) else { continue }
                marks.append(Mark(kind: kind, x: x, z: z, name: String(f[3])))
            }
        }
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
        let worldW = Float(mw) * 5, worldH = Float(mh) * 5
        // Show the part around the party: a window of the map, not the whole of a large one.
        let view = max(140, min(max(bx1 - bx0, bz1 - bz0) * 1.15, 400))
        let cx: Float, cz: Float
        if rotate { cx = px; cz = pz }
        else {
            cx = clampF(px, bx0 - 20 + view / 2, bx1 + 20 - view / 2)
            cz = clampF(pz, bz0 - 20 + view / 2, bz1 + 20 - view / 2)
        }
        let sc = size / view                       // points per world unit
        // Camera facing as a map heading, degrees clockwise from north (Android: YAW_SIGN -1).
        let turn: Float = rotate ? yaw : 0         // rotate by -heading where heading = -yaw
        let rad = CGFloat(turn) * .pi / 180
        let cs = Float(cos(rad)), sn = Float(sin(rad))
        let center = CGPoint(x: box.midX, y: box.midY)

        let frame = UIBezierPath(roundedRect: box, cornerRadius: 6)
        ctx.setFillColor(UIColor(red: 0x10 / 255, green: 0x08 / 255, blue: 0x06 / 255, alpha: 0xB0 / 255).cgColor)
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
        let nameFont = GameFont.shared.uiFont(size: max(11, CGFloat(size) * 0.065))
        for k in marks {
            let ex = (k.x - cx) * sc, ey = -(k.z - cz) * sc
            var x = Float(center.x) + ex * cs - ey * sn
            var y = Float(center.y) + ex * sn + ey * cs
            let out = !box.contains(CGPoint(x: CGFloat(x), y: CGFloat(y)))
            if out {
                x = clampF(x, Float(box.minX) + 5, Float(box.maxX) - 5)
                y = clampF(y, Float(box.minY) + 5, Float(box.maxY) - 5)
            }
            let r: CGFloat = k.kind == 3 ? 3.2 : k.kind == 2 ? 6.5 : 4.5
            let fill: UIColor = k.kind == 2 ? UIColor(red: 1, green: 0x50 / 255, blue: 0x40 / 255, alpha: 1)
                : k.kind == 3 ? UIColor(red: 0x48 / 255, green: 0xd8 / 255, blue: 0xf0 / 255, alpha: 1)
                : UIColor(red: 0xf4 / 255, green: 0xca / 255, blue: 0x60 / 255, alpha: 1)
            let diamond = UIBezierPath()
            diamond.move(to: CGPoint(x: CGFloat(x), y: CGFloat(y) - r))
            diamond.addLine(to: CGPoint(x: CGFloat(x) + r, y: CGFloat(y)))
            diamond.addLine(to: CGPoint(x: CGFloat(x), y: CGFloat(y) + r))
            diamond.addLine(to: CGPoint(x: CGFloat(x) - r, y: CGFloat(y)))
            diamond.close()
            fill.setFill(); diamond.fill()
            UIColor(red: 0x20 / 255, green: 0x10 / 255, blue: 0x08 / 255, alpha: 1).setStroke()
            diamond.lineWidth = 1.5; diamond.stroke()
            // The main quest's goal is only called that: its script name says nothing to a player.
            let name = k.kind == 2 ? "메인 이벤트" : k.name
            if (!out || k.kind == 2) && k.kind != 3 && !name.isEmpty {
                drawName(name, centerX: CGFloat(x), bottomY: CGFloat(y) - r - 1, font: nameFont, in: box)
            }
        }
        // The party: an arrow the way it walks.
        let ex = (px - cx) * sc, ey = -(pz - cz) * sc
        let ax = Float(center.x) + ex * cs - ey * sn
        let ay = Float(center.y) + ex * sn + ey * cs
        let r: CGFloat = 7
        ctx.translateBy(x: CGFloat(ax), y: CGFloat(ay))
        ctx.rotate(by: CGFloat(heading + turn) * .pi / 180)
        let arrow = UIBezierPath()
        arrow.move(to: CGPoint(x: 0, y: -r))
        arrow.addLine(to: CGPoint(x: r * 0.7, y: r * 0.7))
        arrow.addLine(to: CGPoint(x: 0, y: r * 0.3))
        arrow.addLine(to: CGPoint(x: -r * 0.7, y: r * 0.7))
        arrow.close()
        UIColor(red: 0x4c / 255, green: 1, blue: 0x7a / 255, alpha: 1).setFill(); arrow.fill()
        UIColor(red: 0x06 / 255, green: 0x20 / 255, blue: 0x0c / 255, alpha: 1).setStroke()
        arrow.lineWidth = 1.5; arrow.stroke()
        ctx.restoreGState()

        ctx.setStrokeColor(UIColor(red: 0xd3 / 255, green: 0xb6 / 255, blue: 0x46 / 255, alpha: 0xD0 / 255).cgColor)
        ctx.setLineWidth(2)
        ctx.addPath(frame.cgPath)
        ctx.strokePath()
        // Turning: a small N on the rim, the way north lies.
        if rotate {
            let rr = CGFloat(size) / 2 - 9
            let nx = center.x + rr * CGFloat(sn), ny = center.y - rr * CGFloat(cs)
            ctx.setFillColor(UIColor(red: 0x10 / 255, green: 0x08 / 255, blue: 0x06 / 255, alpha: 0.88).cgColor)
            ctx.fillEllipse(in: CGRect(x: nx - 7, y: ny - 7, width: 14, height: 14))
            let attrs: [NSAttributedString.Key: Any] = [
                .font: UIFont.boldSystemFont(ofSize: 10),
                .foregroundColor: UIColor(red: 1, green: 0x6a / 255, blue: 0x50 / 255, alpha: 1),
            ]
            let s = ("N" as NSString).size(withAttributes: attrs)
            ("N" as NSString).draw(at: CGPoint(x: nx - s.width / 2, y: ny - s.height / 2), withAttributes: attrs)
        }
    }

    private func drawName(_ t: String, centerX: CGFloat, bottomY: CGFloat, font: UIFont, in box: CGRect) {
        // The game's own lettering when its glyphs are imported (and no user
        // font overrides it), drawn with the same dark rim as the text path.
        let nameColor = UIColor(red: 1, green: 0xe9 / 255, blue: 0xa0 / 255, alpha: 1)
        if let img = GameFont.shared.nameImage(t, height: font.pointSize * 1.15, color: nameColor) {
            let size = img.size
            let lx = max(box.minX + 3 + size.width / 2, min(centerX, box.maxX - 3 - size.width / 2))
            let ly = max(box.minY + 3 + size.height, bottomY)
            let origin = CGPoint(x: lx - size.width / 2, y: ly - size.height)
            if let shadow = GameFont.shared.nameImage(
                t, height: font.pointSize * 1.15,
                color: UIColor(red: 0x10 / 255, green: 0x08 / 255, blue: 0x06 / 255, alpha: 0.88)) {
                for dx in [-1, 1] { for dy in [-1, 1] {
                    shadow.draw(at: CGPoint(x: origin.x + CGFloat(dx), y: origin.y + CGFloat(dy)))
                } }
            }
            img.draw(at: origin)
            return
        }
        let attrs: [NSAttributedString.Key: Any] = [
            .font: font,
            .foregroundColor: nameColor,
        ]
        let size = (t as NSString).size(withAttributes: attrs)
        // Names stay inside the frame.
        let lx = max(box.minX + 3 + size.width / 2, min(centerX, box.maxX - 3 - size.width / 2))
        let ly = max(box.minY + 3 + size.height, bottomY)
        let origin = CGPoint(x: lx - size.width / 2, y: ly - size.height)
        let shadow: [NSAttributedString.Key: Any] = [
            .font: font,
            .foregroundColor: UIColor(red: 0x10 / 255, green: 0x08 / 255, blue: 0x06 / 255, alpha: 0.88),
        ]
        for dx in [-1, 1] { for dy in [-1, 1] {
            (t as NSString).draw(at: CGPoint(x: origin.x + CGFloat(dx), y: origin.y + CGFloat(dy)), withAttributes: shadow)
        } }
        (t as NSString).draw(at: origin, withAttributes: attrs)
    }
}
