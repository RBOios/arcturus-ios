import UIKit

/// Quest journal (Android JournalPage): chapter, where the party is, where
/// the next event waits and whom to meet, and the finished parts of the
/// story, latest first. Nothing of what is still to come is told.
///
/// Core lines (emu_quest_journal, CP949, maps by file name):
///   "W"                          scripts still being read
///   "C <chapter>"
///   "H <map>"                    where the party is
///   "G <map> <kind> <shown> <who>"  next event: kind 0 other, 1 main
///                                story, 2 something to do first; shown
///                                1 = marked on the map; who may be empty
///   "D <chapter> <episode> <map>"   a finished part
/// No lines at all (return 0) means the party is not walking a field map.
final class JournalViewController: UIViewController {
    struct Row { var title: String; var value: String? }
    struct Page { var rows: [Row]; var waiting: Bool }

    /// Reads the journal from the core; called again for the waiting retry.
    var load: (() -> Page)?
    /// Called when the sheet goes away, so the game can resume.
    var onClose: (() -> Void)?

    private let stack = UIStackView()

    override func viewDidLoad() {
        super.viewDidLoad()
        title = "퀘스트 일지"
        view.backgroundColor = .systemBackground
        navigationItem.rightBarButtonItem = UIBarButtonItem(
            barButtonSystemItem: .done, target: self, action: #selector(close))

        let scroll = UIScrollView()
        scroll.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(scroll)
        stack.axis = .vertical
        stack.spacing = 10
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
        rebuild()
    }

    override func viewDidDisappear(_ animated: Bool) {
        super.viewDidDisappear(animated)
        if isBeingDismissed || navigationController?.isBeingDismissed == true {
            onClose?()
            onClose = nil
        }
    }

    @objc private func close() { dismiss(animated: true) }

    private func rebuild() {
        for v in stack.arrangedSubviews {
            stack.removeArrangedSubview(v)
            v.removeFromSuperview()
        }
        let page = load?() ?? Page(rows: [], waiting: false)
        for row in page.rows {
            stack.addArrangedSubview(rowView(row))
        }
        if page.waiting {
            let b = UIButton(type: .system)
            b.setTitle("다시 보기", for: .normal)
            b.titleLabel?.font = .preferredFont(forTextStyle: .body)
            b.titleLabel?.adjustsFontForContentSizeCategory = true  // 메뉴 글씨 크기 (1.3.14)
            b.contentHorizontalAlignment = .left
            b.addAction(UIAction { [weak self] _ in self?.rebuild() }, for: .touchUpInside)
            stack.addArrangedSubview(b)
        }
    }

    private func rowView(_ row: Row) -> UIView {
        let t = UILabel()
        t.text = row.title
        t.font = .preferredFont(forTextStyle: .body)
        t.adjustsFontForContentSizeCategory = true  // 메뉴 글씨 크기 (1.3.14)
        t.numberOfLines = 0
        guard let value = row.value, !value.isEmpty else { return t }
        let v = UILabel()
        v.text = value
        v.font = .preferredFont(forTextStyle: .body)
        v.adjustsFontForContentSizeCategory = true  // 메뉴 글씨 크기 (1.3.14)
        v.textColor = .secondaryLabel
        v.numberOfLines = 0
        v.textAlignment = .right
        let s = UIStackView(arrangedSubviews: [t, v])
        s.axis = .horizontal
        s.spacing = 12
        s.alignment = .top
        t.setContentHuggingPriority(.defaultLow, for: .horizontal)
        v.setContentHuggingPriority(.defaultHigh, for: .horizontal)
        return s
    }

    /// Parses emu_quest_journal output into display rows (Android
    /// JournalPage.read/build). `text` is nil off the field.
    static func page(from text: String?) -> Page {
        guard let text else {
            return Page(rows: [Row(title: "필드에서 자유롭게 이동할 때 열 수 있습니다.",
                                   value: nil)], waiting: false)
        }
        var chapter = 0
        var here: String?
        var goal: String?
        var goalKind = 1
        var who = ""
        var waiting = false
        var shown = false
        // (chapter * 1000 + episode) -> place names in first-seen order
        var done: [Int: [String]] = [:]
        func place(_ map: String) -> String { Places.of(map) ?? "이름 없는 곳" }

        for line in text.split(separator: "\n") {
            let f = line.split(separator: " ", maxSplits: 4).map(String.init)
            guard let head = f.first else { continue }
            switch head {
            case "W":
                waiting = true
            case "C":
                if f.count > 1 { chapter = Int(f[1]) ?? chapter }
            case "H":
                if f.count > 1 { here = f[1] }
            case "G":
                if f.count > 3 {
                    goal = f[1]
                    goalKind = Int(f[2]) ?? 1
                    shown = f[3] == "1"
                    who = f.count > 4 ? f[4].trimmingCharacters(in: .whitespaces) : ""
                }
            case "D":
                if f.count > 3, let ch = Int(f[1]), let ep = Int(f[2]) {
                    let key = ch * 1000 + ep
                    let name = place(f[3])
                    if done[key] == nil { done[key] = [] }
                    if !done[key]!.contains(name) { done[key]!.append(name) }
                }
            default:
                break
            }
        }
        if waiting {
            return Page(rows: [Row(title: "게임 자료를 읽는 중입니다", value: nil)], waiting: true)
        }
        var rows: [Row] = []
        rows.append(Row(title: "현재 진행", value: "\(chapter)장"))
        rows.append(Row(title: "지금 있는 곳", value: here.map(place) ?? "이름 없는 곳"))
        let next = goalKind == 1 ? "다음 메인 이벤트" : goalKind == 2 ? "다음 할 일" : "이벤트"
        let hint = shown ? (goalKind == 0 ? " (주황색 표시)" : " (빨간색 표시)") : ""
        if let goal {
            if let here, goal.lowercased() == here.lowercased() {
                rows.append(Row(title: next, value: "이 지역" + hint))
            } else {
                rows.append(Row(title: next, value: place(goal) + hint))
            }
        } else {
            rows.append(Row(title: next, value: "찾지 못함"))
        }
        if !who.isEmpty {
            rows.append(Row(title: "  만날 사람", value: who))
        }
        rows.append(Row(title: "끝낸 이야기", value: done.isEmpty ? "아직 없음" : nil))
        for key in done.keys.sorted(by: >) {          // the latest first
            let ch = key / 1000, ep = key % 1000
            var w = done[key] ?? []
            if w.count > 1 { w.removeAll { $0 == "이름 없는 곳" } }
            rows.append(Row(title: "  \(ch)장" + (ep > 0 ? " - \(ep)" : ""),
                            value: w.joined(separator: ", ")))
        }
        return Page(rows: rows, waiting: false)
    }
}
