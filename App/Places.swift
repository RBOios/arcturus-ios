import Foundation

/// The game's own Korean names for its maps (message_kr.txt, the place
/// headers and door names of its scripts), by map file name.
/// Ported 1:1 from the Android Places.java (v1.3.0).
enum Places {
    private static let names: [(String, String)] = [
        ("elhive", "엘하이브"), ("ragnie", "라그니 마을"), ("rag_field", "라그니 마을 근처"),
        ("tynie", "타이니"), ("tyniemacro", "타이니"),
        ("tran_training", "트랑퀼리 수련장"), ("tran", "트랑퀼리"), ("baara", "바아라"),
        ("sardis", "사데"), ("martui", "마르튀니"), ("merhem", "메르헴"),
        ("perga", "베르가모"), ("valkenswaard", "발켄스발드 고성"), ("goldo", "골도로아"),
        ("answers", "앙스베르스"), ("gold_temple", "황금사원"),
        ("asten", "에스테뉴 툐달"), ("ceteph", "세테판"), ("dome_residence", "하인베르그 저택"),
        ("dome_premier", "수상관저"), ("dome", "돔"),
        ("grandeur_residence", "그랑데 저택"), ("lachry", "라크리모사"), ("lavia", "라비아 목장"),
        ("thyat", "디아디라"), ("kayern", "카이에른 섬"),
        ("ephes", "에페소"), ("ghelna", "게르나 고원"), ("laodicea", "라오디게아"),
        ("phila", "빌라델비아"), ("nazaleth", "나자렛"),
        ("constellarium", "콘스텔라리움"), ("const_", "콘스텔라리움 근처"), ("cons_", "콘스텔라리움"),
        ("elend", "일렌드 성"), ("emperor", "황제의 묘"),
        ("twin", "쌍둥이섬"), ("inside_turtle", "거북이섬"), ("island", "섬"),
        ("bandit_den", "도적단 소굴"), ("ship", "배"),
    ]

    /// Korean place name for a map file name, or nil when the table has none.
    static func of(_ map: String) -> String? {
        var m = map.lowercased()
        // Android: replaceFirst("^\\d+_", "") then replaceFirst("^end_", "")
        if let r = m.range(of: "^[0-9]+_", options: .regularExpression) {
            m.removeSubrange(r)
        }
        if m.hasPrefix("end_") { m.removeFirst(4) }
        for (key, name) in names where m.hasPrefix(key) {
            return name + (m.contains("field") && !name.hasSuffix("근처") ? " 근처" : "")
        }
        return nil
    }
}
