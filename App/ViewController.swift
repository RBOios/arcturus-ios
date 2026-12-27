import UIKit
import UniformTypeIdentifiers
import Darwin

/// Game screen: GLView shows the game, AVAudioEngine plays the sound, and the
/// virtual pad is the Android VPad ported 1:1 (VPadView) — same controls,
/// layout, colours and labels, sending the same button ids a real pad does so
/// one mapping serves both. Around it: touch mouse, save-state slots, minimap
/// overlay, settings (Prefs), physical gamepad input with remapping, screen
/// orientation lock, game/user fonts, and restart/quit in the app menu (START).
/// With no game imported, the Android first-run screen (FirstRunView,
/// RetroMenu boxes) offers 불러오기, with only the pad's A/B over it; once a
/// game exists the app auto-starts into it. The slim import/start/menu/log
/// bar remains as the fallback when a stored game fails to initialise; once
/// the game is running it goes away and only a small fps/CPU readout remains.
final class ViewController: UIViewController, UIDocumentPickerDelegate {
    private let prefs = Prefs.shared
    private let glView = GLView()
    private let firstRunView = FirstRunView()
    private let vpad = VPadView()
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
    /// 1.3.29 auto trap prompt (Android GameActivity watch loop): a
    /// certainly-trapped status (3) held for 4 ticks of 0.25s opens
    /// the 끼임 탈출 confirm by itself, once until back on safe ground.
    private var trapTimer: Timer?
    private var trapStreak = 0
    private var trapPrompted = false
    /// tick() runs every 0.5s; count ticks so [perf] hits the log file
    /// every 5s, plus early when fps swings hard (scene changes).
    private var perfLogTicks = 0
    private var perfLogLastFps = -1.0
    private var started = false
    private var exitHandled = false
    private var userPaused = false
    /// Fast forward, Android-style: held and/or toggled (SELECT), the ffMode
    /// setting picks what the 배속 button itself does.
    private var ffHeld = false
    private var ffToggled = false
    private var ffOn: Bool { ffHeld || ffToggled }
    /// The game is running: the top bar is gone, START is the menu.
    private var overlayCompact = false
    /// No game to auto-start: the RetroMenu first-run screen is up, the pad
    /// shows only A/B, and A/B (touch, virtual, physical) answer it.
    private var showingFirstRun = false
    private var gameW = 640, gameH = 480

    // Stick values: virtual pad and physical pad, merged like Android
    // (whichever is pushed further wins, per axis).
    private var virtualLeft: (Float, Float) = (0, 0)
    private var virtualRight: (Float, Float) = (0, 0)
    private var physicalStickValue: (Float, Float, Float, Float) = (0, 0, 0, 0)

    private var restarting = false
    private var forceLoadAuto = false
    /// Full map over the stopped game (Android minimap.isFull): any
    /// button or screen tap closes it, the map button cycles on to off.
    private var fullMapOpen = false
    /// Quest journal sheet is up; the game stays paused under it.
    private var journalOpen = false
    /// Game saves are being exported/imported: input is ignored and the
    /// game stays paused until the folders have been swapped whole.
    private var transferring = false
    /// When the auto-resume state finished loading (Android v1.3.30):
    /// an error before the first frame or within 15s is treated as a
    /// broken auto state and the next launch skips it once.
    private var autoResumedAt: TimeInterval = 0
    private var gameShown = false
    /// An interrupted save swap could not be recovered at launch: do
    /// not start the game over a half-replaced Save folder.
    private var saveRecoveryFailed = false
    /// Which picker is up, so a save zip is never mistaken for a game.
    private enum PickerPurpose { case gameFolder, gameZip, saveImport }
    private var pickerPurpose: PickerPurpose = .gameZip

    private let stateQueue = DispatchQueue(label: "arct.state")
    private var osdFade: DispatchWorkItem?
    private var osdWidth: NSLayoutConstraint?
    /// "게임 데이터를 읽는 중…" over the black screen until the first
    /// frame (Android 1.3.4 startup hint).
    private let startupHint = UILabel()
    private var startupHintWork: DispatchWorkItem?
    /// Quitting: input is ignored while the final save runs; a failed
    /// save aborts the quit instead (Android 1.3.2).
    private var quitting = false
    /// One auto-save at a time (focus loss and backgrounding arrive
    /// together, Android queueAutoSave).
    private var savingAuto = false
    /// Latest save/load request; a slow earlier one must not report over
    /// a newer one (Android 1.3.4).
    private var stateGeneration = 0

    private var documents: URL {
        FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
    }
    private var gamePath: String? {
        get { UserDefaults.standard.string(forKey: "gamePath") }
        set { UserDefaults.standard.set(newValue, forKey: "gamePath") }
    }
    /// Folder games are not copied (1.2GB); like the user's other ports
    /// (twogios/RBOFFios) the picker opens the folder in place
    /// (asCopy: false) and a security-scoped bookmark keeps access across
    /// launches. The scoped URL stays open for the whole session.
    private var scopedGameURL: URL?
    private var gameFolderBookmark: Data? {
        get { UserDefaults.standard.data(forKey: "gameFolderBookmark") }
        set { UserDefaults.standard.set(newValue, forKey: "gameFolderBookmark") }
    }
    /// The imported game, if it is still there. A folder game resolves its
    /// bookmark first (starting scoped access once). Otherwise the stored
    /// path is absolute, and a sideload reinstall can move the app
    /// container, so fall back to the same file name under
    /// Documents/GameImport and remember that.
    private var resolvedGamePath: String? {
        if let data = gameFolderBookmark {
            if let scoped = scopedGameURL { return scoped.path }
            var stale = false
            if let url = try? URL(resolvingBookmarkData: data, options: [],
                                  relativeTo: nil, bookmarkDataIsStale: &stale),
               url.startAccessingSecurityScopedResource(),
               FileManager.default.fileExists(atPath: url.path) {
                scopedGameURL = url
                gamePath = url.path
                return url.path
            }
            // Bookmark dead (folder moved/deleted): fall through to the
            // stored path, then to the import screen.
        }
        guard let p = gamePath else { return nil }
        if FileManager.default.fileExists(atPath: p) { return p }
        let candidate = documents.appendingPathComponent("GameImport")
            .appendingPathComponent((p as NSString).lastPathComponent).path
        if FileManager.default.fileExists(atPath: candidate) {
            gamePath = candidate
            return candidate
        }
        return nil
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

        // Android layering: picture, minimap over it, pad above both. The
        // first-run boxes sit under the pad so its A/B stay visible and
        // tappable; touches that miss them fall through to the choice row.
        view.addSubview(minimap)
        firstRunView.frame = view.bounds
        firstRunView.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        firstRunView.isHidden = true
        firstRunView.onImport = { [weak self] in
            guard let self, self.showingFirstRun, self.presentedViewController == nil else { return }
            self.importGame()
        }
        view.addSubview(firstRunView)
        showingFirstRun = resolvedGamePath == nil
        vpad.frame = view.bounds
        vpad.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        view.addSubview(vpad)
        stage("glview+vpad")
        buildTopBar()
        wirePad()
        stage("pad built")
        buildOSD()
        stage("fonts")
        GameFont.shared.registerBundled()
        GameFont.shared.loadCached()
        GameFont.shared.refreshUserFont()
        firstRunView.reloadFont()
        stage("gamepad")
        wireGamepad()
        stage("settings")
        applySettings()
        refreshStatus()
        stage("ready, waiting for game")
        // Like Android: once a game has been imported, launching the app
        // goes straight into it (auto-resume picks up where it left off).
        // With no game, the first-run screen is already up instead.
        // An import interrupted mid-swap is put back before any save is
        // opened (Android onCreate SaveTransfer.recover).
        do {
            try SaveTransfer.recover(cur: SaveTransfer.gameSaves(documents: documents),
                                     old: SaveTransfer.importBackup(documents: documents))
        } catch {
            saveRecoveryFailed = true
            stage("save recovery failed: \(error)")
            DispatchQueue.main.async { [weak self] in
                let alert = UIAlertController(
                    title: "게임 세이브",
                    message: "세이브 복구에 실패했습니다. 저장 공간을 확인하고 앱을 다시 열어 주세요.",
                    preferredStyle: .alert)
                alert.addAction(UIAlertAction(title: "닫기", style: .default))
                self?.presentMenuSized(alert, animated: true)
            }
        }
        refreshOverlay()
        if resolvedGamePath != nil && !saveRecoveryFailed {
            stage("auto-start: game already imported")
            overlayCompact = true
            refreshOverlay()
            startGame()
        }
        glView.onFirstFrame = { [weak self] in self?.hideStartupHint() }
        timer = Timer.scheduledTimer(withTimeInterval: 0.5, repeats: true) { [weak self] _ in self?.tick() }
        trapTimer = Timer.scheduledTimer(withTimeInterval: 0.25, repeats: true) { [weak self] _ in self?.trapTick() }

        NotificationCenter.default.addObserver(self, selector: #selector(willResignActive),
                                               name: UIApplication.willResignActiveNotification, object: nil)
        NotificationCenter.default.addObserver(self, selector: #selector(didBecomeActive),
                                               name: UIApplication.didBecomeActiveNotification, object: nil)
    }

    override func viewDidLayoutSubviews() {
        super.viewDidLayoutSubviews()
        firstRunView.frame = view.bounds
        vpad.frame = view.bounds
        vpad.layoutInset = view.safeAreaInsets
        vpad.layoutIfNeeded()
        glView.pictureTop = view.safeAreaInsets.top
        refreshSpeechSize()
        // Status messages stay clear of the shoulder row (Android
        // statusInset): cap the OSD width between the top pills.
        let inset = vpad.isHidden ? 0 : vpad.statusInset()
        osdWidth?.constant = max(120, view.bounds.width - 2 * inset - 16)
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
        // Small readout, top centre, clear of the shoulder row; the only
        // overlay left once the game is running.
        perfLabel.font = .monospacedDigitSystemFont(ofSize: 11, weight: .semibold)
        perfLabel.textColor = UIColor(white: 1, alpha: 0.85)
        perfLabel.textAlignment = .center
        perfLabel.backgroundColor = UIColor(white: 0, alpha: 0.35)
        perfLabel.layer.cornerRadius = 6
        perfLabel.clipsToBounds = true
        // Long-pressing the readout opens the app menu too: a fallback
        // route to the settings and log sharing if START ever fails.
        perfLabel.isUserInteractionEnabled = true
        perfLabel.addGestureRecognizer(UILongPressGestureRecognizer(
            target: self, action: #selector(perfLongPressed(_:))))
        perfLabel.text = " fps - · CPU - "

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

        // The menu button lives outside the bar: before the game starts it is
        // the menu entry, while running START takes over and this only shows
        // when the virtual pad is hidden (physical pad / pad off), so the
        // menu — and log sharing inside it — is always reachable.
        menuButton.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(menuButton)
        let buttons = UIStackView(arrangedSubviews: [importButton, startButton, logButton])
        buttons.axis = .horizontal
        buttons.spacing = 8
        let bar = UIStackView(arrangedSubviews: [statusLabel, buttons])
        bar.axis = .horizontal
        bar.spacing = 12
        bar.alignment = .center
        bar.backgroundColor = UIColor(white: 0, alpha: 0.45)
        bar.isLayoutMarginsRelativeArrangement = true
        bar.layoutMargins = UIEdgeInsets(top: 6, left: 12, bottom: 6, right: 12)
        bar.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(bar)
        topBar = bar
        perfLabel.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(perfLabel)

        logView.isEditable = false
        logView.font = .monospacedSystemFont(ofSize: 11, weight: .regular)
        logView.textColor = .white
        logView.backgroundColor = UIColor(white: 0, alpha: 0.6)
        logView.isHidden = false  // boot log until the game starts; toggle with the log button
        logView.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(logView)

        NSLayoutConstraint.activate([
            menuButton.topAnchor.constraint(equalTo: view.safeAreaLayoutGuide.topAnchor, constant: 6),
            menuButton.trailingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.trailingAnchor, constant: -8),
            bar.topAnchor.constraint(equalTo: view.safeAreaLayoutGuide.topAnchor),
            bar.leadingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.leadingAnchor),
            bar.trailingAnchor.constraint(equalTo: menuButton.leadingAnchor, constant: -8),
            perfLabel.topAnchor.constraint(equalTo: view.safeAreaLayoutGuide.topAnchor, constant: 4),
            perfLabel.centerXAnchor.constraint(equalTo: view.centerXAnchor),
            logView.topAnchor.constraint(equalTo: bar.bottomAnchor, constant: 4),
            logView.leadingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.leadingAnchor, constant: 8),
            logView.trailingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.trailingAnchor, constant: -8),
            logView.heightAnchor.constraint(equalToConstant: 180),
        ])
    }

    @objc private func toggleLog() { logView.isHidden.toggle() }

    @objc private func perfLongPressed(_ g: UILongPressGestureRecognizer) {
        if g.state == .began && !showingFirstRun { openMenu() }
    }

    /// Once the game runs, the import/start/log bar goes away (START opens
    /// the menu, log sharing is inside it) and only the small fps/CPU
    /// readout stays. The menu button returns only while the pad is hidden.
    /// On the first-run screen everything but the boxes (and the pad's A/B)
    /// is hidden, as on Android.
    private func refreshOverlay() {
        firstRunView.isHidden = !showingFirstRun
        topBar?.isHidden = overlayCompact || showingFirstRun
        menuButton.isHidden = showingFirstRun || (overlayCompact && !vpad.isHidden)
        perfLabel.isHidden = showingFirstRun
        if overlayCompact || showingFirstRun { logView.isHidden = true }
    }

    /// Enter/leave the first-run screen and resync pad + overlay.
    private func setFirstRun(_ on: Bool) {
        showingFirstRun = on
        updateVpad()
        refreshOverlay()
    }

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
        let width = osdLabel.widthAnchor.constraint(lessThanOrEqualToConstant: 600)
        osdWidth = width
        NSLayoutConstraint.activate([
            osdLabel.centerXAnchor.constraint(equalTo: view.centerXAnchor),
            osdLabel.topAnchor.constraint(equalTo: view.safeAreaLayoutGuide.topAnchor, constant: 64),
            width,
            osdLabel.widthAnchor.constraint(lessThanOrEqualTo: view.widthAnchor, multiplier: 0.85),
        ])
        startupHint.text = "게임 데이터를 읽는 중…"
        startupHint.font = .systemFont(ofSize: 16)
        startupHint.textColor = UIColor(red: 1, green: 0xE4 / 255, blue: 0x9C / 255, alpha: 1)
        startupHint.backgroundColor = UIColor(red: 0x10 / 255, green: 0x0E / 255,
                                              blue: 0x09 / 255, alpha: 0xE6 / 255)
        startupHint.textAlignment = .center
        startupHint.isHidden = true
        startupHint.isUserInteractionEnabled = false
        startupHint.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(startupHint)
        NSLayoutConstraint.activate([
            startupHint.centerXAnchor.constraint(equalTo: view.centerXAnchor),
            startupHint.centerYAnchor.constraint(equalTo: view.centerYAnchor),
            startupHint.widthAnchor.constraint(greaterThanOrEqualToConstant: 240),
            startupHint.heightAnchor.constraint(equalToConstant: 48),
        ])
    }

    /// Shown only if the first frame takes a while (first decompression
    /// on the interpreter); hidden by GLView.onFirstFrame.
    private func scheduleStartupHint() {
        startupHintWork?.cancel()
        let work = DispatchWorkItem { [weak self] in
            guard let self, self.started, !self.quitting else { return }
            self.startupHint.isHidden = false
        }
        startupHintWork = work
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.6, execute: work)
    }
    private func hideStartupHint() {
        startupHintWork?.cancel()
        startupHintWork = nil
        startupHint.isHidden = true
    }

    /// Dialogue text size + pad bounds to the core (Android
    /// refreshPicture -> Native.setSpeechSize): the percent and the
    /// visible controls as x0,y0,x1,y1 boxes in game coordinates, so
    /// dialogue keeps clear of the pad instead of the pad fading over
    /// it. 1.3.28: at 100% the boxes are sent only when the 대사창
    /// setting asks for redraw-avoiding-buttons; with the original-box
    /// setting an empty bounds keeps the game's own dialogue box. Above
    /// 100% the boxes always go. Called on every layout (picture or pad
    /// moved, rotated, custom placement) and from applySettings
    /// (percent, pad size/visibility changed), like Android's layout
    /// listeners plus the settings adjust. Unconditional on `started`,
    /// as on Android: the core just stores it until dialogue is drawn.
    private func refreshSpeechSize() {
        let pic = glView.pictureRect()
        guard pic.width > 0, pic.height > 0 else { return }
        let percent = prefs.textSize(speech: true)
        let bounds = percent <= 100 && !prefs.speechAvoid
            ? [Int32]()
            : vpad.readingBounds(picture: pic, gameW: gameW, gameH: gameH)
        // A non-nil pointer even with no boxes (pad hidden), like the
        // fixed stack array in Android's glue.
        var boxes = bounds.isEmpty ? [Int32(0)] : bounds
        gfx_speech_size(Int32(percent), &boxes,
                        Int32(bounds.count / 4))
    }

    /// Menu text size (Android 1.3.14 RetroMenu.setTextPercent). The iOS
    /// menu is the START action sheet and the sheets under it (settings,
    /// slots, journal, button settings), not a RetroMenu panel, so the
    /// percent maps to the nearest Dynamic Type category and is forced
    /// on each presented sheet; their labels follow it through
    /// adjustsFontForContentSizeCategory. 100% is the default category,
    /// so this is absolute like Android's, not relative to the system
    /// text size. The first-run boxes stay at 100%, as Android's
    /// MainActivity menu does.
    private var menuContentSizeCategory: UIContentSizeCategory {
        switch prefs.textIndex(speech: false) {
        case 1: return .extraLarge            // 115%
        case 2: return .extraExtraExtraLarge  // 130%
        case 3: return .accessibilityMedium   // 150%
        default: return .large                // 100%
        }
    }
    private func applyMenuTextSize(to vc: UIViewController) {
        let category = menuContentSizeCategory
        if #available(iOS 17.0, *) {
            vc.traitOverrides.preferredContentSizeCategory = category
        } else {
            setOverrideTraitCollection(
                UITraitCollection(preferredContentSizeCategory: category), forChild: vc)
        }
    }
    /// Present a menu sheet at the menu text size.
    private func presentMenuSized(_ vc: UIViewController, animated: Bool = true) {
        applyMenuTextSize(to: vc)
        present(vc, animated: animated)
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

    // MARK: - Virtual pad (Android VPad)
    // The pad sends the same button ids a physical pad does, so the button
    // settings apply to both (Android padKey -> dispatchKeyEvent -> keymap).

    private func wirePad() {
        vpad.onKey = { [weak self] id, down in self?.padKey(id, down: down) }
        vpad.onStick = { [weak self] x, y in
            guard let self else { return }
            self.virtualRight = (x, y)
            self.sendSticks()
        }
        vpad.onLeftStick = { [weak self] x, y in
            guard let self else { return }
            self.virtualLeft = (x, y)
            self.sendSticks()
        }
        vpad.setSize(prefs.padSize)
        vpad.setOpacity(prefs.padOpacity)
        vpad.setLeftStick(prefs.leftStick)
        spareLabels()
        updateVpad()
    }

    private func padKey(_ id: String, down: Bool) {
        // First run: the virtual A/B answer the boxes themselves, whatever
        // the button settings make them do in the game.
        if showingFirstRun {
            if down { firstRunKey(id) }
            return
        }
        // START always reaches the menu even if a saved map has no entry
        // for it (maps saved before it joined the defaults): without it
        // the settings and log sharing inside the menu are unreachable.
        guard let action = prefs.gamepadMap[id] ?? (id == "start" ? PadAction.menu : nil)
        else { return }
        gamepadAction(action, down: down)
    }

    /// A 결정 (불러오기) / B 종료 on the first-run screen.
    private func firstRunKey(_ id: String) {
        guard showingFirstRun, presentedViewController == nil else { return }
        if id == "a" || id == "enter" || id == "keypadEnter" {
            importGame()
        } else if id == "b" {
            stage("first-run: B quit")
            quitApp(saveFirst: false)
        }
    }

    /// The shoulder/spare pills are named after what the button settings
    /// make them do (Android spareLabels/shortName).
    private func spareLabels() {
        let ids = ["l2", "r2", "s1", "s2", "s3", "s4"]
        let dflt = ["L2", "R2", "S1", "S2", "S3", "S4"]
        for (id, d) in zip(ids, dflt) {
            vpad.setLabel(id, ViewController.shortName(prefs.gamepadMap[id], d))
        }
    }
    private static func shortName(_ a: Int?, _ dflt: String) -> String {
        guard let a else { return dflt }
        switch a {
        case PadAction.minimap: return "지도"
        case PadAction.fullmap: return "전체"
        case PadAction.journal: return "일지"
        case PadAction.ff, PadAction.ffToggle: return "배속"
        case PadAction.menu: return "메뉴"
        case PadAction.qsave: return "저장"
        case PadAction.qload: return "불러"
        case PadAction.mouse: return "마우스"
        case PadAction.slotPrev: return "슬롯-"
        case PadAction.slotNext: return "슬롯+"
        default: break
        }
        switch a - 100 {
        case 4: return "결정"
        case 5: return "취소"
        case 19, 14: return "일기"
        case 10: return "클릭"
        case 11: return "우클릭"
        case 13: return "F1"
        case 15: return "목표-"
        case 16: return "목표+"
        case 17: return "지역도"
        case 18: return "Space"
        case 12: return "ESC"
        default: return dflt
        }
    }

    /// Auto: shown only while no gamepad is connected (Android updateVpad).
    /// On the first-run screen only A/B show, unless a physical pad is
    /// connected to answer with instead.
    private func updateVpad() {
        vpad.firstRunMode = showingFirstRun
        let show = showingFirstRun
            ? !GamepadManager.shared.isConnected
            : vpad.isEditing || prefs.padMode == 1 ||
              (prefs.padMode == 0 && !GamepadManager.shared.isConnected)
        vpad.isHidden = !show
        if showingFirstRun && show {
            vpad.alpha = 1
        } else if !vpad.isEditing {
            vpad.alpha = CGFloat(prefs.padOpacity) / 100
        }
        if !show {
            vpad.releaseAll()
            virtualLeft = (0, 0)
            virtualRight = (0, 0)
            if started { emu_pad_release() }
        }
        refreshOverlay()
        view.setNeedsLayout()
    }

    private func sendSticks() {
        // Whichever stick is pushed further wins, per axis (Android).
        func pick(_ v: Float, _ p: Float) -> Float { abs(v) > abs(p) ? v : p }
        if started {
            emu_pad_sticks(pick(virtualLeft.0, physicalStickValue.0),
                           pick(virtualLeft.1, physicalStickValue.1),
                           pick(virtualRight.0, physicalStickValue.2),
                           pick(virtualRight.1, physicalStickValue.3))
        }
    }

    /// Fast forward on/off from held + toggled, with the button lit and
    /// showing the speed while it runs (Android updateFf).
    private func updateFF() {
        if started { emu_set_speed(ffOn ? Double(prefs.ffSpeed) : 1) }
        for (id, action) in prefs.gamepadMap where action == PadAction.ff || action == PadAction.ffToggle {
            vpad.setLit(id, ffOn, "▶\(prefs.ffSpeed)배")
        }
    }
    private func toggleMouse() {
        prefs.mouseMode.toggle()
        if started { emu_mouse_enable(prefs.mouseMode ? 1 : 0) }
        showOSD(prefs.mouseMode ? "스틱으로 포인터 조작: 켜짐" : "스틱으로 포인터 조작: 꺼짐")
    }

    /// Minimap placement, Android MiniMap.onDraw: a square at the top right
    /// of the picture, about a third of its height, below the shoulder row
    /// and above START so it never covers a pad button.
    private func layoutMinimap() {
        let pic = glView.pictureRect()
        guard pic.width > 0, pic.height > 0 else { return }
        if fullMapOpen {
            // The whole map over the picture (Android MiniMap full box).
            // Upright screens grow it below the picture, down to the pad
            // controls, at most 5:4 of the picture width (1.3.2).
            var frame = pic.insetBy(dx: 8, dy: 8)
            if view.bounds.height > view.bounds.width {
                let bottom = !vpad.isHidden ? vpad.controlsTop() : view.bounds.height
                let height = max(pic.height, min(bottom - pic.minY, pic.width * 5 / 4))
                frame = CGRect(x: pic.minX + 8, y: pic.minY + 8,
                               width: max(1, pic.width - 16), height: max(1, height - 16))
            }
            minimap.frame = frame
            return
        }
        var size = min(pic.height * 0.36, min(pic.width * 0.3, 220))
        let m: CGFloat = 8
        let right = pic.maxX - m
        var top = pic.minY + m
        if !vpad.isHidden {
            top = max(top, vpad.topRowBottom() + m)
            size = max(60, min(size, vpad.rightColumnTop() - m - top))
        }
        minimap.frame = CGRect(x: right - size, y: top, width: size, height: size)
    }

    // MARK: - Settings

    private func applySettings() {
        glView.aspectMode = prefs.aspect
        glView.linearFilter = prefs.filter == 1
        glView.placeTop = prefs.place == 1
        glView.gameSize = CGSize(width: gameW, height: gameH)
        minimap.isHidden = !prefs.minimap && !fullMapOpen
        minimap.rotate = prefs.minimapRotate == 1
        minimap.zoom = prefs.minimapZoom
        minimap.setNeedsDisplay()
        vpad.setSize(prefs.padSize)
        vpad.setOpacity(prefs.padOpacity)
        vpad.setLeftStick(prefs.leftStick)
        spareLabels()
        updateVpad()
        applyOrientation()
        if !prefs.leftStick && virtualLeft != (0, 0) {
            // Don't leave the left stick stuck when it is swapped for the cross.
            virtualLeft = (0, 0); sendSticks()
        }
        updateFF()
        if started {
            emu_set_scale(Int32(prefs.scale))
            emu_set_talk_range(Int32(prefs.talkRange))
            emu_set_volumes(Float(prefs.bgmVol) / 10, Float(prefs.seVol) / 10)
            emu_pad_speed([Float(260), 420, 680][min(2, max(0, prefs.cursorSpeed))])
            emu_mouse_enable(prefs.mouseMode ? 1 : 0)
        }
        // Text sizes (1.3.14): the dialogue percent/bounds go to the core
        // now (pad size or visibility may have just changed too), and a
        // menu sheet already up (the settings sheet itself) rescales.
        refreshSpeechSize()
        if let presented = presentedViewController {
            applyMenuTextSize(to: presented)
        }
        view.setNeedsLayout()
    }

    // MARK: - Map cycle / full map / quest journal (Android v1.3.0)

    /// One place decides whether the core runs: the user's pause, the
    /// full map, the journal, a save transfer and the pad editor each
    /// hold it stopped (Android setPause call sites).
    private func updatePause() {
        if started {
            emu_set_pause(userPaused || fullMapOpen || journalOpen
                          || transferring || vpad.isEditing ? 1 : 0)
        }
    }

    private func releaseInput() {
        pressWork?.cancel()
        releaseWork?.cancel()
        if started {
            emu_pad_release()
            emu_mouse_button(0, 0)
            emu_mouse_button(1, 0)
        }
        primaryTouch = nil
        touchRight = false
        vpad.releaseAll()
        ffHeld = false
        updateFF()
        virtualLeft = (0, 0)
        virtualRight = (0, 0)
        physicalStickValue = (0, 0, 0, 0)
    }

    private func setMinimap(_ on: Bool) {
        prefs.minimap = on
        minimap.isHidden = !on && !fullMapOpen
        showOSD(on ? "미니맵: 켜짐" : "미니맵: 꺼짐")
        view.setNeedsLayout()
    }

    /// The map button: off, the small map, the whole map, off again
    /// (where there is no whole map to show, on and off). Android nextMap.
    private func nextMap() {
        if fullMapOpen {
            closeFullMap()
            setMinimap(false)
        } else if !prefs.minimap {
            setMinimap(true)
        } else if started && minimap.onField() {
            openFullMap()
        } else {
            setMinimap(false)
        }
    }

    /// The whole map over the stopped game, until any button or touch.
    /// Closing returns to whatever map display was there before (the
    /// minimap preference), Android openFullMap/closeFullMap.
    private func openFullMap() {
        guard started else { showOSD("게임이 실행 중이 아니야"); return }
        guard !fullMapOpen, !transferring else { return }
        guard minimap.onField() else {
            showOSD("전체 지도는 걸어다닐 때 볼 수 있습니다")
            return
        }
        releaseInput()
        fullMapOpen = true
        minimap.isHidden = false
        minimap.setFull(true)
        layoutMinimap()
        updatePause()
    }

    private func closeFullMap() {
        guard fullMapOpen else { return }
        fullMapOpen = false
        minimap.setFull(false)
        minimap.isHidden = !prefs.minimap
        layoutMinimap()
        updatePause()
    }

    private func openJournal() {
        guard started else { showOSD("게임이 실행 중이 아니야"); return }
        guard !journalOpen, !transferring, !fullMapOpen else { return }
        releaseInput()
        journalOpen = true
        updatePause()
        // Present on the next runloop turn, like the menu: a pad button
        // arrives inside the pad's touchesBegan.
        DispatchQueue.main.async { [weak self] in
            guard let self, self.journalOpen, self.presentedViewController == nil else {
                self?.journalOpen = false
                self?.updatePause()
                return
            }
            let vc = JournalViewController()
            vc.load = { [weak self] in self?.readJournalPage()
                ?? JournalViewController.page(from: nil) }
            vc.onClose = { [weak self] in
                self?.journalOpen = false
                self?.updatePause()
            }
            self.presentMenuSized(UINavigationController(rootViewController: vc), animated: true)
        }
    }

    private func readJournalPage() -> JournalViewController.Page {
        var buf = [CChar](repeating: 0, count: 32768)
        let n = Int(emu_quest_journal(&buf, Int32(buf.count)))
        guard n > 0 else { return JournalViewController.page(from: nil) }
        let bytes = buf[0..<min(n, buf.count)].map { UInt8(bitPattern: $0) }
        return JournalViewController.page(from: CoreText.decodeCP949(bytes))
    }

    // MARK: - Game save export / import (Android TransferPage)
    // Only the saves made in the game itself; the app's quick saves and
    // auto save never enter the zip. Import replaces the whole Save
    // folder, keeping the replaced set for one undo.

    private func openSaveTransfer() {
        guard !transferring, !fullMapOpen else { return }
        let sheet = UIAlertController(
            title: "게임 세이브 내보내기·가져오기",
            message: "여관 등 게임 안에서 저장한 세이브만 옮깁니다.\n(앱의 빠른 저장과 자동 저장은 들어가지 않습니다)",
            preferredStyle: .actionSheet)
        sheet.addAction(UIAlertAction(title: "내보내기 (zip 파일로 공유)", style: .default) { [weak self] _ in
            self?.exportSaves()
        })
        sheet.addAction(UIAlertAction(title: "가져오기 (zip 파일 고르기)", style: .default) { [weak self] _ in
            self?.pickSaveZip()
        })
        var isDir: ObjCBool = false
        let backup = SaveTransfer.importBackup(documents: documents)
        if FileManager.default.fileExists(atPath: backup.path, isDirectory: &isDir), isDir.boolValue {
            sheet.addAction(UIAlertAction(title: "마지막 가져오기 되돌리기", style: .default) { [weak self] _ in
                self?.confirmReplace(title: "가져오기 전 세이브로 되돌릴까요?",
                                     what: "지금 세이브 전체가 이전 것으로 바뀝니다",
                                     go: "되돌리기", next: backup, undo: true)
            })
        }
        sheet.addAction(UIAlertAction(title: "취소", style: .cancel))
        anchorPopover(sheet)
        presentMenuSized(sheet, animated: true)
    }

    /// A line to read and close; the game resumes when it is dismissed.
    private func saveNote(_ message: String) {
        let alert = UIAlertController(title: "게임 세이브", message: message,
                                      preferredStyle: .alert)
        alert.addAction(UIAlertAction(title: "닫기", style: .default) { [weak self] _ in
            self?.transferring = false
            self?.updatePause()
        })
        anchorPopover(alert)
        DispatchQueue.main.async { [weak self] in self?.presentMenuSized(alert, animated: true) }
    }

    /// Wait until the emulation thread is really stopped before
    /// touching save files (Android v1.3.30 emu_wait_paused).
    private func waitPausedForTransfer() -> String? {
        guard started else { return nil }
        return emu_wait_paused(5000) != 0 ? nil
            : "게임을 멈추지 못했습니다. 잠시 후 다시 시도해 주세요"
    }

    private func beginTransfer() {
        releaseInput()
        transferring = true
        updatePause()
        showOSD("게임 세이브를 옮기는 중…")
    }

    private func exportSaves() {
        guard started else { showOSD("게임이 실행 중이 아니야"); return }
        guard !transferring else { return }
        beginTransfer()
        let stamp = DateFormatter()
        stamp.dateFormat = "yyyyMMdd_HHmm"
        let zipURL = FileManager.default.temporaryDirectory
            .appendingPathComponent("arcturus_save_\(stamp.string(from: Date())).zip")
        let savesDir = SaveTransfer.gameSaves(documents: documents)
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            var failure: String? = self?.waitPausedForTransfer()
            do {
                if failure != nil { throw SaveTransfer.Problem(message: failure!) }
                _ = try SaveTransfer.export(
                    get: { name in
                        // A file as the game sees it, its own saves too.
                        var out: UnsafeMutablePointer<UInt8>?
                        let n = emu_game_file("save/" + name, &out)
                        guard n >= 0, let out else { return nil }
                        defer { free(out) }
                        return Data(bytes: out, count: Int(n))
                    },
                    time: { name in
                        (try? FileManager.default.attributesOfItem(
                            atPath: savesDir.appendingPathComponent(name).path))?[.modificationDate] as? Date
                    },
                    to: zipURL)
            } catch let e as SaveTransfer.Problem {
                failure = e.message
            } catch {
                failure = "실패했습니다. 저장 공간과 파일을 확인해 주세요"
            }
            DispatchQueue.main.async {
                guard let self else { return }
                if let failure {
                    try? FileManager.default.removeItem(at: zipURL)
                    self.saveNote(failure)
                    return
                }
                let share = UIActivityViewController(activityItems: [zipURL],
                                                     applicationActivities: nil)
                share.completionWithItemsHandler = { [weak self] _, _, _, _ in
                    try? FileManager.default.removeItem(at: zipURL)
                    self?.transferring = false
                    self?.updatePause()
                }
                self.anchorPopover(share)
                self.present(share, animated: true)
            }
        }
    }

    private func pickSaveZip() {
        pickerPurpose = .saveImport
        let picker = UIDocumentPickerViewController(
            forOpeningContentTypes: [.zip, .archive], asCopy: true)
        picker.delegate = self
        picker.allowsMultipleSelection = false
        present(picker, animated: true)
    }

    /// The picked zip is checked into the staging folder first; only a
    /// whole, valid set reaches the confirmation (Android readImport).
    private func stageImport(_ src: URL) {
        guard !transferring else { return }
        beginTransfer()
        let stage = SaveTransfer.importStage(documents: documents)
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            var count = 0
            var failure: String? = self?.waitPausedForTransfer()
            do {
                if failure != nil { throw SaveTransfer.Problem(message: failure!) }
                count = try SaveTransfer.stage(zip: src, stage: stage)
            } catch let e as SaveTransfer.Problem {
                failure = e.message
            } catch {
                failure = "실패했습니다. 저장 공간과 파일을 확인해 주세요"
            }
            if failure != nil { SaveTransfer.delete(stage) }
            DispatchQueue.main.async {
                guard let self else { return }
                if let failure {
                    self.saveNote(failure)
                    return
                }
                self.confirmReplace(title: "세이브 \(count)개를 가져올까요?",
                                    what: "지금 있는 게임 세이브 전체가 가져온 것으로 바뀝니다",
                                    go: "가져오기", next: stage, undo: false)
            }
        }
    }

    /// Default choice is cancel (Android ReplacePage sel = cancel row):
    /// cancel is the cancel-style action and comes first.
    private func confirmReplace(title: String, what: String, go: String,
                                next: URL, undo: Bool) {
        if !transferring { beginTransfer() }
        let alert = UIAlertController(
            title: title,
            message: what + "\n게임의 저장·불러오기 창이 열려 있으면 먼저 닫아 주세요.\n(바뀌기 전 세이브는 이 메뉴에서 되돌릴 수 있습니다)",
            preferredStyle: .alert)
        alert.addAction(UIAlertAction(title: "취소", style: .cancel) { [weak self] _ in
            if !undo { SaveTransfer.delete(next) }   // the staged import
            self?.transferring = false
            self?.updatePause()
        })
        alert.addAction(UIAlertAction(title: go, style: .destructive) { [weak self] _ in
            self?.replaceSaves(next: next, undo: undo)
        })
        anchorPopover(alert)
        DispatchQueue.main.async { [weak self] in self?.presentMenuSized(alert, animated: true) }
    }

    private func replaceSaves(next: URL, undo: Bool) {
        let cur = SaveTransfer.gameSaves(documents: documents)
        let old = SaveTransfer.importBackup(documents: documents)
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            var failure: String? = self?.waitPausedForTransfer()
            do {
                if failure != nil { throw SaveTransfer.Problem(message: failure!) }
                try SaveTransfer.swap(cur: cur, next: next, old: old)
            } catch let e as SaveTransfer.Problem {
                failure = e.message
            } catch {
                failure = "실패했습니다. 저장 공간과 파일을 확인해 주세요"
            }
            DispatchQueue.main.async {
                guard let self else { return }
                self.saveNote(failure ?? (undo
                    ? "가져오기 전 세이브로 되돌렸습니다"
                    : "가져왔습니다. 게임의 '불러오기'에서 고르세요"))
            }
        }
    }

    // MARK: - Menu / slots / settings screens

    @objc private func openMenu() {
        // Present on the next main-runloop turn: START arrives inside the
        // pad's touchesBegan, and presenting mid-touch can be dropped.
        DispatchQueue.main.async { [weak self] in self?.presentMenu() }
    }

    private func presentMenu() {
        guard presentedViewController == nil, !vpad.isEditing, !transferring, !fullMapOpen else { return }
        let sheet = UIAlertController(title: "메뉴", message: nil, preferredStyle: .actionSheet)
        sheet.addAction(UIAlertAction(title: "퀘스트 일지", style: .default) { [weak self] _ in
            self?.openJournal()
        })
        sheet.addAction(UIAlertAction(title: "전체 지도", style: .default) { [weak self] _ in
            self?.openFullMap()
        })
        // 1.3.28 끼임 탈출, right after 전체 지도. The status is read
        // once as the menu is built and carried into the confirm sheet,
        // as on Android; off a field the item is disabled.
        let unstuck = started ? Int(emu_unstuck_status()) : 0
        let unstuckAction = UIAlertAction(
            title: unstuck <= 0 ? "끼임 탈출 (필드에서만)"
                : unstuck >= 2 ? "끼임 탈출 (갇힘 감지)" : "끼임 탈출",
            style: .default) { [weak self] _ in
            self?.confirmUnstuck(status: unstuck)
        }
        unstuckAction.isEnabled = unstuck > 0
        sheet.addAction(unstuckAction)
        sheet.addAction(UIAlertAction(title: "빠른 저장 (슬롯 \(prefs.slot))", style: .default) { [weak self] _ in
            self?.saveState(slot: self?.prefs.slot ?? 1)
        })
        sheet.addAction(UIAlertAction(title: "빠른 불러오기 (슬롯 \(prefs.slot))", style: .default) { [weak self] _ in
            self?.loadState(slot: self?.prefs.slot ?? 1)
        })
        sheet.addAction(UIAlertAction(title: "저장 슬롯", style: .default) { [weak self] _ in
            self?.openSlots()
        })
        sheet.addAction(UIAlertAction(title: "게임 세이브 내보내기·가져오기", style: .default) { [weak self] _ in
            self?.openSaveTransfer()
        })
        sheet.addAction(UIAlertAction(title: userPaused ? "계속하기" : "일시정지", style: .default) { [weak self] _ in
            guard let self else { return }
            self.userPaused.toggle()
            self.updatePause()
            self.showOSD(self.userPaused ? "일시정지" : "계속하기")
        })
        sheet.addAction(UIAlertAction(title: prefs.minimap ? "미니맵 끄기" : "미니맵 켜기", style: .default) { [weak self] _ in
            self?.setMinimap(!(self?.prefs.minimap ?? true))
        })
        sheet.addAction(UIAlertAction(
            title: prefs.cheatsOn ? "치트 (사용 중)" : "치트",
            style: .default) { [weak self] _ in
            self?.openCheats()
        })
        sheet.addAction(UIAlertAction(title: "설정", style: .default) { [weak self] _ in
            self?.openSettings()
        })
        sheet.addAction(UIAlertAction(title: "게임 파일 바꾸기", style: .default) { [weak self] _ in
            self?.changeGame()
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
        anchorPopover(sheet)
        presentMenuSized(sheet, animated: true)
    }

    /// Popovers anchor to START (or the menu button when the pad is hidden);
    /// a hidden source view would misplace or crash on iPad.
    private func anchorPopover(_ vc: UIViewController) {
        vc.popoverPresentationController?.sourceView = view
        vc.popoverPresentationController?.sourceRect =
            overlayCompact && !vpad.isHidden ? vpad.controlRect(9) : menuButton.frame
    }

    private func shareLog() {
        let url = documents.appendingPathComponent("arctport.log")
        stage("share log")
        let vc = UIActivityViewController(activityItems: [url], applicationActivities: nil)
        anchorPopover(vc)
        present(vc, animated: true)
    }

    private func openCheats() {
        let vc = CheatViewController(style: .insetGrouped)
        vc.started = started
        presentMenuSized(UINavigationController(rootViewController: vc), animated: true)
    }

    /// 1.3.29 끼임 탈출 watch: free movement only, status 3 (certainly
    /// trapped in the void / off the map / deep in a wall) for about a
    /// second opens the confirm without the menu. Dismissing it with
    /// 나중에 does not re-open until the party is back on safe ground
    /// (status 1) and trapped again.
    private func trapTick() {
        guard started, !userPaused, !quitting, !restarting, !transferring,
              !fullMapOpen, !journalOpen, !vpad.isEditing,
              presentedViewController == nil, emu_exited() == 0 else {
            trapStreak = 0
            return
        }
        let ust = Int(emu_unstuck_status())
        if ust == 3 {
            if !trapPrompted {
                trapStreak += 1
                if trapStreak >= 4 {
                    trapPrompted = true
                    trapStreak = 0
                    releaseInput()
                    emu_set_pause(1)
                    confirmUnstuck(status: ust, auto: true)
                }
            }
        } else {
            trapStreak = 0
            if ust == 1 { trapPrompted = false }
        }
    }

    /// 끼임 탈출 confirm (Android UnstuckPage): the move is the
    /// preferred action only when stuck was detected; otherwise 취소
    /// is the default, so a stray tap cannot teleport the party. The
    /// auto prompt pauses the game under it and calls the dismiss
    /// action 나중에 instead of 취소.
    private func confirmUnstuck(status: Int, auto: Bool = false) {
        let alert = UIAlertController(
            title: "끼임 탈출",
            message: (status >= 2
                ? "이동할 수 없는 구역에 갇혀 있습니다."
                : "벽이나 지형에 끼였을 때 가까운 안전한 길로 옮깁니다.")
                + "\n현재 지도의 가까운 입구 근처 길로 이동할까요?",
            preferredStyle: .alert)
        let move = UIAlertAction(title: "안전한 길로 이동", style: .default) { [weak self] _ in
            guard let self else { return }
            let r = emu_request_unstuck()
            self.trapPrompted = false
            self.trapStreak = 0
            if auto { self.updatePause() }
            self.showOSD(r > 0 ? "가까운 안전한 길로 이동했습니다"
                                : "지금은 이동할 수 없습니다")
        }
        let cancel = UIAlertAction(title: auto ? "나중에" : "취소", style: .cancel) { [weak self] _ in
            if auto { self?.updatePause() }
        }
        alert.addAction(move)
        alert.addAction(cancel)
        if status >= 2 { alert.preferredAction = move }
        anchorPopover(alert)
        DispatchQueue.main.async { [weak self] in
            self?.presentMenuSized(alert, animated: true)
        }
    }

    private func openSettings() {
        let vc = SettingsViewController()
        vc.runningGameRes = started
            ? Prefs.gameResolutions.firstIndex { $0.0 == gameW && $0.1 == gameH }
            : nil
        vc.onApplyResolution = { [weak self] in
            // Confirmed in settings: restart into the new size, dropping
            // the auto-resume state (Android restartApp after the warning).
            self?.dismiss(animated: true) { self?.restartGame(saveFirst: false) }
        }
        vc.onChange = { [weak self] in self?.applySettings() }
        vc.onEditPad = { [weak self] in
            self?.dismiss(animated: true) { self?.startPadEdit() }
        }
        presentMenuSized(UINavigationController(rootViewController: vc), animated: true)
    }

    private func openSlots() {
        let vc = SlotViewController()
        vc.slotFile = { [weak self] slot in self?.slotURL(slot) ?? URL(fileURLWithPath: "/dev/null") }
        vc.onSelect = { [weak self] slot in self?.prefs.slot = slot }
        vc.onSave = { [weak self] slot in self?.saveState(slot: slot) }
        vc.onLoad = { [weak self] slot in self?.loadState(slot: slot) }
        presentMenuSized(UINavigationController(rootViewController: vc), animated: true)
    }


    // MARK: - Virtual-pad layout editor
    // The editor runs over the paused game; the menu comes back when it is
    // done (Android editVpad). The editor UI itself is inside VPadView,
    // drawn exactly like Android's.

    private func startPadEdit() {
        guard !vpad.isEditing else { return }
        if started {
            emu_pad_release()
            emu_set_pause(1)
        }
        vpad.startEdit { [weak self] in
            guard let self else { return }
            self.updateVpad()
            self.updatePause()
            self.showOSD("가상 패드 배치를 저장했습니다")
        }
        updateVpad()
    }

    // MARK: - Physical gamepad

    private func wireGamepad() {
        let manager = GamepadManager.shared
        // Physical A/B answer the first-run boxes raw, before mapping
        // (Android RetroMenu.mapKey); gamepadAction then ignores the
        // mapped action that follows.
        manager.onRawButton = { [weak self] id, down in
            if down { self?.firstRunKey(id) }
        }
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
            self.updateVpad()
        }
        manager.start()
    }

    private func gamepadAction(_ action: Int, down: Bool) {
        if showingFirstRun || quitting || restarting { return }
        // Saves are being moved: the game stays stopped (Android
        // dispatchKeyEvent transferring gate).
        if transferring { return }
        // Full map: the map button cycles on to off, any other button
        // just closes it; nothing reaches the game (Android).
        if fullMapOpen {
            if down {
                if action == PadAction.minimap { nextMap() } else { closeFullMap() }
            }
            return
        }
        if journalOpen { return }
        if action >= 100 {
            if started { emu_pad_button(Int32(action - 100), down ? 1 : 0) }
            return
        }
        // One fast-forward button; the menu mode picks hold or toggle, and
        // SELECT always toggles it fixed on (Android doAction).
        if action == PadAction.ff || action == PadAction.ffToggle {
            if action == PadAction.ff && prefs.ffMode == 0 {
                ffHeld = down
            } else if down {
                ffToggled.toggle()
            }
            updateFF()
            return
        }
        guard down else { return }
        switch action {
        case PadAction.qsave: saveState(slot: prefs.slot)
        case PadAction.qload: loadState(slot: prefs.slot)
        case PadAction.slotPrev:
            prefs.slot = prefs.slot <= 1 ? 10 : prefs.slot - 1
            showOSD("저장 슬롯 \(prefs.slot)")
        case PadAction.slotNext:
            prefs.slot = prefs.slot >= 10 ? 1 : prefs.slot + 1
            showOSD("저장 슬롯 \(prefs.slot)")
        case PadAction.menu:
            if presentedViewController == nil && !vpad.isEditing { openMenu() }
        case PadAction.mouse: toggleMouse()
        case PadAction.minimap: nextMap()
        case PadAction.fullmap: openFullMap()
        case PadAction.journal: openJournal()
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
        anchorPopover(sheet)
        presentMenuSized(sheet, animated: true)
    }

    private func restartGame(saveFirst: Bool, preserveAuto: Bool = false) {
        guard started, !restarting, !transferring else { return }
        restarting = true
        fullMapOpen = false
        journalOpen = false
        minimap.setFull(false)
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
                self.ffHeld = false
                self.ffToggled = false
                self.vpad.releaseAll()
                self.virtualLeft = (0, 0)
                self.virtualRight = (0, 0)
                self.physicalStickValue = (0, 0, 0, 0)
                self.updateFF()
                self.restarting = false
                if saveFirst {
                    self.forceLoadAuto = true
                } else if !preserveAuto {
                    try? FileManager.default.removeItem(at: auto)
                }
                self.autoResumedAt = 0
                self.gameShown = false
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
        anchorPopover(sheet)
        presentMenuSized(sheet, animated: true)
    }

    /// The game stopped on an error (Android 1.3.14 error page): closing
    /// quits without saving, keeping the auto state for the next launch;
    /// the skip item additionally makes that one launch start at the
    /// title, for a resume state that fails the same way every time.
    private func showErrorAlert(_ error: String) {
        let hasAuto = prefs.autoResume
            && FileManager.default.fileExists(atPath: autoURL.path)
        // Android v1.3.30: an error right after auto-resume (before
        // the first frame or within 15s) records the one-launch skip
        // immediately, so closing, force-quitting or restarting all
        // escape the crash loop.
        let autoFault = hasAuto && autoResumedAt != 0
            && (!gameShown
                || ProcessInfo.processInfo.systemUptime - autoResumedAt < 15)
        let autoSkipped = autoFault && prefs.skipNextResume()
        var message = "게임 실행이 중단되었습니다\n\(error)"
        if autoSkipped {
            message += "\n이어하기 오류로 다음 실행은 타이틀부터 시작합니다"
        }
        let alert = UIAlertController(
            title: "오류", message: message, preferredStyle: .alert)
        if autoSkipped {
            let restart = UIAlertAction(
                title: "지금 타이틀부터 다시 시작", style: .default) { [weak self] _ in
                self?.restartGame(saveFirst: false, preserveAuto: true)
            }
            alert.addAction(restart)
            alert.preferredAction = restart
            alert.addAction(UIAlertAction(title: "닫기", style: .default) { [weak self] _ in
                self?.quitApp(saveFirst: false)
            })
        } else if hasAuto {
            let skip = UIAlertAction(
                title: "다음 실행만 타이틀부터 시작하고 닫기", style: .default) { [weak self] _ in
                guard let self else { return }
                if self.prefs.skipNextResume() {
                    self.quitApp(saveFirst: false)
                } else {
                    self.showOSD("이어하기 설정을 저장할 수 없습니다")
                    self.showErrorAlert(error)
                }
            }
            alert.addAction(skip)
            alert.preferredAction = skip
            alert.addAction(UIAlertAction(title: "닫기", style: .default) { [weak self] _ in
                self?.quitApp(saveFirst: false)
            })
        } else {
            alert.addAction(UIAlertAction(title: "닫기", style: .default) { [weak self] _ in
                self?.quitApp(saveFirst: false)
            })
        }
        anchorPopover(alert)
        presentMenuSized(alert, animated: true)
    }

    private func quitApp(saveFirst: Bool) {
        guard started else { exit(0) }
        guard !quitting else { return }
        quitting = true
        releaseInput()
        let auto = autoURL
        stateQueue.async { [weak self] in
            var ok = true
            if saveFirst && emu_exited() == 0 {
                try? FileManager.default.createDirectory(
                    at: auto.deletingLastPathComponent(), withIntermediateDirectories: true)
                ok = emu_state_save(auto.path) != 0
            }
            if !ok {
                // Saving failed: do not quit over the lost progress
                // (Android 1.3.2).
                DispatchQueue.main.async {
                    guard let self else { return }
                    self.quitting = false
                    let alert = UIAlertController(
                        title: "종료하지 않았습니다",
                        message: "저장에 실패해 종료하지 않았습니다. 빈 공간을 확인하세요.",
                        preferredStyle: .alert)
                    alert.addAction(UIAlertAction(title: "닫기", style: .default))
                    self.presentMenuSized(alert, animated: true)
                }
                return
            }
            emu_shutdown()
            DispatchQueue.main.async { exit(0) }
        }
    }

    // MARK: - State save/load

    private func saveState(slot: Int) {
        guard started else { showOSD("게임이 실행 중이 아니야"); return }
        let url = slotURL(slot)
        stateGeneration += 1
        let generation = stateGeneration
        stateQueue.async { [weak self] in
            try? FileManager.default.createDirectory(at: url.deletingLastPathComponent(),
                                                     withIntermediateDirectories: true)
            let ok = emu_state_save(url.path) != 0
            DispatchQueue.main.async {
                guard let self, generation == self.stateGeneration else { return }
                self.showOSD(ok ? "슬롯 \(slot)에 저장했습니다" : "저장 실패 - 잠시 후 다시 눌러 주세요")
            }
        }
    }

    private func loadState(slot: Int) {
        guard started else { showOSD("게임이 실행 중이 아니야"); return }
        autoResumedAt = 0
        let url = slotURL(slot)
        guard FileManager.default.fileExists(atPath: url.path) else {
            showOSD("슬롯 \(slot)이(가) 비어 있습니다")
            return
        }
        stateGeneration += 1
        let generation = stateGeneration
        stateQueue.async { [weak self] in
            let ok = emu_state_load(url.path) != 0
            DispatchQueue.main.async {
                guard let self, generation == self.stateGeneration else { return }
                self.showOSD(ok ? "슬롯 \(slot)을(를) 불러왔습니다" : "불러오기 실패")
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
        if url != autoURL { autoResumedAt = 0 }
        stage("ui_request: load newest \(url.lastPathComponent)")
        stateGeneration += 1
        let generation = stateGeneration
        stateQueue.async { [weak self] in
            let ok = emu_state_load(url.path) != 0
            DispatchQueue.main.async {
                guard let self, generation == self.stateGeneration else { return }
                self.showOSD(ok ? "마지막 장소를 불러왔습니다" : "불러오기 실패")
            }
        }
    }

    private func saveAuto() {
        guard !savingAuto, !quitting else { return }
        savingAuto = true
        let url = autoURL
        stateQueue.async { [weak self] in
            try? FileManager.default.createDirectory(at: url.deletingLastPathComponent(),
                                                     withIntermediateDirectories: true)
            let ok = emu_state_save(url.path) != 0
            DispatchQueue.main.async {
                guard let self else { return }
                self.savingAuto = false
                if !ok && !self.quitting {
                    self.showOSD("자동 저장 실패 · 저장 공간을 확인하세요")
                }
            }
        }
    }

    // MARK: - App lifecycle (auto-resume, Android-style)

    @objc private func willResignActive() {
        guard started, emu_exited() == 0 else { return }
        if prefs.autoResume && !transferring { saveAuto() }
        emu_set_pause(1)
        releaseInput()
    }

    @objc private func didBecomeActive() {
        guard started else { return }
        updatePause()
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

    // Touches the pad does not claim fall through to here as the mouse.
    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        guard started, !vpad.isEditing, !transferring, !journalOpen, !fullMapOpen,
              !quitting, !restarting, presentedViewController == nil else { return }
        for touch in touches {
            let p = touch.location(in: view)
            if let bar = topBar, !bar.isHidden, bar.frame.contains(p) { continue }
            if !menuButton.isHidden && menuButton.frame.contains(p) { continue }
            if !logView.isHidden && logView.frame.contains(p) { continue }
            // A touch starting off the picture (letterbox, pad surround)
            // is not a mouse press (Android 1.3.2); the second finger
            // for a right click may land anywhere.
            if primaryTouch == nil && !glView.pictureRect().contains(p) { continue }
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
        // Full map: a screen tap closes it, back to the previous map
        // display (Android onTouchEvent ACTION_UP). Taps on pad buttons
        // never reach here; those close it through gamepadAction.
        if fullMapOpen { closeFullMap(); return }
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
        if let p = resolvedGamePath {
            statusLabel.text = "게임: \((p as NSString).lastPathComponent)"
            startButton.isEnabled = !started
        } else {
            statusLabel.text = "게임 파일이 없어. 폴더나 zip을 가져와줘."
            startButton.isEnabled = false
        }
    }

    /// Folder and zip need different pickers: mixing .folder into an
    /// asCopy picker makes folders mere navigation (열기 stays disabled),
    /// which is the bug the user hit. Folder-only + asCopy: false is how
    /// twogios (public.folder, Open mode) and RBOFFios (fileImporter
    /// [.folder]) do it; the folder itself becomes selectable.
    @objc private func importGame() {
        let sheet = UIAlertController(title: "원본 게임 불러오기",
                                      message: "게임 폴더(ArcExe.exe가 든 곳)나 zip을 고르세요.",
                                      preferredStyle: .actionSheet)
        sheet.addAction(UIAlertAction(title: "폴더 고르기", style: .default) { [weak self] _ in
            self?.pickGameFolder()
        })
        sheet.addAction(UIAlertAction(title: "zip 고르기", style: .default) { [weak self] _ in
            self?.pickGameZip()
        })
        sheet.addAction(UIAlertAction(title: "취소", style: .cancel))
        anchorPopover(sheet)
        presentMenuSized(sheet, animated: true)
    }

    private func pickGameFolder() {
        pickerPurpose = .gameFolder
        let picker = UIDocumentPickerViewController(forOpeningContentTypes: [.folder], asCopy: false)
        picker.delegate = self
        picker.allowsMultipleSelection = false
        present(picker, animated: true)
    }

    private func pickGameZip() {
        pickerPurpose = .gameZip
        let picker = UIDocumentPickerViewController(forOpeningContentTypes: [.zip], asCopy: true)
        picker.delegate = self
        picker.allowsMultipleSelection = false
        present(picker, animated: true)
    }

    /// Pick a different game from the menu. While one is running this
    /// restarts into the new file (without the old game's auto-save).
    private func changeGame() {
        guard started else { importGame(); return }
        let sheet = UIAlertController(title: "게임 파일을 바꿀까요?",
                                      message: "새 파일을 고르면 그 게임으로 다시 시작합니다.",
                                      preferredStyle: .actionSheet)
        sheet.addAction(UIAlertAction(title: "파일 고르기", style: .default) { [weak self] _ in
            self?.importGame()
        })
        sheet.addAction(UIAlertAction(title: "취소", style: .cancel))
        anchorPopover(sheet)
        presentMenuSized(sheet, animated: true)
    }

    func documentPicker(_ controller: UIDocumentPickerViewController, didPickDocumentsAt urls: [URL]) {
        guard let src = urls.first else { return }
        if pickerPurpose == .saveImport {
            stageImport(src)
            return
        }
        var isDir: ObjCBool = false
        if FileManager.default.fileExists(atPath: src.path, isDirectory: &isDir), isDir.boolValue {
            adoptGameFolder(src)
            return
        }
        let dest = documents.appendingPathComponent("GameImport").appendingPathComponent(src.lastPathComponent)
        do {
            try FileManager.default.createDirectory(at: dest.deletingLastPathComponent(), withIntermediateDirectories: true)
            if FileManager.default.fileExists(atPath: dest.path) {
                try FileManager.default.removeItem(at: dest)
            }
            try FileManager.default.copyItem(at: src, to: dest)
            gameFolderBookmark = nil
            gamePath = dest.path
        } catch {
            statusLabel.text = "가져오기 실패: \(error.localizedDescription)"
            refreshStatus()
            if showingFirstRun { showOSD("가져오기 실패: \(error.localizedDescription)") }
            return
        }
        refreshStatus()
        // Straight into the game, like Android after picking the folder.
        if started {
            restartGame(saveFirst: false)
        } else {
            setFirstRun(false)
            overlayCompact = true
            refreshOverlay()
            startGame()
        }
    }

    /// Folder picked in place (asCopy: false): keep scoped access open,
    /// save a bookmark for auto-start, and run from the original folder —
    /// no 1.2GB copy. Same pattern as twogios/RBOFFios.
    private func adoptGameFolder(_ src: URL) {
        // Folders inside our own container (e.g. unzipped under
        // Documents/GameImport) are not security-scoped; startAccessing
        // returns false there but plain access works.
        let scoped = src.startAccessingSecurityScopedResource()
        let inContainer = src.path.hasPrefix(documents.path)
        guard scoped || inContainer else {
            statusLabel.text = "폴더 접근 권한을 얻지 못했어."
            if showingFirstRun { showOSD("폴더 접근 권한을 얻지 못했어.") }
            return
        }
        let fm = FileManager.default
        let hasExe = (try? fm.contentsOfDirectory(atPath: src.path))?
            .contains { $0.lowercased() == "arcexe.exe" } ?? false
        guard hasExe else {
            src.stopAccessingSecurityScopedResource()
            statusLabel.text = "ArcExe.exe가 든 폴더를 골라줘."
            if showingFirstRun { showOSD("ArcExe.exe가 든 폴더를 골라줘.") }
            refreshOverlay()
            return
        }
        if let old = scopedGameURL, old != src {
            old.stopAccessingSecurityScopedResource()
        }
        scopedGameURL = src
        gameFolderBookmark = try? src.bookmarkData(options: [],
                                                   includingResourceValuesForKeys: nil,
                                                   relativeTo: nil)
        gamePath = src.path
        stage("folder game: \(src.path)")
        refreshStatus()
        if started {
            restartGame(saveFirst: false)
        } else {
            setFirstRun(false)
            overlayCompact = true
            refreshOverlay()
            startGame()
        }
    }

    /// Picker cancelled: back to wherever we were (the first-run boxes if
    /// there is still no game).
    func documentPickerWasCancelled(_ controller: UIDocumentPickerViewController) {
        stage("import cancelled")
        refreshOverlay()
    }

    @objc private func startGame() {
        stage("start tapped")
        guard !saveRecoveryFailed else { stage("start blocked: save recovery failed"); return }
        do {
            try SaveTransfer.recover(cur: SaveTransfer.gameSaves(documents: documents),
                                     old: SaveTransfer.importBackup(documents: documents))
        } catch {
            saveRecoveryFailed = true
            stage("save recovery failed: \(error)")
            showOSD("세이브 복구에 실패했습니다. 앱을 다시 열어 주세요")
            return
        }
        guard let path = resolvedGamePath, !started else { stage("start ignored (no path or already started)"); return }
        stage("start: \(path)")
        started = true
        glView.resetFrameShown()
        scheduleStartupHint()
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
            // Stored cheats go in before init, as on Android
            // (startWhenFocused: setGameSize/setTalkRange, applyCheats,
            // then init); cheat_init applies them to the fresh game.
            self.prefs.applyCheats()
            var err = [CChar](repeating: 0, count: 512)
            self.stage("ios_emu_init...")
            let ok = ios_emu_init(path, saveDir, &err, 512)
            self.stage("ios_emu_init -> \(ok)")
            DispatchQueue.main.async {
                if ok == 0 {
                    self.hideStartupHint()
                    self.statusLabel.text = "초기화 실패: \(String(cString: err))"
                    self.started = false
                    self.overlayCompact = false
                    self.refreshOverlay()
                    self.logView.isHidden = false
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
                self?.vpad.reloadFont()
            }
            DispatchQueue.main.async {
                self.stage("core running: minimap on, audio start")
                self.minimap.coreRunning = true
                self.overlayCompact = true
                self.refreshOverlay()
                self.audio.start()
                self.stage("audio started")
                if self.prefs.mouseMode { emu_mouse_enable(1) }
                // Auto-resume: pick up where the last session left off.
                // The error screen's one-launch skip (1.3.14) is taken
                // here whether or not it applies; a manual restart-with-
                // save (forceLoadAuto) still takes precedence, as a
                // pending manual load does on Android.
                let skipResume = self.prefs.takeSkipResume()
                let loadAuto = self.forceLoadAuto
                    || (!skipResume && self.prefs.autoResume)
                self.forceLoadAuto = false
                if loadAuto && FileManager.default.fileExists(atPath: self.autoURL.path) {
                    let url = self.autoURL
                    self.autoResumedAt = ProcessInfo.processInfo.systemUptime
                    self.stateQueue.async {
                        let loaded = emu_state_load(url.path) != 0
                        DispatchQueue.main.async {
                            self.autoResumedAt = loaded
                                ? ProcessInfo.processInfo.systemUptime : 0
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
            if fps > 0 { gameShown = true }
            var text = String(format: "fps %.1f · CPU %.0f%%", fps, cpu * 100)
            let progress = emu_index_progress()
            if progress >= 0 && progress < 100 { text += " · 색인 \(progress)%" }
            if userPaused { text += " · 일시정지" }
            if emu_exited() != 0 {
                text += " · 종료됨"
                if !exitHandled {
                    // Wait for any open sheet to close: presenting the
                    // error over it would drop the alert.
                    let error = emu_error().flatMap {
                        $0.pointee != 0 ? String(cString: $0) : nil
                    }
                    if error != nil && error != "shutdown"
                        && presentedViewController != nil {
                        // handled on a later tick
                    } else if let error, error != "shutdown" {
                        exitHandled = true
                        // Stopped on an error (Android onExit error page):
                        // the auto state is kept, so closing retries the
                        // resume next launch — or the skip item starts at
                        // the title once instead (1.3.14).
                        showErrorAlert(error)
                    } else {
                        exitHandled = true
                        // The game quit by itself: next launch starts fresh.
                        if prefs.autoResume { try? FileManager.default.removeItem(at: autoURL) }
                    }
                }
            }
            perfLabel.text = " \(text) "
            // Periodic [perf] line in arctport.log so a shared log shows
            // how fps/CPU moved across scenes. Game running only: not on
            // the first-run screen, not while paused/exited/indexing.
            if !showingFirstRun && !userPaused && emu_exited() == 0
                && !(progress >= 0 && progress < 100) {
                perfLogTicks += 1
                let swung = perfLogLastFps >= 0 && abs(fps - perfLogLastFps) >= 10
                if perfLogTicks >= 10 || (swung && perfLogTicks >= 4) {
                    perfLogTicks = 0
                    perfLogLastFps = fps
                    ios_log_line(String(format: "[perf] fps=%.1f cpu=%.0f%%", fps, cpu * 100))
                }
            }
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
