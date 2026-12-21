import UIKit

/// On-screen gamepad, ported 1:1 from the Android VPad (v1.2.2): same controls,
/// same layout formulas, same colours and labels. It sends the same button ids a
/// real pad does, so the button settings apply to it too. The right stick is
/// analog, like a real pad's: camera in the field, pointer in the windows; the
/// left side is a cross or, by choice, an analog stick as well. Four spare
/// buttons (S1-S4) do whatever the button settings give them. Every control can
/// be moved, resized and hidden in the layout editor, separately for wide and
/// upright screens. Touches that miss every control fall through to the views
/// below (the game, where a touch works as the mouse). Upright screens use
/// the arrangement from the Android reference video (see layout()).
///
/// Android dp are iOS points here (1 dp = 1 pt), so every size below is the
/// Android number unchanged. The one iOS-only addition is `layoutInset`: the
/// layout is computed inside the safe area so the notch / home indicator never
/// covers a control; on a screen without insets it is exactly the Android one.
final class VPadView: UIView {
    /// Button ids match GamepadManager's, so one mapping serves both pads.
    /// D-pad directions report "dpadLeft/Up/Right/Down".
    var onKey: ((String, Bool) -> Void)?
    var onStick: ((Float, Float) -> Void)?
    var onLeftStick: ((Float, Float) -> Void)?

    /// First-run screen: only the A/B buttons show (and take touches), in
    /// their usual places, over the RetroMenu-style boxes. Layout-editor
    /// hidden flags do not apply to them here.
    var firstRunMode = false {
        didSet {
            if firstRunMode != oldValue {
                releaseAll()
                setNeedsDisplay()
            }
        }
    }

    /* controls: 0 = d-pad (or left stick), 1-4 round buttons, 5-15 pills, 16 = right stick */
    private static let codes = ["", "a", "b", "x", "y",
                                "l1", "r1", "l3", "select", "start",
                                "l2", "r2",
                                "s1", "s2", "s3", "s4", ""]
    private var labels = ["", "A", "B", "X", "Y", "L1", "R1", "L3", "SELECT", "START", "L2", "R2", "S1", "S2", "S3", "S4", ""]
    private static let names = ["십자키", "A", "B", "X", "Y", "L1", "R1", "L3", "SELECT", "START", "L2", "R2", "S1", "S2", "S3", "S4", "오른쪽 스틱"]
    private static let n = codes.count, firstPill = 5, firstSpecial = 12, stick = n - 1
    private static let dirs = ["dpadLeft", "dpadUp", "dpadRight", "dpadDown"]

    private let prefs = Prefs.shared
    private var scale: CGFloat = 1
    private var leftStick = false                    // the left control is an analog stick
    /* base layout, then the user's offsets (fractions of the view), sizes and hidden flags on top */
    private var bx = [CGFloat](repeating: 0, count: VPadView.n)
    private var by = [CGFloat](repeating: 0, count: VPadView.n)
    private var brad = [CGFloat](repeating: 0, count: VPadView.n)
    private var bpill = [CGRect](repeating: .zero, count: VPadView.n)
    private var ox = [CGFloat](repeating: 0, count: VPadView.n)
    private var oy = [CGFloat](repeating: 0, count: VPadView.n)
    private var sc = [CGFloat](repeating: 1, count: VPadView.n)
    private var hid = [Bool](repeating: false, count: VPadView.n)
    private var cx = [CGFloat](repeating: 0, count: VPadView.n)
    private var cy = [CGFloat](repeating: 0, count: VPadView.n)
    private var rad = [CGFloat](repeating: 0, count: VPadView.n)
    private var pill = [CGRect](repeating: .zero, count: VPadView.n)
    private var held = [Int](repeating: 0, count: VPadView.n) // pointers holding each control
    private var dir = [Bool](repeating: false, count: 4)
    private var owner: [UITouch: Int] = [:]          // touch -> control
    private var dpR: CGFloat = 0, stR: CGFloat = 0   // d-pad radius, stick radius
    private var kx: CGFloat = 0, ky: CGFloat = 0     // right knob offset
    private var lkx: CGFloat = 0, lky: CGFloat = 0   // left knob offset

    /// Safe-area insets the layout stays inside (iOS only; zero = Android).
    var layoutInset = UIEdgeInsets.zero {
        didSet { if layoutInset != oldValue { relayout() } }
    }
    private var layoutRect: CGRect { bounds.inset(by: layoutInset) }

    private let haptic = UIImpactFeedbackGenerator(style: .light)

    override init(frame: CGRect) {
        super.init(frame: frame)
        backgroundColor = .clear
        isOpaque = false
        isMultipleTouchEnabled = true
        leftStick = prefs.leftStick
    }
    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }

    override var isHidden: Bool {
        didSet { if isHidden { releaseAll() } }
    }

    /// A button is named after what the button settings make it do.
    func setLabel(_ id: String, _ name: String) {
        for i in 0..<VPadView.n where VPadView.codes[i] == id && !id.isEmpty { labels[i] = name }
        setNeedsDisplay()
    }
    private var lit = [Bool](repeating: false, count: VPadView.n)
    private var litName = [String?](repeating: nil, count: VPadView.n)
    /// A button shown lit, with a name of its own, while what it switched on
    /// stays on (fast forward fixed on).
    func setLit(_ id: String, _ on: Bool, _ name: String) {
        for i in 0..<VPadView.n where VPadView.codes[i] == id && !id.isEmpty {
            lit[i] = on
            litName[i] = on ? name : nil
        }
        setNeedsDisplay()
    }
    func setLeftStick(_ on: Bool) {
        if on == leftStick { return }
        releaseAll()
        leftStick = on
        setNeedsDisplay()
    }
    /// 20..100 percent; the editor always shows the controls fully.
    func setOpacity(_ pct: Int) {
        opacity = CGFloat(max(10, min(100, pct))) / 100
        if !editing { alpha = opacity }
    }
    private var opacity: CGFloat = 1

    /// Labels in the game's own lettering (the 18 pixel font the app menus use),
    /// scaled up, with a dark rim like the game's window text. Text of height
    /// `size` centred at x, y. Falls back to the bundled pixel font until the
    /// glyphs are imported, as on Android.
    private func drawLabel(_ t: String, _ x: CGFloat, _ y: CGFloat, _ size: CGFloat, _ color: UIColor) {
        if t.isEmpty { return }
        let dark = colorIsDark(color)   // dark text on a lit button: a light rim
        let rim = dark ? UIColor(red: 1, green: 244 / 255, blue: 192 / 255, alpha: 0x70 / 255)
                       : UIColor(red: 16 / 255, green: 6 / 255, blue: 6 / 255, alpha: 0xD0 / 255)
        let o = max(1, size / 18)
        if let img = GameFont.shared.nameImage(t, height: size, color: color),
           let rimImg = GameFont.shared.nameImage(t, height: size, color: rim) {
            let origin = CGPoint(x: x - img.size.width / 2, y: y - img.size.height / 2)
            for dx in [-1, 0, 1] { for dy in [-1, 0, 1] where dx != 0 || dy != 0 {
                rimImg.draw(at: CGPoint(x: origin.x + CGFloat(dx) * o, y: origin.y + CGFloat(dy) * o))
            } }
            img.draw(at: origin)
            return
        }
        let font = GameFont.shared.uiFont(size: size)
        let attrs: [NSAttributedString.Key: Any] = [.font: font, .foregroundColor: color]
        let rimAttrs: [NSAttributedString.Key: Any] = [.font: font, .foregroundColor: rim]
        let s = (t as NSString).size(withAttributes: attrs)
        let origin = CGPoint(x: x - s.width / 2, y: y - s.height / 2)
        for dx in [-1, 0, 1] { for dy in [-1, 0, 1] where dx != 0 || dy != 0 {
            (t as NSString).draw(at: CGPoint(x: origin.x + CGFloat(dx) * o, y: origin.y + CGFloat(dy) * o),
                                 withAttributes: rimAttrs)
        } }
        (t as NSString).draw(at: origin, withAttributes: attrs)
    }
    private func colorIsDark(_ color: UIColor) -> Bool {
        var r: CGFloat = 0, g: CGFloat = 0, b: CGFloat = 0, a: CGFloat = 0
        color.getRed(&r, green: &g, blue: &b, alpha: &a)
        return (r + g + b) * 255 < 200
    }
    /// Width of a label at the given height, for keeping long names in a pill.
    private func labelWidth(_ t: String, height: CGFloat) -> CGFloat {
        GameFont.shared.textWidth(t, height: height)
    }
    func reloadFont() { setNeedsDisplay() }

    /// Keep status messages clear of the top row of controls: how far the
    /// shoulder pills reach in from either edge on a wide screen
    /// (Android VPad.statusInset; no fold mode on iOS).
    func statusInset() -> CGFloat {
        if bounds.height > bounds.width { return 0 }
        var edge: CGFloat = 0
        for i in [5, 6, 10, 11] where !hid[i] && pill[i].minY < bounds.height * 0.25 {
            edge = max(edge, min(pill[i].maxX, bounds.width - pill[i].minX))
        }
        return edge
    }
    /// The visible controls in game coordinates, including custom
    /// placements (Android 1.3.14 VPad.readingBounds): one x0,y0,x1,y1
    /// box per control overlapping the picture, handed to the core with
    /// the dialogue text size so enlarged text stays clear of the pad.
    /// Empty while the pad is hidden. On the first-run screen only A/B
    /// are visible, so only they are reported.
    func readingBounds(picture: CGRect, gameW: Int, gameH: Int) -> [Int32] {
        if isHidden || bounds.isEmpty { return [] }
        var boxes: [Int32] = []
        for i in 0..<VPadView.n {
            if hid[i] { continue }
            if firstRunMode && i != 1 && i != 2 { continue }
            let p = i >= VPadView.firstPill && i < VPadView.stick ? pill[i] : nil
            let y = p?.minY ?? cy[i] - rad[i]
            let bottom = p?.maxY ?? cy[i] + rad[i]
            let x = p?.minX ?? cx[i] - rad[i]
            let end = p?.maxX ?? cx[i] + rad[i]
            if bottom <= picture.minY || y >= picture.maxY ||
                end <= picture.minX || x >= picture.maxX { continue }
            boxes.append(Int32(((x - picture.minX) * CGFloat(gameW) / picture.width).rounded(.down)))
            boxes.append(Int32(((y - picture.minY) * CGFloat(gameH) / picture.height).rounded(.down)))
            boxes.append(Int32(((end - picture.minX) * CGFloat(gameW) / picture.width).rounded(.up)))
            boxes.append(Int32(((bottom - picture.minY) * CGFloat(gameH) / picture.height).rounded(.up)))
        }
        return boxes
    }
    /// The bottom of the shoulder row at the top of a wide screen (0 on an
    /// upright one): things drawn up there go below it.
    func topRowBottom() -> CGFloat {
        if bounds.height > bounds.width { return 0 }
        var b: CGFloat = 0
        for i in [5, 6, 10, 11] where !hid[i] && pill[i].minY < bounds.height * 0.3 {
            b = max(b, pill[i].maxY)
        }
        return b
    }
    /// The top of the START button on a wide screen (the screen height on an upright one).
    func rightColumnTop() -> CGFloat {
        bounds.height > bounds.width || hid[9] ? bounds.height : pill[9].minY
    }
    /// The top of the highest control on an upright screen (the screen height
    /// on a wide one): the picture stays above it.
    func controlsTop() -> CGFloat {
        if bounds.height <= bounds.width { return bounds.height }
        var t = bounds.height
        for i in 0..<VPadView.n where !hid[i] {
            t = min(t, i >= VPadView.firstPill && i < VPadView.stick ? pill[i].minY : cy[i] - rad[i])
        }
        return t
    }
    /// Where a control sits, for anchoring popovers (START = 9).
    func controlRect(_ i: Int) -> CGRect {
        if i >= VPadView.firstPill && i < VPadView.stick { return pill[i] }
        return CGRect(x: cx[i] - rad[i], y: cy[i] - rad[i], width: rad[i] * 2, height: rad[i] * 2)
    }
    /// 0 small, 1 normal, 2 large.
    func setSize(_ s: Int) {
        scale = s == 0 ? 0.8 : s == 2 ? 1.25 : 1
        relayout()
        setNeedsDisplay()
    }

    private var upright: Bool { bounds.height > bounds.width }
    private var lastSize = CGSize.zero
    override func layoutSubviews() {
        super.layoutSubviews()
        if bounds.size != lastSize {
            // Rotating mid-edit keeps the edits under the orientation they
            // were made in, and nothing stays held across the change
            // (Android VPad.onSizeChanged).
            if editing && lastSize != .zero {
                saveLayout(upright: lastSize.height > lastSize.width)
                sel = -1
                dragTouch = nil
            }
            lastSize = bounds.size
            releaseAll()
            loadLayout()
            layout()
        }
    }
    private func relayout() {
        layout()
        setNeedsDisplay()
    }

    /* ---------------- layout (Android formulas, dp = pt) ---------------- */
    private func layout() {
        let r = layoutRect
        let w = r.width, h = r.height
        guard w > 0, h > 0 else { return }
        let upright = h > w
        let base = upright ? min(w * 0.17, 78) : min(h * 0.2, 78)
        // A large pad still fits the screen (Android 1.3.2 cap).
        dpR = min(base * scale, upright ? min(w * 0.21, h * 0.15) : min(h * 0.205, w * 0.15))
        let m = max(min(w, h) * 0.04, 12)
        // On a wide screen the d-pad and right-stick circles need 1.72r
        // between centres; their separation here is w - 3m - 3.9r, so a
        // large pad on a narrow screen shrinks instead of overlapping
        // (Android 1.3.14; the fold-mode twin of this cap has no iOS
        // counterpart).
        if !upright { dpR = min(dpR, max(1, (w - 3 * m) / 5.63)) }
        let br = dpR * 0.37, off = dpR * 0.68
        stR = dpR * 0.72
        // Upright arrangement follows the Android reference video: the
        // clusters sit at the bottom corners with the right stick between
        // them, SELECT/START just above the clusters, the spare buttons in
        // a column down the left edge and the shoulder row above that.
        // (VPad.java's upright formula puts S1-S4 in a 2x2 block over a
        // bottom-centre stick instead; sizes, colours and labels are the
        // same either way, and the wide layout is VPad.java unchanged.)
        let bottom = h - m - dpR
        bset(0, m + dpR, bottom, dpR)
        let fx = w - m - dpR
        bset(1, fx + off, bottom, br); bset(2, fx, bottom + off, br)
        bset(3, fx, bottom - off, br); bset(4, fx - off, bottom, br)
        let pw = br * 2.4, ph = br * 1.15, sw = br * 2.9
        let py = bottom - dpR - m * 0.6 - ph
        bpill[7] = CGRect(x: bx[0] - dpR, y: py, width: pw, height: ph)
        if upright {
            // SELECT beside L3, START above the face buttons, both over the
            // picture's lower corners as in the reference.
            bpill[8] = CGRect(x: bpill[7].maxX + m * 0.6, y: py, width: sw, height: ph)
            bpill[9] = CGRect(x: w - m - sw, y: py, width: sw, height: ph)
        } else {
            bpill[8] = CGRect(x: bx[0] + dpR - sw, y: py, width: sw, height: ph)
            bpill[9] = CGRect(x: fx - dpR, y: py, width: sw, height: ph)
        }
        /* right stick: between the face buttons and the middle, low */
        let sR = upright ? dpR * 0.62 : stR
        if upright { bset(VPadView.stick, w * 0.5, bottom, sR) }
        else { bset(VPadView.stick, fx - dpR - m - sR * 1.25, h - m - sR, sR) }
        /* spare buttons: down the left edge between the shoulder row and L3 */
        var sph = ph * 0.85
        if upright {
            let gap: CGFloat = 6
            let y1 = py - m * 0.6
            for k in 0..<4 {
                let y = y1 - CGFloat(4 - k) * sph - CGFloat(3 - k) * gap
                bpill[VPadView.firstSpecial + k] = CGRect(x: m, y: y, width: pw, height: sph)
            }
            /* shoulder row above the spare column */
            let top = bpill[VPadView.firstSpecial].minY - m * 0.6 - ph
            bpill[5] = CGRect(x: m, y: top, width: pw, height: ph)
            bpill[6] = CGRect(x: w - m - pw, y: top, width: pw, height: ph)
            bpill[10] = CGRect(x: bpill[5].maxX + m * 0.6, y: top, width: pw, height: ph)   // map
            bpill[11] = CGRect(x: bpill[6].minX - m * 0.6 - pw, y: top, width: pw, height: ph) // fast forward
        } else {
            /* shoulder row at the top of a wide screen */
            let top = m
            bpill[5] = CGRect(x: m, y: top, width: pw, height: ph)
            bpill[6] = CGRect(x: w - m - pw, y: top, width: pw, height: ph)
            bpill[10] = CGRect(x: bpill[5].maxX + m * 0.6, y: top, width: pw, height: ph)   // map
            bpill[11] = CGRect(x: bpill[6].minX - m * 0.6 - pw, y: top, width: pw, height: ph) // fast forward
            let y0 = bpill[5].maxY + m * 0.6, y1 = bpill[7].minY - m * 0.6
            var gap = max(4, (y1 - y0 - 4 * sph) / 3)
            if gap * 3 + 4 * sph > y1 - y0 { sph = (y1 - y0 - 3 * 4) / 4; gap = 4 }
            for k in 0..<4 {
                let y = y0 + CGFloat(k) * (sph + gap)
                bpill[VPadView.firstSpecial + k] = CGRect(x: m, y: y, width: pw, height: sph)
            }
        }
        for i in VPadView.firstPill..<VPadView.stick {
            bx[i] = bpill[i].midX
            by[i] = bpill[i].midY
        }
        place()
    }
    private func bset(_ i: Int, _ x: CGFloat, _ y: CGFloat, _ r: CGFloat) {
        bx[i] = x; by[i] = y; brad[i] = r
    }
    /// The base layout moved and sized as the user set it, kept on the screen.
    private func place() {
        let r = layoutRect
        let w = r.width, h = r.height
        guard w > 0 else { return }
        for i in 0..<VPadView.n {
            var x = bx[i] + ox[i] * w, y = by[i] + oy[i] * h
            let s = sc[i]
            if i >= VPadView.firstPill && i < VPadView.stick {
                let hw = bpill[i].width / 2 * s, hh = bpill[i].height / 2 * s
                x = max(hw, min(w - hw, x)); y = max(hh, min(h - hh, y))
                pill[i] = CGRect(x: r.minX + x - hw, y: r.minY + y - hh, width: hw * 2, height: hh * 2)
                rad[i] = hh
            } else {
                let rr = brad[i] * s
                x = max(rr, min(w - rr, x)); y = max(rr, min(h - rr, y))
                rad[i] = rr
            }
            cx[i] = r.minX + x
            cy[i] = r.minY + y
        }
    }
    /* "i,ox,oy,s,h;..." per orientation, the Android storage format */
    private func loadLayout() {
        for i in 0..<VPadView.n { ox[i] = 0; oy[i] = 0; sc[i] = 1; hid[i] = false }
        guard let s = prefs.vpadLayout(upright: upright) else { return }
        for part in s.split(separator: ";") {
            let f = part.split(separator: ",")
            guard f.count == 5, let i = Int(f[0]), i >= 0, i < VPadView.n,
                  let x = Double(f[1]), let y = Double(f[2]), let z = Double(f[3])
            else { continue }
            ox[i] = CGFloat(x); oy[i] = CGFloat(y)
            sc[i] = max(0.5, min(2, CGFloat(z)))
            hid[i] = f[4] == "1"
        }
    }
    private func saveLayout(upright: Bool) {
        var parts: [String] = []
        for i in 0..<VPadView.n {
            if ox[i] == 0 && oy[i] == 0 && sc[i] == 1 && !hid[i] { continue }
            parts.append("\(i),\(ox[i]),\(oy[i]),\(sc[i]),\(hid[i] ? 1 : 0)")
        }
        prefs.setVpadLayout(upright: upright, parts.isEmpty ? nil : parts.joined(separator: ";"))
    }

    /* ---------------- layout editor ---------------- */
    private var editing = false
    private var sel = -1
    private var dragTouch: UITouch?
    private var dragX: CGFloat = 0, dragY: CGFloat = 0, dragOx: CGFloat = 0, dragOy: CGFloat = 0
    private var editDone: (() -> Void)?
    private var tool = [CGRect](repeating: .zero, count: 5)
    private static let toolNames = ["작게", "크게", "숨기기", "모두 처음대로", "완료"]
    var isEditing: Bool { editing }
    func startEdit(done: @escaping () -> Void) {
        releaseAll()
        editing = true
        editDone = done
        sel = -1
        alpha = 1
        setNeedsDisplay()
    }
    func finishEdit() {
        guard editing else { return }
        editing = false
        sel = -1
        saveLayout(upright: upright)
        alpha = opacity
        setNeedsDisplay()
        editDone?()
        editDone = nil
    }
    private func layoutTools() {
        let g: CGFloat = 8, bh: CGFloat = 40
        /* in the empty middle: a wide screen keeps its controls at the sides,
           an upright one below the picture */
        let room = upright ? bounds.width - 2 * g : bounds.width * 0.55
        let bw = min(92, (room - g * 4) / 5.6), total = bw * 5.6 + g * 4
        var x = (bounds.width - total) / 2
        let y = upright ? bounds.height * 0.25 : bounds.height * 0.3
        for i in 0..<5 {
            let wi = i == 3 ? bw * 1.6 : bw
            tool[i] = CGRect(x: x, y: y, width: wi, height: bh)
            x += wi + g
        }
    }
    private func hitAny(_ x: CGFloat, _ y: CGFloat) -> Int {
        var best = -1, bd = CGFloat.greatestFiniteMagnitude
        for i in 0..<VPadView.n {
            var d: CGFloat
            if i >= VPadView.firstPill && i < VPadView.stick {
                let p = pill[i]
                if x < p.minX - 6 || x > p.maxX + 6 || y < p.minY - 6 || y > p.maxY + 6 { continue }
                d = abs(x - p.midX) + abs(y - p.midY)
            } else {
                let dx = x - cx[i], dy = y - cy[i]
                d = dx * dx + dy * dy
                if d > rad[i] * rad[i] * 1.1 { continue }
                d = sqrt(d)
            }
            if d < bd { bd = d; best = i }
        }
        return best
    }
    private func editBegan(_ touch: UITouch, first: Bool) {
        let p = touch.location(in: self)
        layoutTools()
        for t in 0..<5 where tool[t].contains(p) {
            toolAction(t)
            haptic.impactOccurred()
            setNeedsDisplay()
            return
        }
        let c = hitAny(p.x, p.y)
        if c >= 0 {
            sel = c
            dragTouch = touch
            dragX = p.x; dragY = p.y; dragOx = ox[c]; dragOy = oy[c]
            haptic.impactOccurred()
        } else if first {
            sel = -1
        }
        setNeedsDisplay()
    }
    private func toolAction(_ t: Int) {
        switch t {
        case 0, 1:
            if sel >= 0 {
                sc[sel] = max(0.5, min(2, ((sc[sel] + (t == 0 ? -0.1 : 0.1)) * 10).rounded() / 10))
                place()
            }
        case 2:
            if sel >= 0 { hid[sel].toggle() }
        case 3:
            for i in 0..<VPadView.n { ox[i] = 0; oy[i] = 0; sc[i] = 1; hid[i] = false }
            sel = -1
            place()
        case 4:
            finishEdit()
        default:
            break
        }
    }

    /* ---------------- play ---------------- */
    private func hit(_ x: CGFloat, _ y: CGFloat) -> Int {
        if firstRunMode {
            var best = -1, bd = CGFloat.greatestFiniteMagnitude
            for i in 1...2 {
                let ex = x - cx[i], ey = y - cy[i], d = ex * ex + ey * ey, r = rad[i] * 1.3
                if d <= r * r && d < bd { bd = d; best = i }
            }
            return best
        }
        // The drawn button wins over the enlarged hit area of a nearby
        // stick or direction pad (Android 1.3.2, tightened in 1.3.14:
        // visible circles resolve before the extra touch margins, so a
        // large pad's right stick no longer steals touches on the Y
        // button's edge, nor the d-pad the face buttons').
        for i in VPadView.firstPill..<VPadView.stick where !hid[i] && pill[i].contains(CGPoint(x: x, y: y)) {
            return i
        }
        let dx = x - cx[0], dy = y - cy[0], d2 = dx * dx + dy * dy
        let sx = x - cx[VPadView.stick], sy = y - cy[VPadView.stick], s2 = sx * sx + sy * sy
        if !hid[0] && d2 <= rad[0] * rad[0] { return 0 }
        if !hid[VPadView.stick] && s2 <= rad[VPadView.stick] * rad[VPadView.stick] {
            return VPadView.stick
        }
        var best = -1, bd = CGFloat.greatestFiniteMagnitude
        for i in 1..<VPadView.firstPill where !hid[i] {
            let ex = x - cx[i], ey = y - cy[i], d = ex * ex + ey * ey, r = rad[i] * 1.3
            if d <= r * r && d < bd { bd = d; best = i }
        }
        if best >= 0 && bd <= rad[best] * rad[best] { return best }
        if !hid[0] && d2 <= rad[0] * rad[0] * 1.3 * 1.3 { return 0 }
        if !hid[VPadView.stick] && s2 <= rad[VPadView.stick] * rad[VPadView.stick] * 1.35 * 1.35 {
            return VPadView.stick
        }
        if best >= 0 { return best }
        let pad: CGFloat = 8
        for i in VPadView.firstPill..<VPadView.stick where !hid[i] {
            let p = pill[i]
            if x >= p.minX - pad && x <= p.maxX + pad && y >= p.minY - pad && y <= p.maxY + pad {
                return i
            }
        }
        return -1
    }

    /// Misses fall through to the game below (touch mouse), as on Android.
    override func hitTest(_ point: CGPoint, with event: UIEvent?) -> UIView? {
        if isHidden || alpha < 0.01 || !isUserInteractionEnabled { return nil }
        if editing { return self }
        return hit(point.x, point.y) >= 0 ? self : nil
    }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        if editing {
            for (i, t) in touches.enumerated() { editBegan(t, first: i == 0 && owner.isEmpty) }
            return
        }
        for t in touches {
            let p = t.location(in: self)
            let c = hit(p.x, p.y)
            guard c >= 0 else { continue }
            owner[t] = c
            if c == 0 { left(p.x, p.y) }
            else if c == VPadView.stick { stick(p.x, p.y) }
            else { press(c, true) }
            haptic.impactOccurred()
        }
        setNeedsDisplay()
    }
    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
        if editing {
            if let t = dragTouch, touches.contains(t), sel >= 0 {
                let p = t.location(in: self)
                let r = layoutRect
                ox[sel] = dragOx + (p.x - dragX) / r.width
                oy[sel] = dragOy + (p.y - dragY) / r.height
                place()
            }
            setNeedsDisplay()
            return
        }
        for t in touches {
            guard let c = owner[t] else { continue }
            let p = t.location(in: self)
            if c == 0 { left(p.x, p.y) }
            else if c == VPadView.stick { stick(p.x, p.y) }
        }
        setNeedsDisplay()
    }
    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        endTouches(touches, cancelled: false)
    }
    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) {
        endTouches(touches, cancelled: true)
    }
    private func endTouches(_ touches: Set<UITouch>, cancelled: Bool) {
        if editing {
            if let t = dragTouch, touches.contains(t) {
                dragTouch = nil
                /* keep what was dragged where it ended up (place() keeps it on the screen) */
                if sel >= 0 {
                    let r = layoutRect
                    ox[sel] = (cx[sel] - r.minX - bx[sel]) / r.width
                    oy[sel] = (cy[sel] - r.minY - by[sel]) / r.height
                }
            }
            setNeedsDisplay()
            return
        }
        if cancelled {
            releaseAll()
            return
        }
        for t in touches {
            guard let c = owner[t] else { continue }
            owner[t] = nil
            if c == 0 { leftOff() }
            else if c == VPadView.stick { stickOff() }
            else if c > 0 { press(c, false) }
        }
        setNeedsDisplay()
    }
    private func press(_ c: Int, _ down: Bool) {
        held[c] += down ? 1 : -1
        if down ? held[c] == 1 : held[c] == 0 {
            onKey?(VPadView.codes[c], down)
        }
        if held[c] < 0 { held[c] = 0 }
    }
    /// Analog: the knob follows the finger up to the rim; a small dead zone in the middle.
    private func stick(_ x: CGFloat, _ y: CGFloat) {
        let r = rad[VPadView.stick]
        var dx = x - cx[VPadView.stick], dy = y - cy[VPadView.stick]
        let d = sqrt(dx * dx + dy * dy)
        if d > r { dx *= r / d; dy *= r / d }
        kx = dx; ky = dy; held[VPadView.stick] = 1
        var nx = dx / r, ny = dy / r
        if sqrt(nx * nx + ny * ny) < 0.15 { nx = 0; ny = 0 }
        onStick?(Float(nx), Float(ny))
    }
    private func stickOff() {
        kx = 0; ky = 0; held[VPadView.stick] = 0
        onStick?(0, 0)
    }
    private func left(_ x: CGFloat, _ y: CGFloat) {
        if !leftStick { dpad(x, y); return }
        let r = rad[0] * 0.8
        var dx = x - cx[0], dy = y - cy[0]
        let d = sqrt(dx * dx + dy * dy)
        if d > r { dx *= r / d; dy *= r / d }
        lkx = dx; lky = dy; held[0] = 1
        var nx = dx / r, ny = dy / r
        if sqrt(nx * nx + ny * ny) < 0.2 { nx = 0; ny = 0 }
        onLeftStick?(Float(nx), Float(ny))
    }
    private func leftOff() {
        if leftStick {
            lkx = 0; lky = 0; held[0] = 0
            onLeftStick?(0, 0)
        } else {
            setDirs([false, false, false, false])
        }
    }
    /// Eight directions: a diagonal holds two arrows.
    private func dpad(_ x: CGFloat, _ y: CGFloat) {
        let dx = x - cx[0], dy = y - cy[0]
        var n = [false, false, false, false]
        if dx * dx + dy * dy > rad[0] * rad[0] * 0.04 {
            let a = atan2(dy, dx) * 180 / .pi
            let s = Int(floor((a + 360 + 22.5).truncatingRemainder(dividingBy: 360) / 45)) // 0 = right, clockwise
            n[2] = s == 7 || s == 0 || s == 1
            n[3] = s >= 1 && s <= 3
            n[0] = s >= 3 && s <= 5
            n[1] = s >= 5 && s <= 7
        }
        setDirs(n)
    }
    private func setDirs(_ n: [Bool]) {
        for i in 0..<4 where n[i] != dir[i] {
            dir[i] = n[i]
            onKey?(VPadView.dirs[i], n[i])
        }
    }
    func releaseAll() {
        owner.removeAll()
        setDirs([false, false, false, false])
        if held[VPadView.stick] > 0 { stickOff() }
        if leftStick && held[0] > 0 { leftOff() }
        for i in 1..<VPadView.stick where held[i] > 0 {
            held[i] = 1
            press(i, false)
        }
        setNeedsDisplay()
    }

    /* ---------------- drawing: dark glass with the gold of the game's windows ---------------- */
    private static let fill = UIColor(red: 0x10 / 255, green: 0x06 / 255, blue: 0x06 / 255, alpha: 0x60 / 255)
    private static let fillOn = UIColor(red: 0xF4 / 255, green: 0xCA / 255, blue: 0x60 / 255, alpha: 0x90 / 255)
    private static let edge = UIColor(red: 0xD3 / 255, green: 0xB6 / 255, blue: 0x46 / 255, alpha: 0xB0 / 255)
    private static let text = UIColor(red: 1, green: 0xE9 / 255, blue: 0x86 / 255, alpha: 0xE0 / 255)
    private static let textOn = UIColor(red: 0x12 / 255, green: 0x02 / 255, blue: 0x02 / 255, alpha: 1)

    // Every visible control is drawn once at the selected opacity, even
    // over the dialogue panel on a wide screen (Android 1.3.14 removed
    // the 1.3.4 dialogue fade; enlarged dialogue now keeps clear of the
    // pad through readingBounds instead).
    override func draw(_ rect: CGRect) {
        guard let ctx = UIGraphicsGetCurrentContext() else { return }
        drawControls(ctx)
    }
    private func drawControls(_ ctx: CGContext) {
        if editing {
            ctx.setFillColor(UIColor(white: 0, alpha: 0x88 / 255).cgColor)
            ctx.fill(bounds)
        }
        for i in 0..<VPadView.n {
            if firstRunMode && i != 1 && i != 2 { continue }
            if hid[i] && !editing && !firstRunMode { continue }
            let dimmed = editing && hid[i]
            if dimmed {
                ctx.saveGState()
                ctx.setAlpha(80 / 255)
                ctx.beginTransparencyLayer(auxiliaryInfo: nil)
            }
            if i == 0 {
                if leftStick { drawStick(ctx, 0, lkx, lky, "L") } else { drawCross(ctx) }
            } else if i == VPadView.stick {
                drawStick(ctx, VPadView.stick, kx, ky, "R")
            } else {
                drawButton(ctx, i)
            }
            if dimmed {
                ctx.endTransparencyLayer()
                ctx.restoreGState()
            }
            if editing && i == sel {
                ctx.setStrokeColor(UIColor.white.cgColor)
                ctx.setLineWidth(3)
                if i >= VPadView.firstPill && i < VPadView.stick {
                    let p = pill[i].insetBy(dx: -5, dy: -5)
                    ctx.addPath(UIBezierPath(roundedRect: p, cornerRadius: p.height / 2).cgPath)
                    ctx.strokePath()
                } else {
                    ctx.strokeEllipse(in: CGRect(x: cx[i] - rad[i] - 5, y: cy[i] - rad[i] - 5,
                                                 width: (rad[i] + 5) * 2, height: (rad[i] + 5) * 2))
                }
            }
        }
        if editing { drawEditor(ctx) }
    }
    private func circle(_ ctx: CGContext, _ x: CGFloat, _ y: CGFloat, _ r: CGFloat,
                        fill: UIColor, edge: UIColor, width: CGFloat = 2) {
        let rect = CGRect(x: x - r, y: y - r, width: r * 2, height: r * 2)
        ctx.setFillColor(fill.cgColor)
        ctx.fillEllipse(in: rect)
        ctx.setStrokeColor(edge.cgColor)
        ctx.setLineWidth(width)
        ctx.strokeEllipse(in: rect)
    }
    private func drawCross(_ ctx: CGContext) {
        let R = rad[0], a = R * 0.34, L = R * 0.92, x0 = cx[0], y0 = cy[0], rr: CGFloat = 5
        circle(ctx, x0, y0, R,
               fill: UIColor(red: 0x10 / 255, green: 0x06 / 255, blue: 0x06 / 255, alpha: 0x30 / 255),
               edge: UIColor(red: 0xD3 / 255, green: 0xB6 / 255, blue: 0x46 / 255, alpha: 0x50 / 255))
        // The union of the two bars as one outline (Android Path.Op.UNION):
        // rounded outer corners, sharp concave ones, so the stroke has no
        // inner lines.
        let h = crossPath(x0, y0, a, L, rr)
        ctx.setFillColor(VPadView.fill.cgColor)
        ctx.addPath(h.cgPath)
        ctx.fillPath()
        let arm = [CGRect(x: x0 - L, y: y0 - a, width: L - a, height: a * 2),
                   CGRect(x: x0 - a, y: y0 - L, width: a * 2, height: L - a),
                   CGRect(x: x0 + a, y: y0 - a, width: L - a, height: a * 2),
                   CGRect(x: x0 - a, y: y0 + a, width: a * 2, height: L - a)]
        ctx.setFillColor(VPadView.fillOn.cgColor)
        for i in 0..<4 where dir[i] {
            ctx.addPath(UIBezierPath(roundedRect: arm[i], cornerRadius: rr).cgPath)
            ctx.fillPath()
        }
        ctx.setStrokeColor(VPadView.edge.cgColor)
        ctx.setLineWidth(2)
        ctx.addPath(h.cgPath)
        ctx.strokePath()
        let t = (L + a) / 2
        let ar = ["◀", "▲", "▶", "▼"]
        let pos = [CGPoint(x: x0 - t, y: y0), CGPoint(x: x0, y: y0 - t),
                   CGPoint(x: x0 + t, y: y0), CGPoint(x: x0, y: y0 + t)]
        let font = UIFont(name: "Georgia-Bold", size: a * 0.9)
            ?? UIFont.boldSystemFont(ofSize: a * 0.9)
        for i in 0..<4 {
            let attrs: [NSAttributedString.Key: Any] = [
                .font: font,
                .foregroundColor: dir[i] ? VPadView.textOn : VPadView.text,
            ]
            let s = (ar[i] as NSString).size(withAttributes: attrs)
            (ar[i] as NSString).draw(at: CGPoint(x: pos[i].x - s.width / 2, y: pos[i].y - s.height / 2),
                                     withAttributes: attrs)
        }
    }
    private func crossPath(_ x0: CGFloat, _ y0: CGFloat, _ a: CGFloat, _ L: CGFloat, _ rr: CGFloat) -> UIBezierPath {
        let pts = [CGPoint(x: -a, y: -L), CGPoint(x: a, y: -L), CGPoint(x: a, y: -a),
                   CGPoint(x: L, y: -a), CGPoint(x: L, y: a), CGPoint(x: a, y: a),
                   CGPoint(x: a, y: L), CGPoint(x: -a, y: L), CGPoint(x: -a, y: a),
                   CGPoint(x: -L, y: a), CGPoint(x: -L, y: -a), CGPoint(x: -a, y: -a)]
        let concave: Set<Int> = [2, 5, 8, 11]
        let path = UIBezierPath()
        for i in pts.indices {
            let p = pts[i]
            let prev = pts[(i + pts.count - 1) % pts.count]
            let next = pts[(i + 1) % pts.count]
            let r = concave.contains(i) ? 0 : rr
            func toward(_ q: CGPoint, _ d: CGFloat) -> CGPoint {
                let dx = q.x - p.x, dy = q.y - p.y
                let len = sqrt(dx * dx + dy * dy)
                return CGPoint(x: x0 + p.x + dx / len * d, y: y0 + p.y + dy / len * d)
            }
            let start = toward(prev, r), end = toward(next, r)
            if i == 0 { path.move(to: start) } else { path.addLine(to: start) }
            if r > 0 { path.addQuadCurve(to: end, controlPoint: CGPoint(x: x0 + p.x, y: y0 + p.y)) }
        }
        path.close()
        return path
    }
    private func drawStick(_ ctx: CGContext, _ i: Int, _ knobX: CGFloat, _ knobY: CGFloat, _ name: String) {
        let sx = cx[i], sy = cy[i], r = i == 0 ? rad[0] * 0.8 : rad[i]
        circle(ctx, sx, sy, r,
               fill: UIColor(red: 0x10 / 255, green: 0x06 / 255, blue: 0x06 / 255, alpha: 0x30 / 255),
               edge: UIColor(red: 0xD3 / 255, green: 0xB6 / 255, blue: 0x46 / 255, alpha: 0x80 / 255))
        let on = held[i] > 0
        circle(ctx, sx + knobX, sy + knobY, r * 0.48,
               fill: on ? VPadView.fillOn : VPadView.fill, edge: VPadView.edge)
        drawLabel(name, sx + knobX, sy + knobY, r * 0.32, on ? VPadView.textOn : VPadView.text)
    }
    private func drawButton(_ ctx: CGContext, _ i: Int) {
        let on = held[i] > 0 || lit[i]
        let name = litName[i] ?? labels[i]
        let fill = on ? VPadView.fillOn : VPadView.fill
        var ts: CGFloat
        if i < VPadView.firstPill {
            circle(ctx, cx[i], cy[i], rad[i], fill: fill, edge: VPadView.edge)
            ts = rad[i] * 0.95
        } else {
            let r = pill[i].height / 2
            let path = UIBezierPath(roundedRect: pill[i], cornerRadius: r)
            ctx.setFillColor(fill.cgColor)
            ctx.addPath(path.cgPath)
            ctx.fillPath()
            ctx.setStrokeColor(VPadView.edge.cgColor)
            ctx.setLineWidth(2)
            ctx.addPath(path.cgPath)
            ctx.strokePath()
            ts = pill[i].height * (name.count > 3 ? 0.42 : 0.55)
            /* keep long names inside the pill */
            let wpx = labelWidth(name, height: ts)
            let room = pill[i].width - pill[i].height * 0.5
            if wpx > room && wpx > 0 { ts *= room / wpx }
        }
        drawLabel(name, cx[i], cy[i], ts, on ? VPadView.textOn : VPadView.text)
    }
    private func drawEditor(_ ctx: CGContext) {
        layoutTools()
        let th: CGFloat = 15
        let head = sel < 0 ? "버튼을 눌러 고르고 끌어서 옮기세요"
            : VPadView.names[sel] + (hid[sel] ? " (숨김)" : "") + "   크기 \(Int((sc[sel] * 100).rounded()))%"
        drawLabel(head, bounds.width / 2, tool[0].minY - th * 1.6, th,
                  UIColor(red: 1, green: 0xE9 / 255, blue: 0x86 / 255, alpha: 1))
        drawLabel(upright ? "세로 화면 배치" : "가로 화면 배치",
                  bounds.width / 2, tool[0].maxY + th * 1.6, th * 0.85,
                  UIColor(white: 1, alpha: 0xC0 / 255))
        for t in 0..<5 {
            let off = sel < 0 && t < 3
            let fill = t == 4 ? UIColor(red: 0xF4 / 255, green: 0xCA / 255, blue: 0x60 / 255, alpha: 0xE0 / 255)
                : off ? UIColor(red: 0x10 / 255, green: 0x06 / 255, blue: 0x06 / 255, alpha: 0x80 / 255)
                : UIColor(red: 0x20 / 255, green: 0x10 / 255, blue: 0x10 / 255, alpha: 0xE0 / 255)
            let r = tool[t].height / 2
            let path = UIBezierPath(roundedRect: tool[t], cornerRadius: r)
            ctx.setFillColor(fill.cgColor)
            ctx.addPath(path.cgPath)
            ctx.fillPath()
            ctx.setStrokeColor(VPadView.edge.cgColor)
            ctx.setLineWidth(2)
            ctx.addPath(path.cgPath)
            ctx.strokePath()
            let s = t == 2 && sel >= 0 && hid[sel] ? "보이기" : VPadView.toolNames[t]
            drawLabel(s, tool[t].midX, tool[t].midY, tool[t].height * 0.45,
                      t == 4 ? VPadView.textOn
                          : off ? UIColor(red: 1, green: 0xE9 / 255, blue: 0x86 / 255, alpha: 0x80 / 255)
                          : VPadView.text)
        }
    }
}
