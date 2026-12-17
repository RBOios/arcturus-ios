import UIKit

/// Button assignment for a physical gamepad, mirroring the Android button
/// settings page: tap a function, then press the physical button for it.
final class GamepadSettingsViewController: UIViewController {
    /// Called after any assignment change, so the virtual pad's labels and
    /// lit state follow the mapping (Android spareLabels).
    var onChange: (() -> Void)?
    private let prefs = Prefs.shared
    private let manager = GamepadManager.shared
    private let statusLabel = UILabel()
    private let stack = UIStackView()
    private var capturing: Int?
    private var previousConnectionHandler: ((Bool) -> Void)?

    override func viewDidLoad() {
        super.viewDidLoad()
        title = "게임패드 버튼 설정"
        view.backgroundColor = .systemBackground

        let scroll = UIScrollView()
        scroll.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(scroll)
        stack.axis = .vertical
        stack.spacing = 4
        stack.translatesAutoresizingMaskIntoConstraints = false
        scroll.addSubview(stack)
        NSLayoutConstraint.activate([
            scroll.topAnchor.constraint(equalTo: view.safeAreaLayoutGuide.topAnchor),
            scroll.leadingAnchor.constraint(equalTo: view.leadingAnchor),
            scroll.trailingAnchor.constraint(equalTo: view.trailingAnchor),
            scroll.bottomAnchor.constraint(equalTo: view.bottomAnchor),
            stack.topAnchor.constraint(equalTo: scroll.topAnchor, constant: 16),
            stack.leadingAnchor.constraint(equalTo: scroll.leadingAnchor, constant: 20),
            stack.trailingAnchor.constraint(equalTo: scroll.trailingAnchor, constant: -20),
            stack.bottomAnchor.constraint(equalTo: scroll.bottomAnchor, constant: -24),
            stack.widthAnchor.constraint(equalTo: scroll.widthAnchor, constant: -40),
        ])
        previousConnectionHandler = manager.onConnectionChange
        manager.onConnectionChange = { [weak self] connected in
            self?.previousConnectionHandler?(connected)
            self?.rebuild()
        }
        rebuild()
    }

    override func viewWillDisappear(_ animated: Bool) {
        super.viewWillDisappear(animated)
        capturing = nil
        manager.onCapture = nil
        manager.onConnectionChange = previousConnectionHandler
    }

    private func rebuild() {
        for v in stack.arrangedSubviews { stack.removeArrangedSubview(v); v.removeFromSuperview() }

        statusLabel.font = .preferredFont(forTextStyle: .subheadline)
        statusLabel.textColor = .secondaryLabel
        statusLabel.numberOfLines = 2
        if capturing != nil {
            statusLabel.text = "버튼을 누르세요..."
        } else if manager.isConnected {
            statusLabel.text = "연결됨: \(manager.controllerName ?? "게임패드")"
        } else {
            statusLabel.text = "연결된 게임패드가 없어. 블루투스로 연결하면 여기에 표시돼."
        }
        stack.addArrangedSubview(statusLabel)

        let map = prefs.gamepadMap
        for (action, name) in PadAction.all {
            let assigned = GamepadManager.buttons
                .filter { map[$0.0] == action }
                .map { $0.1 }
                .joined(separator: ", ")
            stack.addArrangedSubview(row(name: name,
                                         value: assigned.isEmpty ? "-" : assigned,
                                         action: action))
        }

        let reset = UIButton(type: .system)
        reset.setTitle("기본값으로 되돌리기", for: .normal)
        reset.contentHorizontalAlignment = .left
        reset.addAction(UIAction { [weak self] _ in
            self?.prefs.gamepadMap = GamepadManager.defaultMap
            self?.onChange?()
            self?.rebuild()
        }, for: .touchUpInside)
        stack.addArrangedSubview(reset)
    }

    private func row(name: String, value: String, action: Int) -> UIView {
        let nameLabel = UILabel()
        nameLabel.text = name
        nameLabel.font = .preferredFont(forTextStyle: .body)
        nameLabel.numberOfLines = 2
        let valueLabel = UILabel()
        valueLabel.text = value
        valueLabel.font = .monospacedSystemFont(ofSize: 15, weight: .semibold)
        valueLabel.textAlignment = .right
        let s = UIStackView(arrangedSubviews: [nameLabel, valueLabel])
        s.axis = .horizontal
        s.spacing = 12
        s.alignment = .center
        s.isUserInteractionEnabled = true
        let tap = UITapGestureRecognizer(target: self, action: #selector(rowTapped(_:)))
        s.addGestureRecognizer(tap)
        s.tag = action
        let box = UIStackView(arrangedSubviews: [s])
        box.axis = .vertical
        box.isLayoutMarginsRelativeArrangement = true
        box.layoutMargins = UIEdgeInsets(top: 8, left: 0, bottom: 8, right: 0)
        return box
    }

    @objc private func rowTapped(_ gesture: UITapGestureRecognizer) {
        guard let action = gesture.view?.tag else { return }
        let name = PadAction.all.first { $0.0 == action }?.1 ?? ""
        let sheet = UIAlertController(title: name, message: nil, preferredStyle: .actionSheet)
        sheet.addAction(UIAlertAction(title: "버튼 지정", style: .default) { [weak self] _ in
            self?.beginCapture(action: action)
        })
        sheet.addAction(UIAlertAction(title: "지우기", style: .destructive) { [weak self] _ in
            guard let self else { return }
            var map = self.prefs.gamepadMap
            map = map.filter { $0.value != action }
            self.prefs.gamepadMap = map
            self.onChange?()
            self.rebuild()
        })
        sheet.addAction(UIAlertAction(title: "취소", style: .cancel))
        sheet.popoverPresentationController?.sourceView = gesture.view
        sheet.popoverPresentationController?.sourceRect = gesture.view?.bounds ?? .zero
        present(sheet, animated: true)
    }

    private func beginCapture(action: Int) {
        capturing = action
        rebuild()
        manager.onCapture = { [weak self] buttonId in
            guard let self else { return }
            var map = self.prefs.gamepadMap
            map[buttonId] = action
            self.prefs.gamepadMap = map
            self.onChange?()
            self.capturing = nil
            self.rebuild()
        }
    }
}
