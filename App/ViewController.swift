import UIKit
import UniformTypeIdentifiers

/// Milestone 2 screen: GLView shows the game, AVAudioEngine plays the sound, and a
/// virtual pad (d-pad, confirm/cancel, camera, ESC) drives emu_pad_button.
/// Status/perf/log live in a slim overlay; the log is hidden until toggled.
final class ViewController: UIViewController, UIDocumentPickerDelegate {
    private let glView = GLView()
    private let statusLabel = UILabel()
    private let perfLabel = UILabel()
    private let logView = UITextView()
    private let importButton = UIButton(type: .system)
    private let startButton = UIButton(type: .system)
    private let logButton = UIButton(type: .system)
    private let audio = AudioOutput()
    private var timer: Timer?
    private var started = false

    private var documents: URL {
        FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
    }
    private var gamePath: String? {
        get { UserDefaults.standard.string(forKey: "gamePath") }
        set { UserDefaults.standard.set(newValue, forKey: "gamePath") }
    }

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = .black
        view.isMultipleTouchEnabled = true
        title = "악튜러스 iOS"

        glView.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(glView)
        NSLayoutConstraint.activate([
            glView.topAnchor.constraint(equalTo: view.topAnchor),
            glView.leadingAnchor.constraint(equalTo: view.leadingAnchor),
            glView.trailingAnchor.constraint(equalTo: view.trailingAnchor),
            glView.bottomAnchor.constraint(equalTo: view.bottomAnchor),
        ])

        buildTopBar()
        buildPad()
        refreshStatus()
        timer = Timer.scheduledTimer(withTimeInterval: 0.5, repeats: true) { [weak self] _ in self?.tick() }
    }

    // MARK: - Overlay

    private func buildTopBar() {
        statusLabel.numberOfLines = 2
        statusLabel.font = .preferredFont(forTextStyle: .footnote)
        statusLabel.textColor = .white
        perfLabel.font = .monospacedDigitSystemFont(ofSize: 13, weight: .semibold)
        perfLabel.textColor = .white
        perfLabel.text = "fps - · CPU -"

        importButton.setTitle("가져오기", for: .normal)
        importButton.addTarget(self, action: #selector(importGame), for: .touchUpInside)
        startButton.setTitle("시작", for: .normal)
        startButton.addTarget(self, action: #selector(startGame), for: .touchUpInside)
        logButton.setTitle("로그", for: .normal)
        logButton.addTarget(self, action: #selector(toggleLog), for: .touchUpInside)
        for b in [importButton, startButton, logButton] {
            b.setTitleColor(.white, for: .normal)
            b.setTitleColor(.gray, for: .disabled)
            b.backgroundColor = UIColor(white: 1, alpha: 0.18)
            b.layer.cornerRadius = 8
            b.contentEdgeInsets = UIEdgeInsets(top: 6, left: 10, bottom: 6, right: 10)
        }

        let labels = UIStackView(arrangedSubviews: [statusLabel, perfLabel])
        labels.axis = .vertical
        labels.spacing = 2
        let buttons = UIStackView(arrangedSubviews: [importButton, startButton, logButton])
        buttons.axis = .horizontal
        buttons.spacing = 8
        let bar = UIStackView(arrangedSubviews: [labels, buttons])
        bar.axis = .horizontal
        bar.spacing = 12
        bar.alignment = .center
        bar.backgroundColor = UIColor(white: 0, alpha: 0.45)
        bar.isLayoutMarginsRelativeArrangement = true
        bar.layoutMargins = UIEdgeInsets(top: 6, left: 12, bottom: 6, right: 12)
        bar.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(bar)

        logView.isEditable = false
        logView.font = .monospacedSystemFont(ofSize: 11, weight: .regular)
        logView.textColor = .white
        logView.backgroundColor = UIColor(white: 0, alpha: 0.6)
        logView.isHidden = true
        logView.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(logView)

        NSLayoutConstraint.activate([
            bar.topAnchor.constraint(equalTo: view.safeAreaLayoutGuide.topAnchor),
            bar.leadingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.leadingAnchor),
            bar.trailingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.trailingAnchor),
            logView.topAnchor.constraint(equalTo: bar.bottomAnchor, constant: 4),
            logView.leadingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.leadingAnchor, constant: 8),
            logView.trailingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.trailingAnchor, constant: -8),
            logView.heightAnchor.constraint(equalToConstant: 180),
        ])
    }

    @objc private func toggleLog() { logView.isHidden.toggle() }

    // MARK: - Virtual pad
    // Function numbers from api.h: PAD_UP 0, PAD_LEFT 1, PAD_RIGHT 2, PAD_DOWN 3,
    // PAD_OK 4, PAD_CANCEL 5, PAD_CAML 6, PAD_CAMR 7, PAD_ESC 12.

    private func padButton(_ title: String, _ function: Int32, size: CGFloat) -> UIButton {
        let b = UIButton(type: .custom)
        b.setTitle(title, for: .normal)
        b.setTitleColor(.white, for: .normal)
        b.titleLabel?.font = .systemFont(ofSize: size >= 60 ? 16 : 14, weight: .semibold)
        b.backgroundColor = UIColor(white: 1, alpha: 0.16)
        b.layer.cornerRadius = size / 2
        b.layer.borderColor = UIColor(white: 1, alpha: 0.35).cgColor
        b.layer.borderWidth = 1
        b.tag = Int(function)
        b.isMultipleTouchEnabled = true
        b.translatesAutoresizingMaskIntoConstraints = false
        b.widthAnchor.constraint(equalToConstant: size).isActive = true
        b.heightAnchor.constraint(equalToConstant: size).isActive = true
        b.addTarget(self, action: #selector(padDown(_:)), for: .touchDown)
        b.addTarget(self, action: #selector(padUp(_:)), for: [.touchUpInside, .touchUpOutside, .touchCancel])
        return b
    }
    @objc private func padDown(_ b: UIButton) {
        b.backgroundColor = UIColor(white: 1, alpha: 0.38)
        emu_pad_button(Int32(b.tag), 1)
    }
    @objc private func padUp(_ b: UIButton) {
        b.backgroundColor = UIColor(white: 1, alpha: 0.16)
        emu_pad_button(Int32(b.tag), 0)
    }

    private func buildPad() {
        // D-pad, bottom-left.
        let dpad = UIView()
        dpad.isMultipleTouchEnabled = true
        dpad.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(dpad)
        let up = padButton("↑", 0, size: 52)
        let left = padButton("←", 1, size: 52)
        let right = padButton("→", 2, size: 52)
        let down = padButton("↓", 3, size: 52)
        for b in [up, left, right, down] { dpad.addSubview(b) }
        NSLayoutConstraint.activate([
            dpad.widthAnchor.constraint(equalToConstant: 160),
            dpad.heightAnchor.constraint(equalToConstant: 160),
            dpad.leadingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.leadingAnchor, constant: 14),
            dpad.bottomAnchor.constraint(equalTo: view.safeAreaLayoutGuide.bottomAnchor, constant: -14),
            up.topAnchor.constraint(equalTo: dpad.topAnchor),
            up.centerXAnchor.constraint(equalTo: dpad.centerXAnchor),
            down.bottomAnchor.constraint(equalTo: dpad.bottomAnchor),
            down.centerXAnchor.constraint(equalTo: dpad.centerXAnchor),
            left.leadingAnchor.constraint(equalTo: dpad.leadingAnchor),
            left.centerYAnchor.constraint(equalTo: dpad.centerYAnchor),
            right.trailingAnchor.constraint(equalTo: dpad.trailingAnchor),
            right.centerYAnchor.constraint(equalTo: dpad.centerYAnchor),
        ])

        // Action cluster, bottom-right: confirm/cancel, camera above them.
        let ok = padButton("결정", 4, size: 68)
        let cancel = padButton("취소", 5, size: 60)
        let camL = padButton("◀", 6, size: 48)
        let camR = padButton("▶", 7, size: 48)
        let esc = padButton("ESC", 12, size: 48)
        for b in [ok, cancel, camL, camR, esc] { view.addSubview(b) }
        NSLayoutConstraint.activate([
            ok.trailingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.trailingAnchor, constant: -18),
            ok.bottomAnchor.constraint(equalTo: view.safeAreaLayoutGuide.bottomAnchor, constant: -26),
            cancel.trailingAnchor.constraint(equalTo: ok.leadingAnchor, constant: -14),
            cancel.bottomAnchor.constraint(equalTo: view.safeAreaLayoutGuide.bottomAnchor, constant: -14),
            camR.trailingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.trailingAnchor, constant: -18),
            camR.bottomAnchor.constraint(equalTo: ok.topAnchor, constant: -14),
            camL.trailingAnchor.constraint(equalTo: camR.leadingAnchor, constant: -12),
            camL.centerYAnchor.constraint(equalTo: camR.centerYAnchor),
            esc.trailingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.trailingAnchor, constant: -14),
            esc.topAnchor.constraint(equalTo: view.safeAreaLayoutGuide.topAnchor, constant: 64),
        ])
    }

    // MARK: - Game import / start

    private func refreshStatus() {
        if let p = gamePath, FileManager.default.fileExists(atPath: p) {
            statusLabel.text = "게임: \((p as NSString).lastPathComponent)"
            startButton.isEnabled = !started
        } else {
            statusLabel.text = "게임 파일이 없어. 폴더나 zip을 가져와줘."
            startButton.isEnabled = false
        }
    }

    @objc private func importGame() {
        let picker = UIDocumentPickerViewController(forOpeningContentTypes: [.zip, .folder], asCopy: true)
        picker.delegate = self
        picker.allowsMultipleSelection = false
        present(picker, animated: true)
    }

    func documentPicker(_ controller: UIDocumentPickerViewController, didPickDocumentsAt urls: [URL]) {
        guard let src = urls.first else { return }
        let dest = documents.appendingPathComponent("GameImport").appendingPathComponent(src.lastPathComponent)
        do {
            try FileManager.default.createDirectory(at: dest.deletingLastPathComponent(), withIntermediateDirectories: true)
            if FileManager.default.fileExists(atPath: dest.path) {
                try FileManager.default.removeItem(at: dest)
            }
            try FileManager.default.copyItem(at: src, to: dest)
            gamePath = dest.path
        } catch {
            statusLabel.text = "가져오기 실패: \(error.localizedDescription)"
        }
        refreshStatus()
    }

    @objc private func startGame() {
        guard let path = gamePath, !started else { return }
        started = true
        startButton.isEnabled = false
        importButton.isEnabled = false
        statusLabel.text = "초기화 중…"
        let saveDir = documents.appendingPathComponent("Save").path
        try? FileManager.default.createDirectory(atPath: saveDir, withIntermediateDirectories: true)
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            emu_set_game_size(640, 480)
            var err = [CChar](repeating: 0, count: 512)
            let ok = ios_emu_init(path, saveDir, &err, 512)
            DispatchQueue.main.async {
                guard let self else { return }
                if ok == 0 {
                    self.statusLabel.text = "초기화 실패: \(String(cString: err))"
                    self.started = false
                    self.importButton.isEnabled = true
                    self.refreshStatus()
                    return
                }
                self.statusLabel.text = "실행 중 · JIT \(ios_cpu_use_jit() != 0 ? "켜짐" : "꺼짐(인터프리터)")"
            }
            if ok == 0 { return }
            if emu_need_index() != 0 {
                DispatchQueue.main.async { self?.statusLabel.text = "첫 실행 색인 만드는 중…" }
                emu_build_index()
            }
            emu_start()
            DispatchQueue.main.async { self?.audio.start() }
        }
    }

    private func tick() {
        if started {
            var fps = 0.0, cpu = 0.0
            emu_perf(&fps, &cpu)
            var text = String(format: "fps %.1f · CPU %.0f%%", fps, cpu * 100)
            let progress = emu_index_progress()
            if progress >= 0 && progress < 100 { text += " · 색인 \(progress)%" }
            if emu_exited() != 0 { text += " · 종료됨" }
            perfLabel.text = text
        }
        if !logView.isHidden {
            var buf = [CChar](repeating: 0, count: 65536)
            let n = ios_log_copy(&buf, Int32(buf.count))
            if n > 0 {
                let text = String(cString: buf)
                if logView.text != text {
                    logView.text = text
                    logView.scrollRangeToVisible(NSRange(location: max(0, text.count - 1), length: 1))
                }
            }
        }
    }
}
