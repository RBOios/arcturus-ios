import UIKit

/// Cheat page (Android 1.3.28 CheatPage): four toggles, the battle
/// experience/money multiplier, one-shot heal / fill money, and all-off.
/// Toggles and the multiplier persist in Prefs and go to the core at
/// once; the one-shots are queued in the core and take effect back in
/// the game. Everything defaults off. The note at the bottom is the
/// page's `told`: the last one-shot / all-off result, or the standing
/// hint until then; it is not stored.
final class CheatViewController: UITableViewController {
    /// Whether the game has started (Android GameActivity.started):
    /// before that the page still opens and toggles store, only the
    /// one-shots fail and the uncheatable-file state stays hidden.
    var started = false
    private let prefs = Prefs.shared
    private var told = ""

    private enum Row {
        case toggle(String, Int)        // label, mask bit
        case reward
        case heal
        case gold(Int)                  // current money, -1 unknown
        case allOff
        case disabled(String)
        case back
    }
    private var rows: [Row] = []

    override func viewDidLoad() {
        super.viewDidLoad()
        title = "치트"
        navigationItem.rightBarButtonItem = UIBarButtonItem(
            barButtonSystemItem: .done, target: self, action: #selector(close))
        tableView.register(UITableViewCell.self, forCellReuseIdentifier: "cheat")
        rebuild()
    }

    @objc private func close() { dismiss(animated: true) }

    /// Android CheatPage.build(), same order. Rebuilt after every tap
    /// (menu.refresh), which also re-reads the current money.
    private func rebuild() {
        let gold = started ? Int(emu_cheat_gold()) : -1
        if gold == -2 {
            rows = [.disabled("이 게임 파일에서는 치트를 쓸 수 없습니다"), .back]
        } else {
            rows = [
                .toggle("무적 (체력·배리어 유지, 상태 이상 없음)", 1),
                .toggle("마법력·CP 무한", 2),
                .toggle("한 방 승리 (일부 이야기 전투 제외)", 4),
                .toggle("적과 부딪혀도 싸우지 않기", 8),
                .reward,
                .heal,
                .gold(gold),
                .allOff,
            ]
        }
        tableView.reloadData()
    }

    private func once(_ code: Int32, _ message: String) {
        told = emu_cheat_do(code) != 0
            ? message
            : "게임을 시작한 뒤에 쓸 수 있습니다"
        rebuild()
    }

    // MARK: - Table

    override func tableView(_ tableView: UITableView,
                            numberOfRowsInSection section: Int) -> Int {
        rows.count
    }

    override func tableView(_ tableView: UITableView,
                            titleForFooterInSection section: Int) -> String? {
        // The uncheatable page has no hint line on Android either.
        if case .some(.disabled(_)) = rows.first { return nil }
        return told.isEmpty ? "이야기에 필요한 전투는 그대로 일어납니다" : told
    }

    override func tableView(_ tableView: UITableView,
                            cellForRowAt indexPath: IndexPath) -> UITableViewCell {
        let cell = tableView.dequeueReusableCell(
            withIdentifier: "cheat", for: indexPath)
        var content = cell.defaultContentConfiguration()
        content.textProperties.font = .preferredFont(forTextStyle: .body)
        content.textProperties.adjustsFontForContentSizeCategory = true
        content.textProperties.numberOfLines = 0
        content.secondaryTextProperties.font =
            .preferredFont(forTextStyle: .body)
        content.secondaryTextProperties.adjustsFontForContentSizeCategory = true
        cell.accessoryType = .none
        cell.selectionStyle = .default
        content.textProperties.color = .label
        switch rows[indexPath.row] {
        case .toggle(let label, let bit):
            content.text = label
            content.secondaryText = (prefs.cheats & bit) != 0 ? "켜짐" : "꺼짐"
        case .reward:
            content.text = "전투 경험치·돈"
            content.secondaryText =
                "\(Prefs.cheatRewards[prefs.cheatReward])배"
        case .heal:
            content.text = "일행 모두 회복"
        case .gold(let gold):
            content.text = "돈 가득 채우기 (999,999)"
            if gold >= 0 {
                let f = NumberFormatter()
                f.numberStyle = .decimal
                f.locale = Locale(identifier: "en_US")
                content.secondaryText =
                    "지금 \(f.string(from: NSNumber(value: gold)) ?? "\(gold)")"
            }
        case .allOff:
            content.text = "치트 모두 끄기"
        case .disabled(let label):
            content.text = label
            content.textProperties.color = .secondaryLabel
            cell.selectionStyle = .none
        case .back:
            content.text = "돌아가기"
        }
        cell.contentConfiguration = content
        return cell
    }

    override func tableView(_ tableView: UITableView,
                            didSelectRowAt indexPath: IndexPath) {
        tableView.deselectRow(at: indexPath, animated: true)
        switch rows[indexPath.row] {
        case .toggle(_, let bit):
            prefs.cheats ^= bit
            prefs.applyCheats()
            rebuild()
        case .reward:
            // Tap cycles to the next multiplier, wrapping 10x back to 1x
            // (Android A = +1; there is no left/right here).
            prefs.cheatReward =
                (prefs.cheatReward + 1) % Prefs.cheatRewards.count
            prefs.applyCheats()
            rebuild()
        case .heal:
            once(1, "게임으로 돌아가면 모두 회복됩니다")
        case .gold:
            once(2, "게임으로 돌아가면 돈이 가득 찹니다")
        case .allOff:
            prefs.cheats = 0
            prefs.cheatReward = 0
            prefs.applyCheats()
            told = "모두 껐습니다"
            rebuild()
        case .disabled:
            break
        case .back:
            close()
        }
    }
}
