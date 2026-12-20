import UIKit

/// First-run screen, ported from the Android MainActivity permission page
/// (RetroMenu): black background, the game's cream window sheets on a
/// 640x480 canvas scaled like the game picture (4:3, centred), olive list
/// panel, red choice, the game's lettering (bundled NeoDunggeunmo until the
/// game glyphs are imported, exactly as on Android). Shown only when there
/// is no imported game to auto-start; the one choice opens the document
/// picker. A/B come from the pad (ViewController routes them here), and the
/// choice row itself is tappable.
final class FirstRunView: UIView {
    var onImport: (() -> Void)?

    /* RetroMenu constants: canvas, colours, metrics */
    private static let canvasW: CGFloat = 640, canvasH: CGFloat = 480
    private static let row: CGFloat = 20, bar: CGFloat = 36, gap: CGFloat = 4, pad: CGFloat = 12
    private static let pageWidth: CGFloat = 520          // MainActivity page width
    private static let rows = 2                          // 안내 문구 + 불러오기

    private static func rgb(_ v: Int) -> UIColor {
        UIColor(red: CGFloat((v >> 16) & 0xff) / 255,
                green: CGFloat((v >> 8) & 0xff) / 255,
                blue: CGFloat(v & 0xff) / 255, alpha: 1)
    }
    private static let cLine = rgb(0x000008), cDark = rgb(0x84734a), cSoft = rgb(0xf7efa5)
    private static let cTan = rgb(0xefde94), cPaper = rgb(0xffffbd), cShine = rgb(0xffffe7)
    private static let cPanel = rgb(0xb5ad6b), cPanelEdge = rgb(0x9a9256), cPill = rgb(0x8c8448)
    private static let cTitle = rgb(0x8c6420), cDisabled = rgb(0x494222), cChoice = rgb(0x850d08)

    /* the four 13x13 corners, as they are on the game's screen (RetroMenu) */
    private static let corner: [[String]] = [
        ["..........000", ".......000chh", ".....00dncccc", "....0dccccntt", "...0tcccnttnc", "..0dcccttcccc", "..0ccctnccccc", ".0dcctncccccc", ".0ncntccccccc", ".0cctcccccccc", "0dcntcccccccc", "0tctncccccccc", "0tctccccccccc"],
        ["000..........", "hhc000.......", "ccccnd00.....", "ttnccccd0....", "cnttnccct0...", "ccccttcccd0..", "cccccntccc0..", "ccccccntccd0.", "ccccccctncn0.", "cccccccctcc0.", "cccccccctncd0", "ccccccccntct0", "ccccccccctct0"],
        ["0hctccccccccc", "0tctncccccccc", "0dcntcccccccc", ".0cctcccccccc", ".0ncntccccccc", ".0dcctncccccc", "..0ncctnccccc", "..0dcccttcccc", "...0tcccnttnc", "....0dncccntt", ".....00dncccc", ".......000ddd", "..........000"],
        ["ccccccccctct0", "ccccccccntct0", "cccccccctncd0", "cccccccctcc0.", "ccccccctncn0.", "ccccccntccd0.", "cccccntccc0..", "ccccttcccd0..", "cnttnccct0...", "ttnccccd0....", "ccccnd00.....", "ddd000.......", "000.........."],
    ]
    private static func cornerColour(_ c: Character) -> UIColor {
        switch c {
        case "0": return cLine
        case "d": return cDark
        case "n": return cSoft
        case "t": return cTan
        case "h": return cShine
        default: return cPaper
        }
    }

    override init(frame: CGRect) {
        super.init(frame: frame)
        backgroundColor = .black
        isOpaque = true
        isAccessibilityElement = true
        accessibilityLabel = "원본 게임을 불러옵니다. 불러오기"
        accessibilityTraits = .button
    }
    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }

    override func accessibilityActivate() -> Bool {
        onImport?()
        return true
    }

    func reloadFont() { setNeedsDisplay() }

    /* ---------------- geometry (RetroMenu.drawPage) ---------------- */

    private var listHeight: CGFloat { CGFloat(FirstRunView.rows) * FirstRunView.row + 2 * FirstRunView.pad + 8 }
    private var pageHeight: CGFloat { FirstRunView.bar + FirstRunView.gap + listHeight + FirstRunView.gap + FirstRunView.bar }
    /// Page origin in canvas coordinates.
    private var pageOrigin: CGPoint {
        CGPoint(x: (FirstRunView.canvasW - FirstRunView.pageWidth) / 2,
                y: (FirstRunView.canvasH - pageHeight) / 2)
    }
    /// The red choice row (pill) in canvas coordinates.
    private var choiceRect: CGRect {
        let o = pageOrigin
        let ly = o.y + FirstRunView.bar + FirstRunView.gap
        let cy = ly + FirstRunView.pad + 4
        return CGRect(x: o.x + FirstRunView.pad + 4, y: cy + FirstRunView.row,
                      width: FirstRunView.pageWidth - 2 * FirstRunView.pad - 8,
                      height: FirstRunView.row)
    }
    /// Canvas transform: 4:3 picture centred in the view (RetroMenu.onDraw).
    private var canvasTransform: (scale: CGFloat, origin: CGPoint) {
        let s = min(bounds.width / FirstRunView.canvasW, bounds.height / FirstRunView.canvasH)
        return (s, CGPoint(x: (bounds.width - FirstRunView.canvasW * s) / 2,
                           y: (bounds.height - FirstRunView.canvasH * s) / 2))
    }

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        guard let t = touches.first else { return }
        let p = t.location(in: self)
        let (s, o) = canvasTransform
        guard s > 0 else { return }
        let c = CGPoint(x: (p.x - o.x) / s, y: (p.y - o.y) / s)
        if choiceRect.insetBy(dx: -4, dy: -6).contains(c) { onImport?() }
    }

    /* ---------------- drawing ---------------- */

    override func draw(_ rect: CGRect) {
        guard let ctx = UIGraphicsGetCurrentContext() else { return }
        ctx.setFillColor(UIColor.black.cgColor)
        ctx.fill(bounds)
        let (s, o) = canvasTransform
        guard s > 0 else { return }
        ctx.saveGState()
        ctx.translateBy(x: o.x, y: o.y)
        ctx.scaleBy(x: s, y: s)
        // Pixel-crisp edges like the Android bitmap (no smoothing).
        ctx.setShouldAntialias(false)
        ctx.interpolationQuality = .none

        let w = FirstRunView.pageWidth, lh = listHeight
        let x = pageOrigin.x, y = pageOrigin.y, ly = y + FirstRunView.bar + FirstRunView.gap
        window(ctx, x, y, w, FirstRunView.bar)
        window(ctx, x, ly, w, lh)
        window(ctx, x, ly + lh + FirstRunView.gap, w, FirstRunView.bar)

        let title = "악튜러스"
        text(title, x + (w - textWidth(title)) / 2, y + 9, FirstRunView.cTitle)

        panel(ctx, x + FirstRunView.pad, ly + FirstRunView.pad,
              w - 2 * FirstRunView.pad, lh - 2 * FirstRunView.pad)
        let cx = x + FirstRunView.pad + 12, cy = ly + FirstRunView.pad + 4
        text("원본 게임을 불러옵니다", cx, cy + 1, FirstRunView.cDisabled)
        pill(ctx, choiceRect)
        text("불러오기", cx, cy + FirstRunView.row + 1, FirstRunView.cChoice)

        text("A 결정   B 종료", cx, ly + lh + FirstRunView.gap + 9, FirstRunView.cTitle)
        ctx.restoreGState()
    }

    private func fill(_ ctx: CGContext, _ x: CGFloat, _ y: CGFloat,
                      _ w: CGFloat, _ h: CGFloat, _ c: UIColor) {
        guard w > 0, h > 0 else { return }
        ctx.setFillColor(c.cgColor)
        ctx.fill(CGRect(x: x, y: y, width: w, height: h))
    }

    /// The game's window: black outline, light edge, tan line around cream
    /// paper, with the 13x13 pixel corners (RetroMenu.window).
    private func window(_ ctx: CGContext, _ x: CGFloat, _ y: CGFloat,
                        _ w: CGFloat, _ h: CGFloat) {
        fill(ctx, x + 13, y, w - 26, h, FirstRunView.cPaper)
        fill(ctx, x, y + 13, w, h - 26, FirstRunView.cPaper)
        let t = [FirstRunView.cLine, FirstRunView.cShine, FirstRunView.cPaper, FirstRunView.cTan]
        let r = [FirstRunView.cLine, FirstRunView.cTan, FirstRunView.cPaper, FirstRunView.cTan]
        let b = [FirstRunView.cLine, FirstRunView.cDark, FirstRunView.cPaper, FirstRunView.cTan]
        for i in 0..<4 {
            let f = CGFloat(i)
            fill(ctx, x + 13, y + f, w - 26, 1, t[i])
            fill(ctx, x + 13, y + h - 1 - f, w - 26, 1, b[i])
            fill(ctx, x + f, y + 13, 1, h - 26, t[i])
            fill(ctx, x + w - 1 - f, y + 13, 1, h - 26, r[i])
        }
        for c in 0..<4 {
            for yy in 0..<13 {
                let line = Array(FirstRunView.corner[c][yy])
                for xx in 0..<13 where line[xx] != "." {
                    fill(ctx, (c & 1) == 0 ? x + CGFloat(xx) : x + w - 13 + CGFloat(xx),
                         c < 2 ? y + CGFloat(yy) : y + h - 13 + CGFloat(yy),
                         1, 1, FirstRunView.cornerColour(line[xx]))
                }
            }
        }
    }

    private func panel(_ ctx: CGContext, _ x: CGFloat, _ y: CGFloat,
                       _ w: CGFloat, _ h: CGFloat) {
        fill(ctx, x, y, w, h, FirstRunView.cPanelEdge)
        fill(ctx, x + 1, y + 1, w - 2, h - 2, FirstRunView.cPanel)
    }

    /// The long oval the game draws around the chosen line (RetroMenu.pill).
    private func pill(_ ctx: CGContext, _ rect: CGRect) {
        let insets: [CGFloat] = [5, 3, 2, 1, 1]
        let h = Int(rect.height)
        for i in 0..<h {
            let e = min(i, h - 1 - i)
            let k = e < insets.count ? insets[e] : 0
            if e == 0 {
                fill(ctx, rect.minX + k, rect.minY + CGFloat(i), rect.width - 2 * k, 1, FirstRunView.cPill)
                continue
            }
            var seg = max(1, insets[min(e - 1, insets.count - 1)] - k)
            if e > insets.count { seg = 1 }
            fill(ctx, rect.minX + k, rect.minY + CGFloat(i), seg, 1, FirstRunView.cPill)
            fill(ctx, rect.minX + rect.width - k - seg, rect.minY + CGFloat(i), seg, 1, FirstRunView.cPill)
        }
    }

    /* Text in the game's 18px lettering; the bundled pixel font at 16px
       until the glyphs are imported (Android Font). (x, y) is the top-left
       of the 18px box, as in RetroMenu.text. */
    private func textWidth(_ s: String) -> CGFloat {
        if GameFont.shared.hasGameGlyphs, GameFont.shared.userFontName == nil {
            return GameFont.shared.textWidth(s, height: 18)
        }
        return (s as NSString).size(withAttributes: [.font: GameFont.shared.uiFont(size: 16)]).width
    }
    private func text(_ s: String, _ x: CGFloat, _ y: CGFloat, _ color: UIColor) {
        if let img = GameFont.shared.nameImage(s, height: 18, color: color) {
            img.draw(at: CGPoint(x: x, y: y))
            return
        }
        let font = GameFont.shared.uiFont(size: 16)
        (s as NSString).draw(at: CGPoint(x: x, y: y - 1),
                             withAttributes: [.font: font, .foregroundColor: color])
    }
}
