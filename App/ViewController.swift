import UIKit
import UniformTypeIdentifiers

/// Milestone 3 screen: GLView shows the game, AVAudioEngine plays the sound, and the
/// core's frontend features are wired up: touch mouse, analog sticks, save-state
/// slots, minimap overlay, settings (Prefs), fast-forward and the remaining pad
/// buttons. Status/perf/log live in a slim overlay; the log is hidden until toggled.
final class ViewController: UIViewController, UIDocumentPickerDelegate {
    private let prefs = Prefs.shared
    private let glView = GLView()
    private let padContainer = PassthroughView()
    private let minimap = MiniMapView()
    private let statusLabel = UILabel()
    private let perfLabel = UILabel()
    private let logView = UITextView()
    private let osdLabel = UILabel()
    private let importButton = UIButton(type: .system)
    private let startButton = UIButton(type: .system)
    private let menuButton = UIButton(type: .system)
    private let logButton = UIButton(type: .system)
    private var topBar: UIStackView?
    private let audio = AudioOutput()
    private var timer: Timer?
    private var started = false
    private var exitHandled = false
    private var userPaused = false
    private var ffOn = false
    private var gameW = 640, gameH = 480

    // Pad controls (frames set in layoutPad).
    private var dpadView = UIView()
    private var dpadButtons: [UIButton] = []
    private var leftStickView = StickView(label: "L")
    private var rightStickView = StickView(label: "R")
    private var okButton: UIButton!, cancelButton: UIButton!
    private var camLButton: UIButton!, camRButton: UIButton!
    private var topRowButtons: [UIButton] = []
    private var extraButtons: [UIButton] = []
    private var ffButton: UIButton!, mouseButton: UIButton!
    private var leftStickValue: (Float, Float) = (0, 0)
    private var rightStickValue: (Float, Float) = (0, 0)

    private let stateQueue = DispatchQueue(label: "arct.state")
    private var osdFade: DispatchWorkItem?

    private var documents: URL {
        FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
    }
    private var gamePath: String? {
        get { UserDefaults.standard.string(forKey: "gamePath") }
        set { UserDefaults.standard.set(newValue, forKey: "gamePath") }
    }
    private func stateURL(_ name: String) -> URL {
        documents.appendingPathComponent("Save").appendingPathComponent("states").appendingPathComponent(name)
    }
    private func slotURL(_ slot: Int) -> URL { stateURL("slot\(slot).sav") }
    private var autoURL: URL { stateURL("auto.sav") }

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

        padContainer.translatesAutoresizingMaskIntoConstraints = false
        padContainer.isMultipleTouchEnabled = true
        view.addSubview(padContainer)
        NSLayoutConstraint.activate([
            padContainer.topAnchor.constraint(equalTo: view.topAnchor),
            padContainer.leadingAnchor.constraint(equalTo: view.leadingAnchor),
            padContainer.trailingAnchor.constraint(equalTo: view.trailingAnchor),
            padContainer.bottomAnchor.constraint(equalTo: view.bottomAnchor),
        ])

        view.addSubview(minimap)
        buildTopBar()
        buildPad()
        buildOSD()
        applySettings()
        refreshStatus()
        timer = Timer.scheduledTimer(withTimeInterval: 0.5, repeats: true) { [weak self] _ in self?.tick() }

        NotificationCenter.default.addObserver(self, selector: #selector(willResignActive),
                                               name: UIApplication.willResignActiveNotification, object: nil)
        NotificationCenter.default.addObserver(self, selector: #selector(didBecomeActive),
                                               name: UIApplication.didBecomeActiveNotification, object: nil)
    }

    override func viewDidLayoutSubviews() {
        super.viewDidLayoutSubviews()
        layoutPad()
        layoutMinimap()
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
        menuButton.setTitle("메뉴", for: .normal)
        menuButton.addTarget(self, action: #selector(openMenu), for: .touchUpInside)
        logButton.setTitle("로그", for: .normal)
        logButton.addTarget(self, action: #selector(toggleLog), for: .touchUpInside)
        for b in [importButton, startButton, menuButton, logButton] {
            b.setTitleColor(.white, for: .normal)
            b.setTitleColor(.gray, for: .disabled)
            b.backgroundColor = UIColor(white: 1, alpha: 0.18)
            b.layer.cornerRadius = 8
            b.contentEdgeInsets = UIEdgeInsets(top: 6, left: 10, bottom: 6, right: 10)
        }

        let labels = UIStackView(arrangedSubviews: [statusLabel, perfLabel])
        labels.axis = .vertical
        labels.spacing = 2
        let buttons = UIStackView(arrangedSubviews: [importButton, startButton, menuButton, logButton])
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
        topBar = bar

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

    private func buildOSD() {
        osdLabel.font = .systemFont(ofSize: 15, weight: .semibold)
        osdLabel.textColor = .white
        osdLabel.backgroundColor = UIColor(white: 0, alpha: 0.55)
        osdLabel.layer.cornerRadius = 8
        osdLabel.clipsToBounds = true
        osdLabel.textAlignment = .center
        osdLabel.numberOfLines = 2
        osdLabel.alpha = 0
        osdLabel.isUserInteractionEnabled = false
        osdLabel.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(osdLabel)
        NSLayoutConstraint.activate([
            osdLabel.centerXAnchor.constraint(equalTo: view.centerXAnchor),
            osdLabel.topAnchor.constraint(equalTo: view.safeAreaLayoutGuide.topAnchor, constant: 64),
            osdLabel.widthAnchor.constraint(lessThanOrEqualTo: view.widthAnchor, multiplier: 0.85),
        ])
    }

    private func showOSD(_ text: String) {
        osdFade?.cancel()
        osdLabel.text = "  \(text)  "
        osdLabel.alpha = 1
        let fade = DispatchWorkItem { [weak self] in
            UIView.animate(withDuration: 0.4) { self?.osdLabel.alpha = 0 }
        }
        osdFade = fade
        DispatchQueue.main.asyncAfter(deadline: .now() + 1.8, execute: fade)
    }

    // MARK: - Virtual pad
    // Function numbers from api.h: PAD_UP 0, LEFT 1, RIGHT 2, DOWN 3, OK 4, CANCEL 5,
    // CAML 6, CAMR 7, CAMU 8, CAMD 9, LCLICK 10, RCLICK 11, ESC 12, F1 13, F2 14,
    // F3 15, F4 16, F5 17, SPACE 18, DIARY 19.

    private func padButton(_ title: String, _ function: Int32) -> UIButton {
        let b = UIButton(type: .custom)
        b.setTitle(title, for: .normal)
        b.setTitleColor(.white, for: .normal)
        b.backgroundColor = UIColor(white: 1, alpha: 0.16)
        b.layer.borderColor = UIColor(white: 1, alpha: 0.35).cgColor
        b.layer.borderWidth = 1
        b.tag = Int(function)
        b.isMultipleTouchEnabled = true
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

    private func toggleButton(_ title: String, action: Selector) -> UIButton {
        let b = UIButton(type: .custom)
        b.setTitle(title, for: .normal)
        b.setTitleColor(.white, for: .normal)
        b.backgroundColor = UIColor(white: 1, alpha: 0.16)
        b.layer.borderColor = UIColor(white: 1, alpha: 0.35).cgColor
        b.layer.borderWidth = 1
        b.addTarget(self, action: action, for: .touchUpInside)
        return b
    }
    private func paintToggle(_ b: UIButton, on: Bool) {
        b.backgroundColor = on ? UIColor(red: 0.96, green: 0.79, blue: 0.38, alpha: 0.55)
                               : UIColor(white: 1, alpha: 0.16)
    }

    private func buildPad() {
        dpadView.isMultipleTouchEnabled = true
        padContainer.addSubview(dpadView)
        dpadButtons = [padButton("↑", 0), padButton("←", 1), padButton("→", 2), padButton("↓", 3)]
        for b in dpadButtons { dpadView.addSubview(b) }

        leftStickView.deadZone = 0.2
        leftStickView.onChange = { [weak self] x, y in
            self?.leftStickValue = (x, y); self?.sendSticks()
        }
        rightStickView.deadZone = 0.15
        rightStickView.onChange = { [weak self] x, y in
            self?.rightStickValue = (x, y); self?.sendSticks()
        }
        padContainer.addSubview(leftStickView)
        padContainer.addSubview(rightStickView)

        okButton = padButton("결정", 4)
        cancelButton = padButton("취소", 5)
        camLButton = padButton("◀", 6)
        camRButton = padButton("▶", 7)
        for b in [okButton!, cancelButton!, camLButton!, camRButton!] { padContainer.addSubview(b) }

        // Top row, left: ESC / Space / F1 / mouse clicks.
        topRowButtons = [padButton("ESC", 12), padButton("Space", 18), padButton("F1", 13),
                         padButton("클릭", 10), padButton("우클릭", 11)]
        for b in topRowButtons { padContainer.addSubview(b) }

        // Right column: camera up/down, diary, area map, compass goals, toggles.
        extraButtons = [padButton("캠↑", 8), padButton("캠↓", 9), padButton("일기", 19),
                        padButton("지도", 17), padButton("목표-", 15), padButton("목표+", 16)]
        ffButton = toggleButton("배속", action: #selector(toggleFF))
        mouseButton = toggleButton("마우스", action: #selector(toggleMouse))
        extraButtons += [ffButton, mouseButton]
        for b in extraButtons { padContainer.addSubview(b) }
    }

    private func sendSticks() {
        emu_pad_sticks(leftStickValue.0, leftStickValue.1, rightStickValue.0, rightStickValue.1)
    }

    @objc private func toggleFF() {
        ffOn.toggle()
        emu_set_speed(ffOn ? Double(prefs.ffSpeed) : 1)
        paintToggle(ffButton, on: ffOn)
        showOSD(ffOn ? "▶▶ \(prefs.ffSpeed)배속" : "배속 해제")
    }
    @objc private func toggleMouse() {
        prefs.mouseMode.toggle()
        if started { emu_mouse_enable(prefs.mouseMode ? 1 : 0) }
        paintToggle(mouseButton, on: prefs.mouseMode)
        showOSD(prefs.mouseMode ? "스틱으로 포인터 조작: 켜짐" : "스틱으로 포인터 조작: 꺼짐")
    }

    /// Frame layout for the pad, Android-style: upright screens keep the picture at
    /// the top with the right stick bottom-centre and the clusters above it; wide
    /// screens put the clusters in the bottom corners.
    private func layoutPad() {
        let safe = view.bounds.inset(by: view.safeAreaInsets)
        guard safe.width > 0, safe.height > 0 else { return }
        let f: CGFloat = prefs.padSize == 0 ? 0.8 : prefs.padSize == 2 ? 1.25 : 1
        let portrait = view.bounds.height > view.bounds.width
        let dpadSize = 150 * f, btn = 50 * f
        let okSize = 66 * f, cancelSize = 58 * f, camSize = 46 * f, stickSize = 104 * f

        let clusterBottom: CGFloat
        if portrait {
            rightStickView.frame = CGRect(x: view.bounds.midX - stickSize / 2,
                                          y: safe.maxY - 8 - stickSize,
                                          width: stickSize, height: stickSize)
            clusterBottom = rightStickView.frame.minY - 6
        } else {
            clusterBottom = safe.maxY - 10
        }

        let leftFrame = CGRect(x: safe.minX + 10, y: clusterBottom - dpadSize,
                               width: dpadSize, height: dpadSize)
        dpadView.frame = leftFrame
        leftStickView.frame = leftFrame.insetBy(dx: 5 * f, dy: 5 * f)
        let c = dpadSize / 2
        let spots = [CGPoint(x: c, y: btn / 2), CGPoint(x: btn / 2, y: c),
                     CGPoint(x: dpadSize - btn / 2, y: c), CGPoint(x: c, y: dpadSize - btn / 2)]
        for (b, p) in zip(dpadButtons, spots) {
            b.frame = CGRect(x: p.x - btn / 2, y: p.y - btn / 2, width: btn, height: btn)
            b.layer.cornerRadius = btn / 2
            b.titleLabel?.font = .systemFont(ofSize: 17 * f, weight: .semibold)
        }

        okButton.frame = CGRect(x: safe.maxX - 14 - okSize, y: clusterBottom - 14 - okSize,
                                width: okSize, height: okSize)
        cancelButton.frame = CGRect(x: okButton.frame.minX - 12 - cancelSize,
                                    y: clusterBottom - cancelSize,
                                    width: cancelSize, height: cancelSize)
        camRButton.frame = CGRect(x: safe.maxX - 14 - camSize,
                                  y: okButton.frame.minY - 12 - camSize,
                                  width: camSize, height: camSize)
        camLButton.frame = CGRect(x: camRButton.frame.minX - 10 - camSize,
                                  y: camRButton.frame.minY, width: camSize, height: camSize)
        for b in [okButton!, cancelButton!, camLButton!, camRButton!] {
            b.layer.cornerRadius = b.frame.height / 2
            b.titleLabel?.font = .systemFont(ofSize: (b === okButton ? 16 : 14) * f, weight: .semibold)
        }
        if !portrait {
            rightStickView.frame = CGRect(x: cancelButton.frame.minX - 12 - stickSize,
                                          y: safe.maxY - 8 - stickSize,
                                          width: stickSize, height: stickSize)
        }

        // Top row under the top bar, left side.
        let pillH = 32 * f
        var x = safe.minX + 8
        let topY = (topBar?.frame.maxY ?? safe.minY) + 8
        for b in topRowButtons {
            let w = (b.currentTitle?.count ?? 2) > 3 ? 62 * f : 52 * f
            b.frame = CGRect(x: x, y: topY, width: w, height: pillH)
            b.layer.cornerRadius = pillH / 2
            b.titleLabel?.font = .systemFont(ofSize: 13 * f, weight: .semibold)
            x += w + 7
        }
        // Right column under the top bar.
        let colW = 58 * f
        var y = topY
        for b in extraButtons {
            b.frame = CGRect(x: safe.maxX - 8 - colW, y: y, width: colW, height: pillH)
            b.layer.cornerRadius = pillH / 2
            b.titleLabel?.font = .systemFont(ofSize: 13 * f, weight: .semibold)
            y += pillH + 6
        }
    }

    private func layoutMinimap() {
        let safe = view.bounds.inset(by: view.safeAreaInsets)
        let size = max(60, min(view.bounds.height * 0.36, min(view.bounds.width * 0.3, 220)))
        let rightEdge = extraButtons.first?.frame.minX ?? safe.maxX
        minimap.frame = CGRect(x: rightEdge - 8 - size,
                               y: (topBar?.frame.maxY ?? safe.minY) + 8,
                               width: size, height: size)
    }

    // MARK: - Settings

    private func applySettings() {
        glView.aspectMode = prefs.aspect
        glView.linearFilter = prefs.filter == 1
        glView.gameSize = CGSize(width: gameW, height: gameH)
        minimap.isHidden = !prefs.minimap
        minimap.rotate = prefs.minimapRotate == 1
        padContainer.alpha = CGFloat(prefs.padOpacity) / 100
        padContainer.isHidden = !prefs.padVisible
        dpadView.isHidden = prefs.leftStick
        leftStickView.isHidden = !prefs.leftStick
        if !prefs.leftStick && leftStickValue != (0, 0) {
            // Don't leave the left stick stuck when it is swapped for the d-pad.
            leftStickValue = (0, 0); sendSticks()
        }
        if !prefs.padVisible && started { emu_pad_release() }
        if ffButton != nil { paintToggle(ffButton, on: ffOn) }
        if mouseButton != nil { paintToggle(mouseButton, on: prefs.mouseMode) }
        if started {
            emu_set_scale(Int32(prefs.scale))
            emu_set_talk_range(Int32(prefs.talkRange))
            emu_set_volumes(Float(prefs.bgmVol) / 10, Float(prefs.seVol) / 10)
            emu_pad_speed([Float(260), 420, 680][min(2, max(0, prefs.cursorSpeed))])
            emu_mouse_enable(prefs.mouseMode ? 1 : 0)
            if ffOn { emu_set_speed(Double(prefs.ffSpeed)) }
        }
        view.setNeedsLayout()
    }

    // MARK: - Menu / slots / settings screens

    @objc private func openMenu() {
        let sheet = UIAlertController(title: "메뉴", message: nil, preferredStyle: .actionSheet)
        sheet.addAction(UIAlertAction(title: "빠른 저장 (슬롯 \(prefs.slot))", style: .default) { [weak self] _ in
            self?.saveState(slot: self?.prefs.slot ?? 1)
        })
        sheet.addAction(UIAlertAction(title: "빠른 불러오기 (슬롯 \(prefs.slot))", style: .default) { [weak self] _ in
            self?.loadState(slot: self?.prefs.slot ?? 1)
        })
        sheet.addAction(UIAlertAction(title: "저장 슬롯", style: .default) { [weak self] _ in
            self?.openSlots()
        })
        sheet.addAction(UIAlertAction(title: userPaused ? "계속하기" : "일시정지", style: .default) { [weak self] _ in
            guard let self else { return }
            self.userPaused.toggle()
            if self.started { emu_set_pause(self.userPaused ? 1 : 0) }
            self.showOSD(self.userPaused ? "일시정지" : "계속하기")
        })
        sheet.addAction(UIAlertAction(title: prefs.minimap ? "미니맵 끄기" : "미니맵 켜기", style: .default) { [weak self] _ in
            guard let self else { return }
            self.prefs.minimap.toggle()
            self.applySettings()
            self.showOSD(self.prefs.minimap ? "미니맵: 켜짐" : "미니맵: 꺼짐")
        })
        sheet.addAction(UIAlertAction(title: "설정", style: .default) { [weak self] _ in
            self?.openSettings()
        })
        sheet.addAction(UIAlertAction(title: "취소", style: .cancel))
        sheet.popoverPresentationController?.sourceView = menuButton
        sheet.popoverPresentationController?.sourceRect = menuButton.bounds
        present(sheet, animated: true)
    }

    private func openSettings() {
        let vc = SettingsViewController()
        vc.onChange = { [weak self] in self?.applySettings() }
        present(UINavigationController(rootViewController: vc), animated: true)
    }

    private func openSlots() {
        let vc = SlotViewController()
        vc.slotFile = { [weak self] slot in self?.slotURL(slot) ?? URL(fileURLWithPath: "/dev/null") }
        vc.onSelect = { [weak self] slot in self?.prefs.slot = slot }
        vc.onSave = { [weak self] slot in self?.saveState(slot: slot) }
        vc.onLoad = { [weak self] slot in self?.loadState(slot: slot) }
        present(UINavigationController(rootViewController: vc), animated: true)
    }

    // MARK: - State save/load

    private func saveState(slot: Int) {
        guard started else { showOSD("게임이 실행 중이 아니야"); return }
        let url = slotURL(slot)
        stateQueue.async { [weak self] in
            try? FileManager.default.createDirectory(at: url.deletingLastPathComponent(),
                                                     withIntermediateDirectories: true)
            let ok = emu_state_save(url.path) != 0
            DispatchQueue.main.async {
                self?.showOSD(ok ? "슬롯 \(slot)에 저장했습니다" : "저장 실패 - 잠시 후 다시 눌러 주세요")
            }
        }
    }

    private func loadState(slot: Int) {
        guard started else { showOSD("게임이 실행 중이 아니야"); return }
        let url = slotURL(slot)
        guard FileManager.default.fileExists(atPath: url.path) else {
            showOSD("슬롯 \(slot)이(가) 비어 있습니다")
            return
        }
        stateQueue.async { [weak self] in
            let ok = emu_state_load(url.path) != 0
            DispatchQueue.main.async {
                self?.showOSD(ok ? "슬롯 \(slot)을(를) 불러왔습니다" : "불러오기 실패")
            }
        }
    }

    private func saveAuto() {
        let url = autoURL
        stateQueue.async {
            try? FileManager.default.createDirectory(at: url.deletingLastPathComponent(),
                                                     withIntermediateDirectories: true)
            _ = emu_state_save(url.path)
        }
    }

    // MARK: - App lifecycle (auto-resume, Android-style)

    @objc private func willResignActive() {
        guard started, emu_exited() == 0 else { return }
        if prefs.autoResume { saveAuto() }
        emu_set_pause(1)
        emu_pad_release()
        leftStickValue = (0, 0); rightStickValue = (0, 0)
    }

    @objc private func didBecomeActive() {
        guard started, !userPaused else { return }
        emu_set_pause(0)
    }

    // MARK: - Touch mouse
    // Tap = left click at that point, drag = drag, second finger = right click
    // (same timing as Android: press after 80 ms so the game sees the position
    // first, release 120 ms after lifting).

    private var primaryTouch: UITouch?
    private var touchRight = false
    private var pressWork: DispatchWorkItem?
    private var releaseWork: DispatchWorkItem?

    private func mouseAbs(_ point: CGPoint) {
        let r = glView.pictureRect()
        guard r.width > 0, r.height > 0 else { return }
        let x = min(gameW - 1, max(0, Int(((point.x - r.minX) * CGFloat(gameW) / r.width).rounded())))
        let y = min(gameH - 1, max(0, Int(((point.y - r.minY) * CGFloat(gameH) / r.height).rounded())))
        emu_mouse_abs(Int32(x), Int32(y))
    }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        guard started else { return }
        for touch in touches {
            let p = touch.location(in: view)
            if let bar = topBar, bar.frame.contains(p) { continue }
            if !logView.isHidden && logView.frame.contains(p) { continue }
            if primaryTouch == nil {
                primaryTouch = touch
                touchRight = false
                mouseAbs(p)
                releaseWork?.cancel()
                let press = DispatchWorkItem { emu_mouse_button(0, 1) }
                pressWork = press
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.08, execute: press)
            } else if !touchRight {
                touchRight = true
                pressWork?.cancel()
                emu_mouse_button(0, 0)
                emu_mouse_button(1, 1)
            }
        }
    }

    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
        guard started, let t = primaryTouch, touches.contains(t) else { return }
        mouseAbs(t.location(in: view))
    }

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        guard let t = primaryTouch, touches.contains(t) else { return }
        primaryTouch = nil
        if touchRight {
            emu_mouse_button(1, 0)
            touchRight = false
        } else {
            let release = DispatchWorkItem { emu_mouse_button(0, 0) }
            releaseWork = release
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.12, execute: release)
        }
    }

    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) {
        guard let t = primaryTouch, touches.contains(t) else { return }
        primaryTouch = nil
        pressWork?.cancel()
        releaseWork?.cancel()
        emu_mouse_button(0, 0)
        emu_mouse_button(1, 0)
        touchRight = false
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
        let res = Prefs.gameResolutions[prefs.gameRes]
        gameW = res.0; gameH = res.1
        glView.gameSize = CGSize(width: gameW, height: gameH)
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            guard let self else { return }
            emu_set_game_size(Int32(res.0), Int32(res.1))
            emu_set_talk_range(Int32(self.prefs.talkRange))
            var err = [CChar](repeating: 0, count: 512)
            let ok = ios_emu_init(path, saveDir, &err, 512)
            DispatchQueue.main.async {
                if ok == 0 {
                    self.statusLabel.text = "초기화 실패: \(String(cString: err))"
                    self.started = false
                    self.importButton.isEnabled = true
                    self.refreshStatus()
                    return
                }
                self.statusLabel.text = "실행 중 · JIT \(ios_cpu_use_jit() != 0 ? "켜짐" : "꺼짐(인터프리터)")"
                self.applySettings()
            }
            if ok == 0 { return }
            if emu_need_index() != 0 {
                DispatchQueue.main.async { self.statusLabel.text = "첫 실행 색인 만드는 중…" }
                emu_build_index()
            }
            emu_start()
            DispatchQueue.main.async {
                self.audio.start()
                if self.prefs.mouseMode { emu_mouse_enable(1) }
                // Auto-resume: pick up where the last session left off.
                if self.prefs.autoResume && FileManager.default.fileExists(atPath: self.autoURL.path) {
                    let url = self.autoURL
                    self.stateQueue.async {
                        let loaded = emu_state_load(url.path) != 0
                        DispatchQueue.main.async {
                            self.showOSD(loaded ? "이어하기" : "이어하기 실패 - 처음부터 시작합니다")
                        }
                    }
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
            if userPaused { text += " · 일시정지" }
            if emu_exited() != 0 {
                text += " · 종료됨"
                if !exitHandled {
                    exitHandled = true
                    // The game quit by itself: next launch starts fresh.
                    if prefs.autoResume { try? FileManager.default.removeItem(at: autoURL) }
                    if let e = emu_error(), e.pointee != 0 {
                        showOSD("게임 실행이 중단되었습니다: \(String(cString: e))")
                    }
                }
            }
            perfLabel.text = text
            // MessageBox texts the game would show on Windows.
            var buf = [CChar](repeating: 0, count: 1024)
            if emu_message(&buf, Int32(buf.count)) != 0 {
                let bytes = buf.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }
                let msg = CoreText.decodeCP949(bytes)
                    .replacingOccurrences(of: "\n", with: " ")
                    .replacingOccurrences(of: "\u{3000}", with: " ")
                if !msg.isEmpty { showOSD(msg) }
            }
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
