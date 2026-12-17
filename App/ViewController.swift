import UIKit
import UniformTypeIdentifiers
import Darwin

/// Milestone 4 screen: GLView shows the game, AVAudioEngine plays the sound, and the
/// core's frontend features are wired up: touch mouse, analog sticks, save-state
/// slots, minimap overlay, settings (Prefs), fast-forward and the remaining pad
/// buttons. On top of that: a virtual-pad layout editor (move/scale/hide per
/// orientation), physical gamepad input with remapping, screen orientation lock,
/// game/user fonts for minimap names, and restart/quit in the menu.
/// Status/perf/log live in a slim overlay; the log is hidden until toggled.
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
    private var physicalStickValue: (Float, Float, Float, Float) = (0, 0, 0, 0)

    // Virtual-pad layout editor state.
    private var padItems: [(id: String, view: UIView)] = []
    private var baseFrames: [String: CGRect] = [:]
    private var editingPad = false
    private var selectedPadId: String?
    private var dragTouch: UITouch?
    private var dragOffset = CGPoint.zero
    private var editBar: UIStackView?
    private var editNameLabel: UILabel?
    private var editHideButton: UIButton?

    private var restarting = false
    private var forceLoadAuto = false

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

    private func stage(_ name: String) {
        ios_log_line("[boot] \(name)")
        NSLog("boot: %@", name)
    }

    override func viewDidLoad() {
        super.viewDidLoad()
        ios_log_set_file(documents.appendingPathComponent("arctport.log").path)
        stage("viewDidLoad")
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
        stage("glview+pad container")
        buildTopBar()
        buildPad()
        stage("pad built")
        buildEditBar()
        buildOSD()
        stage("fonts")
        GameFont.shared.registerBundled()
        GameFont.shared.loadCached()
        GameFont.shared.refreshUserFont()
        stage("gamepad")
        wireGamepad()
        stage("settings")
        applySettings()
        refreshStatus()
        stage("ready, waiting for game")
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

    override var supportedInterfaceOrientations: UIInterfaceOrientationMask {
        switch prefs.orientation {
        case 1: return .landscape
        case 2: return .portrait
        default: return [.portrait, .landscapeLeft, .landscapeRight]
        }
    }

    private func applyOrientation() {
        guard view.window != nil else { return }
        if #available(iOS 16.0, *) {
            setNeedsUpdateOfSupportedInterfaceOrientations()
            view.window?.windowScene?.requestGeometryUpdate(
                .iOS(interfaceOrientations: supportedInterfaceOrientations))
        } else {
            UIViewController.attemptRotationToDeviceOrientation()
        }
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
        logView.isHidden = false  // boot log until the game starts; toggle with the log button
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
        for b in dpadButtons {
            // Scale with the d-pad when the layout editor resizes it.
            b.autoresizingMask = [.flexibleWidth, .flexibleHeight,
                                  .flexibleLeftMargin, .flexibleRightMargin,
                                  .flexibleTopMargin, .flexibleBottomMargin]
            dpadView.addSubview(b)
        }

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

        // Registry for the layout editor: the d-pad and the left stick share
        // one slot ("left"), as only one of them shows at a time.
        padItems = [("left", dpadView), ("left", leftStickView),
                    ("rightStick", rightStickView),
                    ("ok", okButton), ("cancel", cancelButton),
                    ("camL", camLButton), ("camR", camRButton)]
        padItems += topRowButtons.enumerated().map { (id: "top\($0.offset)", view: $0.element as UIView) }
        padItems += extraButtons.enumerated().map { (id: "extra\($0.offset)", view: $0.element as UIView) }
    }

    private static let padNames: [String: String] = [
        "left": "십자키/왼쪽 스틱", "rightStick": "오른쪽 스틱",
        "ok": "결정", "cancel": "취소", "camL": "카메라 ◀", "camR": "카메라 ▶",
        "top0": "ESC", "top1": "Space", "top2": "F1", "top3": "클릭", "top4": "우클릭",
        "extra0": "캠↑", "extra1": "캠↓", "extra2": "일기", "extra3": "지도",
        "extra4": "목표-", "extra5": "목표+", "extra6": "배속", "extra7": "마우스",
    ]

    private func sendSticks() {
        func clamp(_ v: Float) -> Float { min(1, max(-1, v)) }
        emu_pad_sticks(clamp(leftStickValue.0 + physicalStickValue.0),
                       clamp(leftStickValue.1 + physicalStickValue.1),
                       clamp(rightStickValue.0 + physicalStickValue.2),
                       clamp(rightStickValue.1 + physicalStickValue.3))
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

        for item in padItems { baseFrames[item.id] = item.view.frame }
        applyPadLayout()
    }

    /// The base layout with the user's editor changes on top (offset as a
    /// fraction of the screen, scale about the centre, hidden flag), kept
    /// on screen. One stored layout per orientation, like Android.
    private func applyPadLayout() {
        let portrait = view.bounds.height > view.bounds.width
        let layout = prefs.padLayout(portrait: portrait)
        for item in padItems {
            guard let base = baseFrames[item.id] else { continue }
            let entry = layout[item.id] ?? [:]
            let scale = CGFloat(min(2, max(0.5, entry["scale"] ?? 1)))
            let dx = CGFloat(entry["dx"] ?? 0) * view.bounds.width
            let dy = CGFloat(entry["dy"] ?? 0) * view.bounds.height
            let hiddenByUser = (entry["hidden"] ?? 0) != 0
            var frame = CGRect(x: 0, y: 0,
                               width: base.width * scale, height: base.height * scale)
            frame.origin.x = base.midX + dx - frame.width / 2
            frame.origin.y = base.midY + dy - frame.height / 2
            frame.origin.x = min(max(0, frame.origin.x), max(0, view.bounds.width - frame.width))
            frame.origin.y = min(max(0, frame.origin.y), max(0, view.bounds.height - frame.height))
            item.view.frame = frame
            if let b = item.view as? UIButton { b.layer.cornerRadius = frame.height / 2 }
            let modeHidden = item.id == "left" &&
                ((item.view === dpadView && prefs.leftStick) ||
                 (item.view === leftStickView && !prefs.leftStick))
            item.view.isHidden = modeHidden || (hiddenByUser && !editingPad)
            item.view.alpha = editingPad && hiddenByUser ? 0.35 : 1
        }
        refreshPadSelection()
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
        minimap.setNeedsDisplay()
        padContainer.alpha = editingPad ? 1 : CGFloat(prefs.padOpacity) / 100
        padContainer.isHidden = !prefs.padVisible && !editingPad
        applyPadLayout()
        applyOrientation()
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
        sheet.addAction(UIAlertAction(title: "가상 패드 배치 편집", style: .default) { [weak self] _ in
            self?.startPadEdit()
        })
        sheet.addAction(UIAlertAction(title: "게임 재시작", style: .default) { [weak self] _ in
            self?.confirmRestart()
        })
        sheet.addAction(UIAlertAction(title: "로그 공유", style: .default) { [weak self] _ in
            self?.shareLog()
        })
        sheet.addAction(UIAlertAction(title: "앱 종료", style: .destructive) { [weak self] _ in
            self?.confirmQuit()
        })
        sheet.addAction(UIAlertAction(title: "취소", style: .cancel))
        sheet.popoverPresentationController?.sourceView = menuButton
        sheet.popoverPresentationController?.sourceRect = menuButton.bounds
        present(sheet, animated: true)
    }

    private func shareLog() {
        let url = documents.appendingPathComponent("arctport.log")
        stage("share log")
        let vc = UIActivityViewController(activityItems: [url], applicationActivities: nil)
        vc.popoverPresentationController?.sourceView = menuButton
        vc.popoverPresentationController?.sourceRect = menuButton.bounds
        present(vc, animated: true)
    }

    private func openSettings() {
        let vc = SettingsViewController()
        vc.onChange = { [weak self] in self?.applySettings() }
        vc.onEditPad = { [weak self] in
            self?.dismiss(animated: true) { self?.startPadEdit() }
        }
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


    // MARK: - Virtual-pad layout editor

    private func buildEditBar() {
        let name = UILabel()
        name.font = .systemFont(ofSize: 14, weight: .semibold)
        name.textColor = .white
        name.text = "버튼을 눌러 선택"
        editNameLabel = name
        func tool(_ title: String, _ action: Selector) -> UIButton {
            let b = UIButton(type: .system)
            b.setTitle(title, for: .normal)
            b.setTitleColor(.white, for: .normal)
            b.backgroundColor = UIColor(white: 1, alpha: 0.2)
            b.layer.cornerRadius = 8
            b.contentEdgeInsets = UIEdgeInsets(top: 6, left: 10, bottom: 6, right: 10)
            b.addTarget(self, action: action, for: .touchUpInside)
            return b
        }
        let hide = tool("숨기기", #selector(editToggleHidden))
        editHideButton = hide
        let tools = UIStackView(arrangedSubviews: [
            tool("작게", #selector(editSmaller)),
            tool("크게", #selector(editBigger)),
            hide,
            tool("모두 처음대로", #selector(editReset)),
            tool("완료", #selector(editDone)),
        ])
        tools.axis = .horizontal
        tools.spacing = 8
        tools.alignment = .center
        let bar = UIStackView(arrangedSubviews: [name, tools])
        bar.axis = .vertical
        bar.spacing = 6
        bar.alignment = .center
        bar.backgroundColor = UIColor(white: 0, alpha: 0.6)
        bar.isLayoutMarginsRelativeArrangement = true
        bar.layoutMargins = UIEdgeInsets(top: 8, left: 12, bottom: 8, right: 12)
        bar.layer.cornerRadius = 12
        bar.clipsToBounds = true
        bar.isHidden = true
        bar.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(bar)
        editBar = bar
        NSLayoutConstraint.activate([
            bar.centerXAnchor.constraint(equalTo: view.centerXAnchor),
            bar.topAnchor.constraint(equalTo: view.safeAreaLayoutGuide.topAnchor, constant: 56),
            bar.widthAnchor.constraint(lessThanOrEqualTo: view.widthAnchor, multiplier: 0.96),
        ])
    }

    private func startPadEdit() {
        guard !editingPad else { return }
        editingPad = true
        selectedPadId = nil
        if started { emu_pad_release() }
        padContainer.isUserInteractionEnabled = false
        editBar?.isHidden = false
        applySettings()
        refreshPadSelection()
        showOSD("배치 편집: 드래그로 이동, 버튼으로 크기·숨기기")
    }

    @objc private func editDone() {
        editingPad = false
        selectedPadId = nil
        dragTouch = nil
        padContainer.isUserInteractionEnabled = true
        editBar?.isHidden = true
        applySettings()
    }

    private var padPortrait: Bool { view.bounds.height > view.bounds.width }

    private func updatePadEntry(_ id: String, _ change: (inout [String: Double]) -> Void) {
        var layout = prefs.padLayout(portrait: padPortrait)
        var entry = layout[id] ?? [:]
        change(&entry)
        // Drop entries that are back to the default.
        let isDefault = (entry["dx"] ?? 0) == 0 && (entry["dy"] ?? 0) == 0 &&
            (entry["scale"] ?? 1) == 1 && (entry["hidden"] ?? 0) == 0
        if isDefault { layout.removeValue(forKey: id) } else { layout[id] = entry }
        prefs.setPadLayout(portrait: padPortrait, layout)
        applyPadLayout()
        refreshPadSelection()
    }

    @objc private func editSmaller() {
        guard let id = selectedPadId else { return }
        updatePadEntry(id) { $0["scale"] = max(0.5, ($0["scale"] ?? 1) - 0.1) }
    }
    @objc private func editBigger() {
        guard let id = selectedPadId else { return }
        updatePadEntry(id) { $0["scale"] = min(2, ($0["scale"] ?? 1) + 0.1) }
    }
    @objc private func editToggleHidden() {
        guard let id = selectedPadId else { return }
        updatePadEntry(id) { $0["hidden"] = ($0["hidden"] ?? 0) == 0 ? 1 : 0 }
    }
    @objc private func editReset() {
        prefs.setPadLayout(portrait: padPortrait, [:])
        applyPadLayout()
        refreshPadSelection()
        showOSD("배치를 처음대로 되돌렸어")
    }

    private func refreshPadSelection() {
        for item in padItems {
            let selected = editingPad && item.id == selectedPadId
            item.view.layer.borderColor = selected
                ? UIColor(red: 0.96, green: 0.79, blue: 0.38, alpha: 1).cgColor
                : UIColor(white: 1, alpha: 0.35).cgColor
            item.view.layer.borderWidth = selected ? 3 : (item.view is UIButton ? 1 : 0)
        }
        if editingPad {
            if let id = selectedPadId {
                editNameLabel?.text = ViewController.padNames[id] ?? id
                let hidden = (prefs.padLayout(portrait: padPortrait)[id]?["hidden"] ?? 0) != 0
                editHideButton?.setTitle(hidden ? "보이기" : "숨기기", for: .normal)
            } else {
                editNameLabel?.text = "버튼을 눌러 선택"
                editHideButton?.setTitle("숨기기", for: .normal)
            }
        }
    }

    private func padItemAt(_ point: CGPoint) -> String? {
        for item in padItems.reversed() where !item.view.isHidden {
            if item.view.frame.insetBy(dx: -6, dy: -6).contains(point) { return item.id }
        }
        return nil
    }

    // MARK: - Physical gamepad

    private func wireGamepad() {
        let manager = GamepadManager.shared
        manager.onAction = { [weak self] action, down in self?.gamepadAction(action, down: down) }
        manager.onSticks = { [weak self] lx, ly, rx, ry in
            guard let self else { return }
            self.physicalStickValue = (lx, ly, rx, ry)
            if self.started { self.sendSticks() }
        }
        manager.onConnectionChange = { [weak self] connected in
            guard let self else { return }
            if connected {
                self.showOSD("게임패드 연결됨: \(GamepadManager.shared.controllerName ?? "")")
            } else {
                if self.started { emu_pad_release() }
                self.showOSD("게임패드 연결 해제")
            }
        }
        manager.start()
    }

    private func gamepadAction(_ action: Int, down: Bool) {
        if action >= 100 {
            if started { emu_pad_button(Int32(action - 100), down ? 1 : 0) }
            return
        }
        guard down else { return }
        switch action {
        case PadAction.ff: toggleFF()
        case PadAction.qsave: saveState(slot: prefs.slot)
        case PadAction.qload: loadState(slot: prefs.slot)
        case PadAction.slotPrev:
            prefs.slot = prefs.slot <= 1 ? 10 : prefs.slot - 1
            showOSD("저장 슬롯 \(prefs.slot)")
        case PadAction.slotNext:
            prefs.slot = prefs.slot >= 10 ? 1 : prefs.slot + 1
            showOSD("저장 슬롯 \(prefs.slot)")
        case PadAction.menu:
            if presentedViewController == nil && !editingPad { openMenu() }
        case PadAction.mouse: toggleMouse()
        case PadAction.minimap:
            prefs.minimap.toggle()
            applySettings()
            showOSD(prefs.minimap ? "미니맵: 켜짐" : "미니맵: 꺼짐")
        default: break
        }
    }

    // MARK: - Restart / quit
    // The core supports shutdown + re-init in-process (emu_init reuses the
    // guest memory reservation), so restart does not need a process relaunch
    // like Android's. Quit follows Android: optional auto-save, then exit.

    private func confirmRestart() {
        guard started else { showOSD("게임이 실행 중이 아니야"); return }
        let sheet = UIAlertController(title: "게임을 다시 시작할까요?", message: nil,
                                      preferredStyle: .actionSheet)
        sheet.addAction(UIAlertAction(title: "상태 저장하고 재시작 (이어하기)", style: .default) { [weak self] _ in
            self?.restartGame(saveFirst: true)
        })
        sheet.addAction(UIAlertAction(title: "상태 저장 없이 재시작 (타이틀부터)", style: .default) { [weak self] _ in
            self?.restartGame(saveFirst: false)
        })
        sheet.addAction(UIAlertAction(title: "취소", style: .cancel))
        sheet.popoverPresentationController?.sourceView = menuButton
        sheet.popoverPresentationController?.sourceRect = menuButton.bounds
        present(sheet, animated: true)
    }

    private func restartGame(saveFirst: Bool) {
        guard started, !restarting else { return }
        restarting = true
        minimap.coreRunning = false
        statusLabel.text = "재시작 중…"
        emu_pad_release()
        let auto = autoURL
        stateQueue.async { [weak self] in
            if saveFirst {
                try? FileManager.default.createDirectory(
                    at: auto.deletingLastPathComponent(), withIntermediateDirectories: true)
                _ = emu_state_save(auto.path)
            }
            emu_shutdown()
            DispatchQueue.main.async {
                guard let self else { return }
                self.audio.stop()
                emu_view_reset()
                self.started = false
                self.exitHandled = false
                self.userPaused = false
                self.ffOn = false
                self.leftStickValue = (0, 0)
                self.rightStickValue = (0, 0)
                self.physicalStickValue = (0, 0, 0, 0)
                self.restarting = false
                if saveFirst {
                    self.forceLoadAuto = true
                } else {
                    try? FileManager.default.removeItem(at: auto)
                }
                self.refreshStatus()
                self.startGame()
            }
        }
    }

    private func confirmQuit() {
        let sheet = UIAlertController(title: "앱을 종료할까요?", message: nil,
                                      preferredStyle: .actionSheet)
        if started && prefs.autoResume {
            sheet.addAction(UIAlertAction(title: "상태 저장하고 종료 (다음에 이어하기)", style: .default) { [weak self] _ in
                self?.quitApp(saveFirst: true)
            })
        }
        sheet.addAction(UIAlertAction(title: "상태 저장 없이 종료", style: .destructive) { [weak self] _ in
            self?.quitApp(saveFirst: false)
        })
        sheet.addAction(UIAlertAction(title: "취소", style: .cancel))
        sheet.popoverPresentationController?.sourceView = menuButton
        sheet.popoverPresentationController?.sourceRect = menuButton.bounds
        present(sheet, animated: true)
    }

    private func quitApp(saveFirst: Bool) {
        guard started else { exit(0) }
        emu_pad_release()
        let auto = autoURL
        stateQueue.async {
            if saveFirst && emu_exited() == 0 {
                try? FileManager.default.createDirectory(
                    at: auto.deletingLastPathComponent(), withIntermediateDirectories: true)
                _ = emu_state_save(auto.path)
            }
            emu_shutdown()
            DispatchQueue.main.async { exit(0) }
        }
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

    /// Game-over menu "last place" with no in-game save: load the app's newest state.
    private func loadNewestState() {
        var best: (URL, Date)?
        for slot in 1...10 {
            let url = slotURL(slot)
            if let d = (try? FileManager.default.attributesOfItem(atPath: url.path))?[.modificationDate] as? Date,
               best == nil || d > best!.1 { best = (url, d) }
        }
        if let d = (try? FileManager.default.attributesOfItem(atPath: autoURL.path))?[.modificationDate] as? Date,
           best == nil || d > best!.1 { best = (autoURL, d) }
        guard let url = best?.0 else { showOSD("불러올 저장이 없습니다"); return }
        stage("ui_request: load newest \(url.lastPathComponent)")
        stateQueue.async { [weak self] in
            let ok = emu_state_load(url.path) != 0
            DispatchQueue.main.async { self?.showOSD(ok ? "마지막 장소를 불러왔습니다" : "불러오기 실패") }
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
        leftStickValue = (0, 0); rightStickValue = (0, 0); physicalStickValue = (0, 0, 0, 0)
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
        if editingPad {
            guard dragTouch == nil, let touch = touches.first else { return }
            let point = touch.location(in: view)
            if let bar = editBar, bar.frame.contains(point) { return }
            if let id = padItemAt(point) {
                selectedPadId = id
                dragTouch = touch
                if let frame = padItems.first(where: { $0.id == id && !$0.view.isHidden })?.view.frame {
                    dragOffset = CGPoint(x: point.x - frame.midX, y: point.y - frame.midY)
                }
                refreshPadSelection()
            }
            return
        }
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
        if editingPad {
            guard let t = dragTouch, touches.contains(t), let id = selectedPadId,
                  let base = baseFrames[id] else { return }
            let point = t.location(in: view)
            let center = CGPoint(x: point.x - dragOffset.x, y: point.y - dragOffset.y)
            updatePadEntry(id) { entry in
                entry["dx"] = Double((center.x - base.midX) / view.bounds.width)
                entry["dy"] = Double((center.y - base.midY) / view.bounds.height)
            }
            return
        }
        guard started, let t = primaryTouch, touches.contains(t) else { return }
        mouseAbs(t.location(in: view))
    }

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        if editingPad {
            if let t = dragTouch, touches.contains(t) { dragTouch = nil }
            return
        }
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
        if editingPad {
            if let t = dragTouch, touches.contains(t) { dragTouch = nil }
            return
        }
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
        stage("start tapped")
        guard let path = gamePath, !started else { stage("start ignored (no path or already started)"); return }
        stage("start: \(path)")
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
            self.stage("emu_set_game_size \(res.0)x\(res.1), talk \(self.prefs.talkRange)")
            emu_set_game_size(Int32(res.0), Int32(res.1))
            emu_set_talk_range(Int32(self.prefs.talkRange))
            var err = [CChar](repeating: 0, count: 512)
            self.stage("ios_emu_init...")
            let ok = ios_emu_init(path, saveDir, &err, 512)
            self.stage("ios_emu_init -> \(ok)")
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
                self.stage("building zip index...")
                DispatchQueue.main.async { self.statusLabel.text = "첫 실행 색인 만드는 중…" }
                emu_build_index()
                self.stage("zip index done")
            }
            self.stage("emu_start...")
            emu_start()
            self.stage("emu_start returned")
            GameFont.shared.importFromGame { [weak self] in
                self?.minimap.setNeedsDisplay()
            }
            DispatchQueue.main.async {
                self.stage("core running: minimap on, audio start")
                self.minimap.coreRunning = true
                self.logView.isHidden = true
                self.audio.start()
                self.stage("audio started")
                if self.prefs.mouseMode { emu_mouse_enable(1) }
                // Auto-resume: pick up where the last session left off.
                let loadAuto = self.prefs.autoResume || self.forceLoadAuto
                self.forceLoadAuto = false
                if loadAuto && FileManager.default.fileExists(atPath: self.autoURL.path) {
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
            if emu_ui_request() != 0 { loadNewestState() }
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
