import UIKit
import UniformTypeIdentifiers

/// Milestone 1 screen: import the game (zip or folder), start the core headless,
/// and watch fps / CPU% / log to judge interpreter speed on this device.
/// Graphics, audio and the virtual pad come in later milestones.
final class ViewController: UIViewController, UIDocumentPickerDelegate {
    private let statusLabel = UILabel()
    private let perfLabel = UILabel()
    private let logView = UITextView()
    private let importButton = UIButton(type: .system)
    private let startButton = UIButton(type: .system)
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
        view.backgroundColor = .systemBackground
        title = "악튜러스 iOS (M1)"

        statusLabel.numberOfLines = 0
        statusLabel.font = .preferredFont(forTextStyle: .subheadline)
        perfLabel.font = .monospacedDigitSystemFont(ofSize: 15, weight: .semibold)
        perfLabel.text = "fps - · CPU -"
        logView.isEditable = false
        logView.font = .monospacedSystemFont(ofSize: 11, weight: .regular)
        logView.backgroundColor = .secondarySystemBackground

        importButton.setTitle("게임 파일 가져오기 (zip/폴더)", for: .normal)
        importButton.addTarget(self, action: #selector(importGame), for: .touchUpInside)
        startButton.setTitle("시작", for: .normal)
        startButton.addTarget(self, action: #selector(startGame), for: .touchUpInside)

        let padRow = UIStackView(arrangedSubviews: [
            padButton("↑", 0), padButton("↓", 3), padButton("A 결정", 4), padButton("B 취소", 5),
        ])
        padRow.axis = .horizontal
        padRow.distribution = .fillEqually
        padRow.spacing = 8

        let stack = UIStackView(arrangedSubviews: [statusLabel, importButton, startButton, perfLabel, padRow, logView])
        stack.axis = .vertical
        stack.spacing = 12
        stack.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(stack)
        NSLayoutConstraint.activate([
            stack.topAnchor.constraint(equalTo: view.safeAreaLayoutGuide.topAnchor, constant: 16),
            stack.leadingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.leadingAnchor, constant: 16),
            stack.trailingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.trailingAnchor, constant: -16),
            stack.bottomAnchor.constraint(equalTo: view.safeAreaLayoutGuide.bottomAnchor, constant: -16),
            logView.heightAnchor.constraint(greaterThanOrEqualToConstant: 220),
        ])

        refreshStatus()
        timer = Timer.scheduledTimer(withTimeInterval: 0.5, repeats: true) { [weak self] _ in self?.tick() }
    }

    private func padButton(_ title: String, _ function: Int32) -> UIButton {
        let b = UIButton(type: .system)
        b.setTitle(title, for: .normal)
        b.tag = Int(function)
        b.addTarget(self, action: #selector(padDown(_:)), for: .touchDown)
        b.addTarget(self, action: #selector(padUp(_:)), for: [.touchUpInside, .touchUpOutside, .touchCancel])
        return b
    }
    @objc private func padDown(_ b: UIButton) { emu_pad_button(Int32(b.tag), 1) }
    @objc private func padUp(_ b: UIButton) { emu_pad_button(Int32(b.tag), 0) }

    private func refreshStatus() {
        if let p = gamePath, FileManager.default.fileExists(atPath: p) {
            statusLabel.text = "게임: \((p as NSString).lastPathComponent)\n시작을 누르면 헤드리스로 실행되고 fps/CPU가 표시돼."
            startButton.isEnabled = !started
        } else {
            statusLabel.text = "게임 파일이 없어. Arcturus_Win_261208 폴더나 그 zip을 가져와줘.\n파일 앱에서 이 앱의 Documents에 넣어도 돼."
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
            // Milestone 1: pull and discard audio so playback sync in the core keeps moving.
            // Replaced by AVAudioEngine output in a later milestone.
            DispatchQueue.global(qos: .userInitiated).async {
                var buf = [Int16](repeating: 0, count: 4410 * 2)
                while true {
                    emu_audio_render(&buf, 4410)
                    Thread.sleep(forTimeInterval: 0.1)
                }
            }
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
