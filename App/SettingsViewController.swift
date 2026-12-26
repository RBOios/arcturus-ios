import UIKit
import UniformTypeIdentifiers

/// Settings sheet mirroring the Android settings page (the parts that apply on iOS).
/// Every change writes Prefs and calls onChange so the game screen applies it live;
/// game resolution is the exception: the core reads it once at init.
final class SettingsViewController: UIViewController, UIDocumentPickerDelegate {
    var onChange: (() -> Void)?
    /// Opens the virtual-pad layout editor on the game screen.
    var onEditPad: (() -> Void)?
    /// Index into Prefs.gameResolutions of the running game, if any:
    /// changing away from it restarts and drops the auto-resume state,
    /// which is confirmed first (Android 1.3.2).
    var runningGameRes: Int?
    /// Confirmed resolution change: restart into the new size.
    var onApplyResolution: (() -> Void)?
    private let prefs = Prefs.shared
    private var valueLabels: [String: UILabel] = [:]
    private var speechAvoidRow: UIView?

    private func updateSpeechAvoidRow() {
        speechAvoidRow?.isHidden = prefs.textSize(speech: true) != 100
    }

    override func viewDidLoad() {
        super.viewDidLoad()
        title = "설정"
        view.backgroundColor = .systemBackground
        navigationItem.rightBarButtonItem = UIBarButtonItem(
            barButtonSystemItem: .done, target: self, action: #selector(close))

        let scroll = UIScrollView()
        scroll.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(scroll)
        let stack = UIStackView()
        stack.axis = .vertical
        stack.spacing = 18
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

        // 화면
        stack.addArrangedSubview(header("화면"))
        stack.addArrangedSubview(segmentedRow("게임 해상도 (다시 시작 필요)",
            items: ["640", "800", "1024", "1280HD", "1280"], selected: prefs.gameRes) { [weak self] i, seg in
            guard let self else { return }
            guard let running = self.runningGameRes, i != running else {
                self.prefs.gameRes = i; self.changed(); return
            }
            let alert = UIAlertController(
                title: "해상도를 바꾸고 다시 시작할까요?",
                message: "저장하지 않은 진행과 자동 이어하기가 사라집니다.\n빠른 저장 슬롯과 게임 내 저장은 유지됩니다.",
                preferredStyle: .alert)
            alert.addAction(UIAlertAction(title: "취소", style: .cancel) { [weak self] _ in
                seg.selectedSegmentIndex = self?.prefs.gameRes ?? running
            })
            alert.addAction(UIAlertAction(title: "자동 이어하기를 지우고 다시 시작", style: .destructive) { [weak self] _ in
                guard let self else { return }
                self.prefs.gameRes = i
                self.changed()
                self.onApplyResolution?()
            })
            self.present(alert, animated: true)
        })
        stack.addArrangedSubview(segmentedRow("그래픽 선명도",
            items: ["1배", "2배", "3배", "4배"], selected: prefs.scale - 1) { [weak self] i, _ in
            self?.prefs.scale = i + 1; self?.changed()
        })
        stack.addArrangedSubview(segmentedRow("화면 비율",
            items: ["비율 유지", "정수배", "늘리기"], selected: prefs.aspect) { [weak self] i, _ in
            self?.prefs.aspect = i; self?.changed()
        })
        stack.addArrangedSubview(segmentedRow("화면 필터",
            items: ["선명하게", "부드럽게"], selected: prefs.filter) { [weak self] i, _ in
            self?.prefs.filter = i; self?.changed()
        })
        stack.addArrangedSubview(segmentedRow("화면 위치",
            items: ["가운데", "위쪽에 붙이기"], selected: prefs.place) { [weak self] i, _ in
            self?.prefs.place = i; self?.changed()
        })
        stack.addArrangedSubview(segmentedRow("화면 방향",
            items: ["자동", "가로 고정", "세로 고정"], selected: prefs.orientation) { [weak self] i, _ in
            self?.prefs.orientation = i; self?.changed()
        })
        // Android 1.3.14 text sizes. The dialogue size goes to the core
        // with the pad bounds (ViewController.refreshSpeechSize); the
        // menu size rescales this sheet and the other menu sheets live
        // through the content-size category (applyMenuTextSize there).
        stack.addArrangedSubview(segmentedRow("대사 글씨 크기",
            items: Prefs.textPercent.map { "\($0)%" }, selected: prefs.textIndex(speech: true)) { [weak self] i, _ in
            guard let self else { return }
            self.prefs.setTextIndex(speech: true, i)
            self.updateSpeechAvoidRow()
            self.changed()
        })
        // 1.3.28: the dialogue-box choice exists only at 100% (above
        // that the enlarged dialogue always avoids the buttons), so the
        // row hides and returns as the size above crosses 100%.
        speechAvoidRow = segmentedRow("대사창",
            items: ["게임 원래 대사창", "버튼을 피해 다시 그리기"],
            selected: prefs.speechAvoid ? 1 : 0) { [weak self] i, _ in
            self?.prefs.speechAvoid = i == 1; self?.changed()
        }
        if let speechAvoidRow { stack.addArrangedSubview(speechAvoidRow) }
        updateSpeechAvoidRow()
        stack.addArrangedSubview(segmentedRow("메뉴 글씨 크기",
            items: Prefs.textPercent.map { "\($0)%" }, selected: prefs.textIndex(speech: false)) { [weak self] i, _ in
            self?.prefs.setTextIndex(speech: false, i); self?.changed()
        })

        // 게임
        stack.addArrangedSubview(header("게임"))
        stack.addArrangedSubview(switchRow("미니맵", on: prefs.minimap) { [weak self] on in
            self?.prefs.minimap = on; self?.changed()
        })
        stack.addArrangedSubview(segmentedRow("미니맵 방향",
            items: ["북쪽 고정", "시점 따라 회전"], selected: prefs.minimapRotate) { [weak self] i, _ in
            self?.prefs.minimapRotate = i; self?.changed()
        })
        stack.addArrangedSubview(segmentedRow("미니맵 배율",
            items: ["가까이", "보통", "넓게"], selected: prefs.minimapZoom) { [weak self] i, _ in
            self?.prefs.minimapZoom = i; self?.changed()
        })
        stack.addArrangedSubview(segmentedRow("NPC 대화 거리",
            items: ["원작 그대로", "넓게", "아주 넓게"], selected: prefs.talkRange) { [weak self] i, _ in
            self?.prefs.talkRange = i; self?.changed()
        })
        stack.addArrangedSubview(segmentedRow("배속 배율",
            items: ["2배", "3배", "4배", "6배", "8배"],
            selected: [2, 3, 4, 6, 8].firstIndex(of: prefs.ffSpeed) ?? 1) { [weak self] i, _ in
            self?.prefs.ffSpeed = [2, 3, 4, 6, 8][i]; self?.changed()
        })
        stack.addArrangedSubview(segmentedRow("배속 방식",
            items: ["누르는 동안만", "누르면 고정"], selected: prefs.ffMode) { [weak self] i, _ in
            self?.prefs.ffMode = i; self?.changed()
        })
        stack.addArrangedSubview(switchRow("자동 이어하기", on: prefs.autoResume) { [weak self] on in
            self?.prefs.autoResume = on; self?.changed()
        })

        // 소리
        stack.addArrangedSubview(header("소리"))
        stack.addArrangedSubview(stepperRow("음악 크기", key: "bgm", value: prefs.bgmVol, min: 0, max: 10, step: 1) { [weak self] v in
            self?.prefs.bgmVol = v; self?.changed()
        })
        stack.addArrangedSubview(stepperRow("효과음 크기", key: "se", value: prefs.seVol, min: 0, max: 10, step: 1) { [weak self] v in
            self?.prefs.seVol = v; self?.changed()
        })

        // 조작
        stack.addArrangedSubview(header("조작"))
        stack.addArrangedSubview(segmentedRow("가상 패드",
            items: ["자동", "켜기", "끄기"], selected: prefs.padMode) { [weak self] i, _ in
            self?.prefs.padMode = i; self?.changed()
        })
        stack.addArrangedSubview(segmentedRow("가상 패드 크기",
            items: ["작게", "보통", "크게"], selected: prefs.padSize) { [weak self] i, _ in
            self?.prefs.padSize = i; self?.changed()
        })
        stack.addArrangedSubview(stepperRow("가상 패드 투명도", key: "opacity", value: prefs.padOpacity,
                                           min: 20, max: 100, step: 10, suffix: "%") { [weak self] v in
            self?.prefs.padOpacity = v; self?.changed()
        })
        stack.addArrangedSubview(segmentedRow("가상 패드 왼쪽 조작",
            items: ["십자키", "아날로그 스틱"], selected: prefs.leftStick ? 1 : 0) { [weak self] i, _ in
            self?.prefs.leftStick = i == 1; self?.changed()
        })
        stack.addArrangedSubview(switchRow("스틱으로 포인터 조작", on: prefs.mouseMode) { [weak self] on in
            self?.prefs.mouseMode = on; self?.changed()
        })
        stack.addArrangedSubview(segmentedRow("포인터 속도",
            items: ["느리게", "보통", "빠르게"], selected: prefs.cursorSpeed) { [weak self] i, _ in
            self?.prefs.cursorSpeed = i; self?.changed()
        })
        stack.addArrangedSubview(buttonRow("가상 패드 배치 편집") { [weak self] in
            self?.onEditPad?()
        })
        stack.addArrangedSubview(buttonRow("버튼 설정") { [weak self] in
            guard let self else { return }
            let vc = GamepadSettingsViewController()
            vc.onChange = { [weak self] in self?.changed() }
            self.navigationController?.pushViewController(vc, animated: true)
        })

        // 폰트
        stack.addArrangedSubview(header("폰트"))
        stack.addArrangedSubview(buttonRow(fontRowTitle()) { [weak self] in
            self?.importFont()
        })
        stack.addArrangedSubview(buttonRow("폰트 기본으로 되돌리기") { [weak self] in
            self?.prefs.userFontFile = nil
            GameFont.shared.refreshUserFont()
            self?.changed()
            self?.refreshFontRow()
        })
    }

    private var fontButton: UIButton?
    private func fontRowTitle() -> String {
        if let f = prefs.userFontFile { return "미니맵 폰트: \(f) (바꾸기)" }
        return "미니맵 폰트 가져오기 (ttf/otf)"
    }
    private func refreshFontRow() { fontButton?.setTitle(fontRowTitle(), for: .normal) }

    private func importFont() {
        let types = ["ttf", "otf", "ttc"].compactMap { UTType(filenameExtension: $0) }
        let picker = UIDocumentPickerViewController(
            forOpeningContentTypes: types.isEmpty ? [.data] : types, asCopy: true)
        picker.delegate = self
        picker.allowsMultipleSelection = false
        present(picker, animated: true)
    }

    func documentPicker(_ controller: UIDocumentPickerViewController, didPickDocumentsAt urls: [URL]) {
        guard let src = urls.first else { return }
        let docs = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
        let dir = docs.appendingPathComponent("Fonts")
        let dest = dir.appendingPathComponent(src.lastPathComponent)
        do {
            try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
            if FileManager.default.fileExists(atPath: dest.path) {
                try FileManager.default.removeItem(at: dest)
            }
            try FileManager.default.copyItem(at: src, to: dest)
            prefs.userFontFile = src.lastPathComponent
            GameFont.shared.refreshUserFont()
            refreshFontRow()
            changed()
        } catch {
            let alert = UIAlertController(title: "폰트 가져오기 실패",
                                          message: error.localizedDescription,
                                          preferredStyle: .alert)
            alert.addAction(UIAlertAction(title: "확인", style: .default))
            present(alert, animated: true)
        }
    }

    @objc private func close() { dismiss(animated: true) }
    private func changed() { onChange?() }

    // MARK: - Rows

    private func header(_ text: String) -> UILabel {
        let l = UILabel()
        l.text = text
        l.font = .preferredFont(forTextStyle: .headline)
        l.adjustsFontForContentSizeCategory = true  // 메뉴 글씨 크기 (1.3.14)
        return l
    }

    private func row(_ title: String, _ control: UIView) -> UIView {
        let l = UILabel()
        l.text = title
        l.font = .preferredFont(forTextStyle: .body)
        l.adjustsFontForContentSizeCategory = true  // 메뉴 글씨 크기 (1.3.14)
        l.numberOfLines = 2
        let s = UIStackView(arrangedSubviews: [l, control])
        s.axis = .vertical
        s.spacing = 6
        s.alignment = .fill
        return s
    }

    private func segmentedRow(_ title: String, items: [String], selected: Int,
                              action: @escaping (Int, UISegmentedControl) -> Void) -> UIView {
        let seg = UISegmentedControl(items: items)
        seg.selectedSegmentIndex = min(max(0, selected), items.count - 1)
        seg.addAction(UIAction { [weak seg] _ in
            if let seg { action(seg.selectedSegmentIndex, seg) }
        }, for: .valueChanged)
        return row(title, seg)
    }

    private func switchRow(_ title: String, on: Bool, action: @escaping (Bool) -> Void) -> UIView {
        let l = UILabel()
        l.text = title
        l.font = .preferredFont(forTextStyle: .body)
        l.adjustsFontForContentSizeCategory = true  // 메뉴 글씨 크기 (1.3.14)
        let sw = UISwitch()
        sw.isOn = on
        sw.addAction(UIAction { [weak sw] _ in action(sw?.isOn ?? false) }, for: .valueChanged)
        let s = UIStackView(arrangedSubviews: [l, sw])
        s.axis = .horizontal
        s.alignment = .center
        return s
    }

    private func buttonRow(_ title: String, action: @escaping () -> Void) -> UIView {
        let b = UIButton(type: .system)
        b.setTitle(title, for: .normal)
        b.titleLabel?.font = .preferredFont(forTextStyle: .body)
        b.titleLabel?.adjustsFontForContentSizeCategory = true  // 메뉴 글씨 크기 (1.3.14)
        b.titleLabel?.numberOfLines = 2
        b.contentHorizontalAlignment = .left
        b.addAction(UIAction { _ in action() }, for: .touchUpInside)
        if title.hasPrefix("미니맵 폰트") { fontButton = b }
        return b
    }

    private func stepperRow(_ title: String, key: String, value: Int, min: Int, max: Int,
                            step: Int, suffix: String = "", action: @escaping (Int) -> Void) -> UIView {
        let l = UILabel()
        l.text = title
        l.font = .preferredFont(forTextStyle: .body)
        l.adjustsFontForContentSizeCategory = true  // 메뉴 글씨 크기 (1.3.14)
        let v = UILabel()
        v.text = "\(value)\(suffix)"
        v.font = .monospacedDigitSystemFont(ofSize: 16, weight: .regular)
        v.textAlignment = .right
        valueLabels[key] = v
        let st = UIStepper()
        st.minimumValue = Double(min)
        st.maximumValue = Double(max)
        st.stepValue = Double(step)
        st.value = Double(value)
        st.addAction(UIAction { _ in
            let n = Int(st.value)
            v.text = "\(n)\(suffix)"
            action(n)
        }, for: .valueChanged)
        let s = UIStackView(arrangedSubviews: [l, v, st])
        s.axis = .horizontal
        s.spacing = 12
        s.alignment = .center
        return s
    }
}
