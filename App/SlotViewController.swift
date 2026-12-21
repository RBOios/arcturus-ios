import UIKit

/// Save-state slots 1...10 with thumbnails (emu_state_peek_thumb), like the
/// Android slot page. Tapping a row selects it as the quick slot; the buttons
/// save to / load from that slot directly.
final class SlotViewController: UIViewController {
    var slotFile: ((Int) -> URL)?
    var onSelect: ((Int) -> Void)?
    var onSave: ((Int) -> Void)?
    var onLoad: ((Int) -> Void)?
    private let prefs = Prefs.shared
    private var rows: [Int: (thumb: UIImageView, detail: UILabel, load: UIButton)] = [:]

    override func viewDidLoad() {
        super.viewDidLoad()
        title = "저장 슬롯"
        view.backgroundColor = .systemBackground
        navigationItem.rightBarButtonItem = UIBarButtonItem(
            barButtonSystemItem: .done, target: self, action: #selector(close))

        let scroll = UIScrollView()
        scroll.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(scroll)
        let stack = UIStackView()
        stack.axis = .vertical
        stack.spacing = 10
        stack.translatesAutoresizingMaskIntoConstraints = false
        scroll.addSubview(stack)
        NSLayoutConstraint.activate([
            scroll.topAnchor.constraint(equalTo: view.safeAreaLayoutGuide.topAnchor),
            scroll.leadingAnchor.constraint(equalTo: view.leadingAnchor),
            scroll.trailingAnchor.constraint(equalTo: view.trailingAnchor),
            scroll.bottomAnchor.constraint(equalTo: view.bottomAnchor),
            stack.topAnchor.constraint(equalTo: scroll.topAnchor, constant: 14),
            stack.leadingAnchor.constraint(equalTo: scroll.leadingAnchor, constant: 16),
            stack.trailingAnchor.constraint(equalTo: scroll.trailingAnchor, constant: -16),
            stack.bottomAnchor.constraint(equalTo: scroll.bottomAnchor, constant: -20),
            stack.widthAnchor.constraint(equalTo: scroll.widthAnchor, constant: -32),
        ])
        for slot in 1...10 { stack.addArrangedSubview(makeRow(slot)) }
        refresh()
    }

    @objc private func close() { dismiss(animated: true) }

    private func makeRow(_ slot: Int) -> UIView {
        let thumb = UIImageView()
        thumb.backgroundColor = .black
        thumb.contentMode = .scaleAspectFill
        thumb.clipsToBounds = true
        thumb.layer.cornerRadius = 6
        thumb.translatesAutoresizingMaskIntoConstraints = false
        thumb.widthAnchor.constraint(equalToConstant: 96).isActive = true
        thumb.heightAnchor.constraint(equalToConstant: 72).isActive = true

        let title = UILabel()
        title.text = "슬롯 \(slot)"
        title.font = .preferredFont(forTextStyle: .headline)
        title.adjustsFontForContentSizeCategory = true  // 메뉴 글씨 크기 (1.3.14)
        let detail = UILabel()
        detail.font = .preferredFont(forTextStyle: .subheadline)
        detail.adjustsFontForContentSizeCategory = true  // 메뉴 글씨 크기 (1.3.14)
        detail.textColor = .secondaryLabel
        let labels = UIStackView(arrangedSubviews: [title, detail])
        labels.axis = .vertical
        labels.spacing = 2

        let save = UIButton(type: .system)
        save.setTitle("저장", for: .normal)
        save.tag = slot
        save.addTarget(self, action: #selector(saveTapped(_:)), for: .touchUpInside)
        let load = UIButton(type: .system)
        load.setTitle("불러오기", for: .normal)
        load.tag = slot
        load.addTarget(self, action: #selector(loadTapped(_:)), for: .touchUpInside)
        let buttons = UIStackView(arrangedSubviews: [save, load])
        buttons.axis = .vertical
        buttons.spacing = 4
        buttons.alignment = .trailing

        let row = UIStackView(arrangedSubviews: [thumb, labels, buttons])
        row.axis = .horizontal
        row.spacing = 12
        row.alignment = .center
        row.isUserInteractionEnabled = true
        row.tag = slot
        let tap = UITapGestureRecognizer(target: self, action: #selector(rowTapped(_:)))
        tap.cancelsTouchesInView = false   // the save/load buttons must still get their touches
        row.addGestureRecognizer(tap)
        rows[slot] = (thumb, detail, load)
        return row
    }

    @objc private func rowTapped(_ g: UITapGestureRecognizer) {
        guard let slot = g.view?.tag else { return }
        onSelect?(slot)
        refresh()
    }
    @objc private func saveTapped(_ b: UIButton) {
        onSelect?(b.tag)
        onSave?(b.tag)
        // The save runs on a background queue; refresh shortly after for the new date/thumb.
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.8) { [weak self] in self?.refresh() }
    }
    @objc private func loadTapped(_ b: UIButton) {
        onSelect?(b.tag)
        onLoad?(b.tag)
        dismiss(animated: true)
    }

    private func refresh() {
        let fmt = DateFormatter()
        fmt.dateFormat = "MM/dd HH:mm"
        for slot in 1...10 {
            guard let row = rows[slot], let url = slotFile?(slot) else { continue }
            let attrs = try? FileManager.default.attributesOfItem(atPath: url.path)
            let date = attrs?[.modificationDate] as? Date
            let current = slot == prefs.slot ? "● 현재 슬롯 · " : ""
            row.detail.text = current + (date.map { fmt.string(from: $0) } ?? "비어 있음")
            row.load.isEnabled = date != nil
            if date != nil {
                let path = url.path
                DispatchQueue.global(qos: .userInitiated).async { [weak self] in
                    var pix = [UInt32](repeating: 0, count: 640 * 480)
                    guard emu_state_peek_thumb(path, &pix) != 0 else { return }
                    // Thumbnail pixels are RGBA in memory (see gfx_snapshot).
                    var bytes = [UInt8](repeating: 0, count: 640 * 480 * 4)
                    pix.withUnsafeBytes { src in bytes = [UInt8](src) }
                    guard let provider = CGDataProvider(data: Data(bytes) as CFData),
                          let cg = CGImage(width: 640, height: 480, bitsPerComponent: 8, bitsPerPixel: 32,
                                           bytesPerRow: 640 * 4, space: CGColorSpaceCreateDeviceRGB(),
                                           bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.premultipliedLast.rawValue),
                                           provider: provider, decode: nil, shouldInterpolate: true,
                                           intent: .defaultIntent) else { return }
                    let image = UIImage(cgImage: cg)
                    DispatchQueue.main.async { self?.rows[slot]?.thumb.image = image }
                }
            } else {
                row.thumb.image = nil
            }
        }
    }
}
