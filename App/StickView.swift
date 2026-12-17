import UIKit

/// Analog stick: the knob follows the finger up to the rim, with a small dead zone.
/// Reports -1...1 on both axes (down is +y, as the Android pad sends it).
final class StickView: UIView {
    var onChange: ((Float, Float) -> Void)?
    var deadZone: CGFloat = 0.15
    private let label: String
    private var knob = CGPoint.zero        // offset from centre, in points
    private var activeTouch: UITouch?

    init(label: String) {
        self.label = label
        super.init(frame: .zero)
        backgroundColor = .clear
        isMultipleTouchEnabled = true
        // Frame layout (set by the view controller), no constraints.
    }
    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }

    /// Only the disc itself takes touches, so the corners let touches fall through
    /// to the game (touch mouse) or neighbouring buttons.
    override func point(inside point: CGPoint, with event: UIEvent?) -> Bool {
        let c = CGPoint(x: bounds.midX, y: bounds.midY)
        let r = min(bounds.width, bounds.height) / 2 * 1.2
        let dx = point.x - c.x, dy = point.y - c.y
        return dx * dx + dy * dy <= r * r
    }

    private var radius: CGFloat { min(bounds.width, bounds.height) / 2 }

    private func update(with touch: UITouch) {
        let p = touch.location(in: self)
        var dx = p.x - bounds.midX, dy = p.y - bounds.midY
        let r = radius * 0.92
        let d = sqrt(dx * dx + dy * dy)
        if d > r { dx *= r / d; dy *= r / d }
        knob = CGPoint(x: dx, y: dy)
        var nx = dx / r, ny = dy / r
        if sqrt(nx * nx + ny * ny) < deadZone { nx = 0; ny = 0 }
        onChange?(Float(nx), Float(ny))
        setNeedsDisplay()
    }

    private func release() {
        activeTouch = nil
        knob = .zero
        onChange?(0, 0)
        setNeedsDisplay()
    }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        guard activeTouch == nil, let t = touches.first else { return }
        activeTouch = t
        update(with: t)
    }
    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
        guard let t = activeTouch, touches.contains(t) else { return }
        update(with: t)
    }
    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        if let t = activeTouch, touches.contains(t) { release() }
    }
    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) {
        if let t = activeTouch, touches.contains(t) { release() }
    }

    override func draw(_ rect: CGRect) {
        guard let ctx = UIGraphicsGetCurrentContext() else { return }
        let c = CGPoint(x: bounds.midX, y: bounds.midY)
        let r = radius * 0.92
        let on = activeTouch != nil
        ctx.setFillColor(UIColor(white: 1, alpha: 0.10).cgColor)
        ctx.setStrokeColor(UIColor(white: 1, alpha: 0.35).cgColor)
        ctx.setLineWidth(1)
        ctx.fillEllipse(in: CGRect(x: c.x - r, y: c.y - r, width: r * 2, height: r * 2))
        ctx.strokeEllipse(in: CGRect(x: c.x - r, y: c.y - r, width: r * 2, height: r * 2))
        let kr = r * 0.48
        let kc = CGPoint(x: c.x + knob.x, y: c.y + knob.y)
        ctx.setFillColor(UIColor(white: 1, alpha: on ? 0.38 : 0.16).cgColor)
        ctx.fillEllipse(in: CGRect(x: kc.x - kr, y: kc.y - kr, width: kr * 2, height: kr * 2))
        ctx.strokeEllipse(in: CGRect(x: kc.x - kr, y: kc.y - kr, width: kr * 2, height: kr * 2))
        let attrs: [NSAttributedString.Key: Any] = [
            .font: UIFont.systemFont(ofSize: max(11, r * 0.32), weight: .semibold),
            .foregroundColor: UIColor.white,
        ]
        let size = (label as NSString).size(withAttributes: attrs)
        (label as NSString).draw(at: CGPoint(x: kc.x - size.width / 2, y: kc.y - size.height / 2),
                                 withAttributes: attrs)
    }
}

/// Full-screen container for the pad that lets touches through wherever no
/// control sits, so the game below still receives them as mouse input.
final class PassthroughView: UIView {
    override func hitTest(_ point: CGPoint, with event: UIEvent?) -> UIView? {
        let hit = super.hitTest(point, with: event)
        return hit === self ? nil : hit
    }
}
