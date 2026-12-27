import Foundation

/// The saves made in the game itself (at an inn or a save point), to and
/// from a zip; the app's quick saves and auto save are no part of it.
/// Ported from the Android SaveTransfer.java (v1.3.0), same checks and
/// messages. The game keeps them in its Save folder: index.sav
/// { int count, count records of 100 bytes, the save's number at +0x5C }
/// and for each number N.sav and N.srs. The zip holds that folder as it
/// is ("save/..."), so it also fits the PC game, and a zip of the PC
/// game's Save folder can be brought in.
///
/// Where they live on iOS: the core is started with save_dir =
/// Documents/Save and its VFS materialises guest writes under
/// save_dir/files/<lowercased guest path> (Core/vfs.c overlay_path), so
/// the game's Save folder is Documents/Save/files/save. Export reads
/// through emu_game_file instead, so saves that still only exist in the
/// game folder/zip are included too; import replaces that overlay folder
/// by renaming whole folders (swap/recover), exactly like Android.
enum SaveTransfer {
    /// A message for the player.
    struct Problem: Error { var message: String }

    private static let rec = 100, recNumber = 0x5C
    private static let maxFile = 16 << 20, maxAll = 128 << 20
    private static let savMinV0 = 0x23D4, srsSize = 220 * 180 * 3
    private static let maxUnpacked = 32 << 20, arcsMagic = 0x53435241
    static let isolatedMarker = ".isolated"

    /// Validate an in-game N.sav (CCompFile: 4-byte unpacked size +
    /// LZSS stream -> "Save" v1..5 or legacy v0) (Android v1.3.30).
    static func validateSav(_ data: Data, name: String) throws {
        func le(_ o: Int) -> Int {
            Int(data[data.startIndex + o]) | Int(data[data.startIndex + o + 1]) << 8
                | Int(data[data.startIndex + o + 2]) << 16
                | Int(data[data.startIndex + o + 3]) << 24
        }
        guard data.count >= 5 else {
            throw Problem(message: "세이브 파일 \(name)이(가) 손상되었습니다")
        }
        let unpacked = le(0)
        if unpacked == arcsMagic {
            throw Problem(message: "앱 빠른 저장 파일(\(name))은 가져올 수 없습니다. 게임 안에서 저장한 Save 폴더를 압축해 주세요")
        }
        guard unpacked >= savMinV0, unpacked <= maxUnpacked else {
            throw Problem(message: "세이브 파일 \(name)의 형식이 올바르지 않습니다")
        }
        let bytes = [UInt8](data)
        var ring = [UInt8](repeating: 0, count: 0x2000)
        var head = [UInt8](repeating: 0, count: 5)
        var inPos = 4, outPos = 0
        while outPos < unpacked {
            guard inPos < bytes.count else {
                throw Problem(message: "세이브 파일 \(name)이(가) 손상되었거나 잘려 있습니다")
            }
            var flags = Int(bytes[inPos]); inPos += 1
            for _ in 0..<8 where outPos < unpacked {
                if flags & 1 != 0 {
                    guard inPos + 2 <= bytes.count else {
                        throw Problem(message: "세이브 파일 \(name)이(가) 손상되었거나 잘려 있습니다")
                    }
                    let code = Int(bytes[inPos]) | Int(bytes[inPos + 1]) << 8
                    inPos += 2
                    let len = (code >> 12) + 2, dist = code & 0x0FFF
                    guard dist != 0, dist <= outPos else {
                        throw Problem(message: "세이브 파일 \(name)의 압축 데이터가 손상되었습니다")
                    }
                    for _ in 0..<len where outPos < unpacked {
                        let b = ring[(outPos - dist) & 0x1FFF]
                        if outPos < 5 { head[outPos] = b }
                        ring[outPos & 0x1FFF] = b
                        outPos += 1
                    }
                } else {
                    guard inPos < bytes.count else {
                        throw Problem(message: "세이브 파일 \(name)이(가) 손상되었거나 잘려 있습니다")
                    }
                    let b = bytes[inPos]; inPos += 1
                    if outPos < 5 { head[outPos] = b }
                    ring[outPos & 0x1FFF] = b
                    outPos += 1
                }
                flags >>= 1
            }
        }
        var minSize = savMinV0
        if head[0] == 0x53, head[1] == 0x61, head[2] == 0x76, head[3] == 0x65 {
            let ver = Int(head[4])
            guard (1...5).contains(ver) else {
                throw Problem(message: "지원하지 않는 세이브 버전(\(name))입니다")
            }
            if ver > 0 { minSize += 5 + 0x100 }
            if ver > 1 { minSize += 0x1C + 0x8 }
            if ver > 2 { minSize += 0x6400 }
            if ver > 3 { minSize += 0x7D4 }
            if ver > 4 { minSize += 0x280 }
        }
        guard unpacked >= minSize else {
            throw Problem(message: "세이브 파일 \(name)의 크기가 부족합니다")
        }
    }

    // MARK: - Paths (Android Prefs.gameSaves/importStage/importBackup)

    static func gameSaves(documents: URL) -> URL {
        documents.appendingPathComponent("Save/files/save")
    }
    static func importStage(documents: URL) -> URL {
        documents.appendingPathComponent("save_import")
    }
    static func importBackup(documents: URL) -> URL {
        documents.appendingPathComponent("save_before_import")
    }

    // MARK: - index.sav

    /// The numbers of the saves in an index.
    static func numbers(_ x: Data?) throws -> [Int] {
        func le(_ b: Data, _ o: Int) -> Int {
            Int(b[b.startIndex + o]) | Int(b[b.startIndex + o + 1]) << 8
                | Int(b[b.startIndex + o + 2]) << 16 | Int(b[b.startIndex + o + 3]) << 24
        }
        guard let x, x.count >= 4 else {
            throw Problem(message: "세이브 목록(index.sav)이 손상되었습니다")
        }
        let n = le(x, 0)
        guard n >= 0, n <= 10000, x.count >= 4 + n * rec else {
            throw Problem(message: "세이브 목록(index.sav)이 손상되었습니다")
        }
        var r: [Int] = []
        var seen = Set<Int>()
        for i in 0..<n {
            let v = le(x, 4 + i * rec + recNumber)
            guard v >= 0, v <= 999_999_999, seen.insert(v).inserted else {
                throw Problem(message: "세이브 목록(index.sav)이 손상되었습니다")
            }
            r.append(v)
        }
        return r
    }

    // MARK: - Export

    /// Writes the zip (stored entries; every unzipper and the Android/PC
    /// game read those); returns how many saves went in. `get` reads a
    /// file of the Save folder as the game sees it, nil if missing;
    /// `time` is its modification time, nil if unknown.
    static func export(get: (String) -> Data?, time: (String) -> Date?,
                       to url: URL) throws -> Int {
        guard let index = get("index.sav") else {
            throw Problem(message: "게임 안에서 저장한 세이브가 없습니다")
        }
        let nums = try numbers(index)
        guard !nums.isEmpty else {
            throw Problem(message: "게임 안에서 저장한 세이브가 없습니다")
        }
        var entries: [(name: String, data: Data, time: Date?)] =
            [("save/index.sav", index, time("index.sav"))]
        var total = index.count
        for n in nums {
            let sav = get("\(n).sav"), srs = get("\(n).srs")
            guard let sav, !sav.isEmpty else {
                throw Problem(message: "세이브 파일 \(n).sav이(가) 없습니다")
            }
            total += sav.count + (srs?.count ?? 0)
            guard sav.count <= maxFile, (srs?.count ?? 0) <= maxFile, total <= maxAll else {
                throw Problem(message: "세이브 파일이 너무 큽니다")
            }
            entries.append(("save/\(n).sav", sav, time("\(n).sav")))
            if let srs { entries.append(("save/\(n).srs", srs, time("\(n).srs"))) }
        }
        try Zip.writeStored(entries: entries, to: url)
        return nums.count
    }

    // MARK: - Import staging

    /// Reads a zip into a private staging folder. Never uses a path
    /// supplied by the archive: candidate files land as entry-N and only
    /// the chosen Save folder's files are renamed to their save names.
    /// Returns how many saves it holds.
    static func stage(zip url: URL, stage: URL) throws -> Int {
        let fm = FileManager.default
        delete(stage)
        try fm.createDirectory(at: stage, withIntermediateDirectories: true)
        let entries = try Zip.read(url: url)
        guard entries.count <= 25000 else {
            throw Problem(message: "zip 항목이 너무 많거나 이름이 너무 깁니다")
        }
        var dirs: [String: [String: URL]] = [:]   // folder -> name -> staged file
        var total = 0
        for (i, e) in entries.enumerated() {
            guard e.name.count <= 1024 else {
                throw Problem(message: "zip 항목이 너무 많거나 이름이 너무 깁니다")
            }
            total += e.uncompressedSize
            guard total <= maxAll else {
                throw Problem(message: "세이브 파일이 너무 큽니다")
            }
            let path = e.name.replacingOccurrences(of: "\\", with: "/").lowercased()
            let slash = path.lastIndex(of: "/")
            let dir = slash.map { String(path[...$0]) } ?? ""
            let name = slash.map { String(path[path.index(after: $0)...]) } ?? path
            guard !e.isDirectory, isSaveName(name) else { continue }
            guard e.uncompressedSize <= maxFile else {
                throw Problem(message: "세이브 파일이 너무 큽니다")
            }
            var files = dirs[dir] ?? [:]
            guard files[name] == nil else {
                throw Problem(message: "같은 이름의 세이브가 두 번 들어 있습니다")
            }
            let dest = stage.appendingPathComponent("entry-\(i + 1)")
            let data = try e.data(maxSize: maxFile)
            try data.write(to: dest)
            syncFile(dest)
            if let t = e.modified {
                try? fm.setAttributes([.modificationDate: t], ofItemAtPath: dest.path)
            }
            files[name] = dest
            dirs[dir] = files
        }
        var pick: [String: URL]?
        for files in dirs.values where files["index.sav"] != nil {
            guard pick == nil else {
                throw Problem(message: "세이브 폴더가 여러 개 들어 있는 zip입니다")
            }
            pick = files
        }
        guard let pick, let indexURL = pick["index.sav"] else {
            throw Problem(message: "악튜러스 세이브(index.sav)가 없는 파일입니다")
        }
        let nums = try numbers(Data(contentsOf: indexURL))
        guard !nums.isEmpty else {
            throw Problem(message: "세이브가 하나도 없는 파일입니다")
        }
        for n in nums {
            let savSize = ((try? fm.attributesOfItem(atPath: pick["\(n).sav"]?.path ?? ""))?[.size] as? Int) ?? 0
            guard let sav = pick["\(n).sav"], savSize > 0 else {
                throw Problem(message: "세이브 파일 \(n).sav이(가) 빠져 있습니다")
            }
            try validateSav(Data(contentsOf: sav), name: "\(n).sav")
            try move(sav, stage.appendingPathComponent("\(n).sav"))
            // A damaged-size thumbnail must not block a valid import.
            if let srs = pick["\(n).srs"],
               ((try? fm.attributesOfItem(atPath: srs.path))?[.size] as? Int) == srsSize {
                try move(srs, stage.appendingPathComponent("\(n).srs"))
            }
        }
        try move(indexURL, stage.appendingPathComponent("index.sav"))
        for files in dirs.values {
            for f in files.values where fm.fileExists(atPath: f.path) {
                try fm.removeItem(at: f)
            }
        }
        return nums.count
    }

    /// "index.sav" or "<1-9 digits>.sav/.srs" (already lowercased).
    private static func isSaveName(_ name: String) -> Bool {
        if name == "index.sav" { return true }
        guard name.hasSuffix(".sav") || name.hasSuffix(".srs") else { return false }
        let stem = name.dropLast(4)
        return (1...9).contains(stem.count) && stem.allSatisfy { $0.isNumber && $0.isASCII }
    }

    // MARK: - Whole-folder replace, with recovery

    /// Recover an interrupted swap before opening any save. A present
    /// current folder means the new set committed.
    static func recover(cur: URL, old: URL) throws {
        let fm = FileManager.default
        let tmp = URL(fileURLWithPath: old.path + ".tmp")
        var isDir: ObjCBool = false
        guard fm.fileExists(atPath: tmp.path, isDirectory: &isDir), isDir.boolValue else { return }
        if !fm.fileExists(atPath: cur.path) {
            try fm.createDirectory(at: cur.deletingLastPathComponent(),
                                   withIntermediateDirectories: true)
            try move(tmp, cur)
        } else {
            var curIsDir: ObjCBool = false
            guard fm.fileExists(atPath: cur.path, isDirectory: &curIsDir), curIsDir.boolValue else {
                throw Problem(message: "세이브 폴더가 손상되었습니다")
            }
            delete(old)
            try move(tmp, old)
        }
    }

    /// Replaces the current Save folder with `next` whole; what was there
    /// becomes `old`, so the last import can be undone (undoing swaps
    /// back the same way). Callers keep the game paused throughout.
    static func swap(cur: URL, next: URL, old: URL) throws {
        let fm = FileManager.default
        try recover(cur: cur, old: old)
        var isDir: ObjCBool = false
        guard fm.fileExists(atPath: next.path, isDirectory: &isDir), isDir.boolValue else {
            throw Problem(message: "가져올 세이브가 없습니다")
        }
        // Imported folder: mark it so the core never falls back to
        // Save/ files in the original game folder/zip (v1.3.30). An
        // undo (next == old) keeps whatever marker state it had.
        if next.standardizedFileURL != old.standardizedFileURL {
            let iso = next.appendingPathComponent(isolatedMarker)
            if !fm.fileExists(atPath: iso.path),
               !fm.createFile(atPath: iso.path, contents: nil) {
                throw Problem(message: "세이브 폴더를 격리하지 못했습니다")
            }
        }
        let tmp = URL(fileURLWithPath: old.path + ".tmp")
        if !fm.fileExists(atPath: cur.path) {
            try fm.createDirectory(at: cur, withIntermediateDirectories: true)
        }
        try move(cur, tmp)
        do {
            try move(next, cur)
        } catch {
            try? recover(cur: cur, old: old)
            throw error
        }
        try recover(cur: cur, old: old)
    }

    static func delete(_ url: URL) {
        try? FileManager.default.removeItem(at: url)
    }

    private static func move(_ src: URL, _ dst: URL) throws {
        let fm = FileManager.default
        guard !fm.fileExists(atPath: dst.path) else {
            throw Problem(message: "세이브를 옮기지 못했습니다")
        }
        try fm.moveItem(at: src, to: dst)
    }

    private static func syncFile(_ url: URL) {
        if let h = try? FileHandle(forWritingTo: url) {
            try? h.synchronize()
            try? h.close()
        }
    }
}

/// Minimal zip reader/writer for save transfer: stored entries out;
/// stored and deflated entries in (Android's ZipOutputStream and PC
/// tools deflate). Reading goes by the central directory, so data
/// descriptors are fine; sizes and CRCs are verified against the actual
/// inflated bytes, and inflation is capped, so a lying header cannot
/// expand past the limit. Zip64 is rejected: the size caps here are far
/// below its range.
private enum Zip {
    struct Entry {
        var name: String
        var isDirectory: Bool
        var uncompressedSize: Int
        var modified: Date?
        private var method: Int
        private var crc: UInt32
        private var compressed: Data

        fileprivate init(name: String, isDirectory: Bool, uncompressedSize: Int,
                         modified: Date?, method: Int, crc: UInt32, compressed: Data) {
            self.name = name
            self.isDirectory = isDirectory
            self.uncompressedSize = uncompressedSize
            self.modified = modified
            self.method = method
            self.crc = crc
            self.compressed = compressed
        }

        func data(maxSize: Int) throws -> Data {
            let out: Data
            switch method {
            case 0:
                out = compressed
            case 8:
                out = try Inflate.inflate(compressed, maxSize: maxSize)
            default:
                throw SaveTransfer.Problem(message: "zip 파일이 손상되었습니다")
            }
            guard out.count == uncompressedSize, CRC32.of(out) == crc else {
                throw SaveTransfer.Problem(message: "zip 파일이 손상되었습니다")
            }
            return out
        }
    }

    static func read(url: URL) throws -> [Entry] {
        let fm = FileManager.default
        let size = (try? fm.attributesOfItem(atPath: url.path))?[.size] as? Int ?? 0
        // Uncompressed content is capped at 128MB by the caller; a file
        // far beyond that cannot be a save zip worth reading into memory.
        guard size > 0, size <= 192 << 20, let data = try? Data(contentsOf: url) else {
            throw SaveTransfer.Problem(message: size > 192 << 20
                ? "세이브 파일이 너무 큽니다" : "zip 파일이 손상되었습니다")
        }
        let b = [UInt8](data)
        func u16(_ o: Int) -> Int { Int(b[o]) | Int(b[o + 1]) << 8 }
        func u32(_ o: Int) -> Int {
            Int(b[o]) | Int(b[o + 1]) << 8 | Int(b[o + 2]) << 16 | Int(b[o + 3]) << 24
        }
        // End of central directory: last record, comment up to 64K.
        var eocd = -1
        let floor = max(0, b.count - 22 - 65536)
        var i = b.count - 22
        while i >= floor {
            if u32(i) == 0x0605_4B50, i + 22 + u16(i + 20) == b.count { eocd = i; break }
            i -= 1
        }
        guard eocd >= 0 else {
            throw SaveTransfer.Problem(message: "zip 파일이 손상되었습니다")
        }
        let count = u16(eocd + 10)
        var p = u32(eocd + 16)
        guard count <= 25000 else {
            throw SaveTransfer.Problem(message: "zip 항목이 너무 많거나 이름이 너무 깁니다")
        }
        guard count != 0xFFFF, p != 0xFFFF_FFFF else {
            throw SaveTransfer.Problem(message: "zip 파일이 손상되었습니다")
        }
        var entries: [Entry] = []
        for _ in 0..<count {
            guard p + 46 <= b.count, u32(p) == 0x0201_4B50 else {
                throw SaveTransfer.Problem(message: "zip 파일이 손상되었습니다")
            }
            let flags = u16(p + 8), method = u16(p + 10)
            let mtime = u16(p + 12), mdate = u16(p + 14)
            let crc = UInt32(u32(p + 16))
            let csize = u32(p + 20), usize = u32(p + 24)
            let nlen = u16(p + 28), elen = u16(p + 30), clen = u16(p + 32)
            let local = u32(p + 42)
            guard flags & 1 == 0, method == 0 || method == 8,
                  csize != 0xFFFF_FFFF, usize != 0xFFFF_FFFF, local != 0xFFFF_FFFF,
                  p + 46 + nlen + elen + clen <= b.count else {
                throw SaveTransfer.Problem(message: "zip 파일이 손상되었습니다")
            }
            let nameBytes = Array(b[(p + 46)..<(p + 46 + nlen)])
            // Save names are ASCII; latin-1 keeps any other bytes 1:1 so
            // the name checks below simply do not match them.
            let name = String(bytes: nameBytes, encoding: .isoLatin1) ?? ""
            guard local + 30 <= b.count, u32(local) == 0x0403_4B50 else {
                throw SaveTransfer.Problem(message: "zip 파일이 손상되었습니다")
            }
            let dataStart = local + 30 + u16(local + 26) + u16(local + 28)
            guard dataStart >= 0, dataStart + csize <= b.count else {
                throw SaveTransfer.Problem(message: "zip 파일이 손상되었습니다")
            }
            entries.append(Entry(
                name: name,
                isDirectory: name.hasSuffix("/") || name.hasSuffix("\\"),
                uncompressedSize: usize,
                modified: dosDate(time: mtime, date: mdate),
                method: method, crc: crc,
                compressed: Data(b[dataStart..<(dataStart + csize)])))
            p += 46 + nlen + elen + clen
        }
        return entries
    }

    static func writeStored(entries: [(name: String, data: Data, time: Date?)],
                            to url: URL) throws {
        var out = Data()
        var central = Data()
        func u16(_ v: Int, into d: inout Data) {
            d.append(UInt8(v & 0xFF)); d.append(UInt8((v >> 8) & 0xFF))
        }
        func u32(_ v: Int, into d: inout Data) {
            for s in [0, 8, 16, 24] { d.append(UInt8((v >> s) & 0xFF)) }
        }
        for e in entries {
            let name = [UInt8](e.name.utf8)
            let crc = CRC32.of(e.data)
            let (mtime, mdate) = dosTime(e.time)
            let offset = out.count
            u32(0x0403_4B50, into: &out)
            u16(20, into: &out)          // version needed
            u16(0x0800, into: &out)      // UTF-8 names
            u16(0, into: &out)           // stored
            u16(mtime, into: &out); u16(mdate, into: &out)
            u32(Int(crc), into: &out)
            u32(e.data.count, into: &out); u32(e.data.count, into: &out)
            u16(name.count, into: &out); u16(0, into: &out)
            out.append(contentsOf: name)
            out.append(e.data)

            u32(0x0201_4B50, into: &central)
            u16(20, into: &central)      // version made by
            u16(20, into: &central)
            u16(0x0800, into: &central)
            u16(0, into: &central)
            u16(mtime, into: &central); u16(mdate, into: &central)
            u32(Int(crc), into: &central)
            u32(e.data.count, into: &central); u32(e.data.count, into: &central)
            u16(name.count, into: &central)
            u16(0, into: &central); u16(0, into: &central)   // extra, comment
            u16(0, into: &central); u16(0, into: &central)   // disk, internal attrs
            u32(0, into: &central)                           // external attrs
            u32(offset, into: &central)
            central.append(contentsOf: name)
        }
        let centralOffset = out.count
        out.append(central)
        u32(0x0605_4B50, into: &out)
        u16(0, into: &out); u16(0, into: &out)
        u16(entries.count, into: &out); u16(entries.count, into: &out)
        u32(central.count, into: &out); u32(centralOffset, into: &out)
        u16(0, into: &out)
        try out.write(to: url)
    }

    private static func dosDate(time: Int, date: Int) -> Date? {
        guard date != 0 else { return nil }
        var c = DateComponents()
        c.year = 1980 + (date >> 9)
        c.month = (date >> 5) & 0xF
        c.day = date & 0x1F
        c.hour = time >> 11
        c.minute = (time >> 5) & 0x3F
        c.second = (time & 0x1F) * 2
        guard (1...12).contains(c.month ?? 0), (1...31).contains(c.day ?? 0) else { return nil }
        return Calendar(identifier: .gregorian).date(from: c)
    }

    private static func dosTime(_ date: Date?) -> (Int, Int) {
        guard let date else { return (0, 0x21) }   // 1980-01-01
        let c = Calendar(identifier: .gregorian)
            .dateComponents([.year, .month, .day, .hour, .minute, .second], from: date)
        let year = min(2107, max(1980, c.year ?? 1980))
        let d = (year - 1980) << 9 | (c.month ?? 1) << 5 | (c.day ?? 1)
        let t = (c.hour ?? 0) << 11 | (c.minute ?? 0) << 5 | (c.second ?? 0) / 2
        return (t, d)
    }
}

private enum CRC32 {
    private static let table: [UInt32] = (0..<256).map { i in
        var c = UInt32(i)
        for _ in 0..<8 { c = c & 1 != 0 ? 0xEDB8_8320 ^ (c >> 1) : c >> 1 }
        return c
    }
    static func of(_ data: Data) -> UInt32 {
        var c: UInt32 = 0xFFFF_FFFF
        for byte in data { c = table[Int((c ^ UInt32(byte)) & 0xFF)] ^ (c >> 8) }
        return c ^ 0xFFFF_FFFF
    }
}

/// Raw DEFLATE (RFC 1951) decoder, output capped. Written out instead of
/// depending on a zlib module import the bridging setup does not expose.
private enum Inflate {
    private struct Bits {
        let bytes: [UInt8]
        var pos = 0          // byte position
        var bitBuf: UInt32 = 0
        var bitCnt = 0
        mutating func bits(_ n: Int) throws -> Int {
            while bitCnt < n {
                guard pos < bytes.count else { throw damaged() }
                bitBuf |= UInt32(bytes[pos]) << bitCnt
                pos += 1
                bitCnt += 8
            }
            let v = Int(bitBuf & ((UInt32(1) << n) - 1))
            bitBuf >>= n
            bitCnt -= n
            return v
        }
        mutating func alignByte() {
            let drop = bitCnt % 8
            bitBuf >>= drop
            bitCnt -= drop
        }
    }

    private struct Huffman {
        var counts = [Int](repeating: 0, count: 16)
        var symbols: [Int] = []
        init(lengths: [Int]) throws {
            for l in lengths {
                guard (0...15).contains(l) else { throw damaged() }
                counts[l] += 1
            }
            guard counts[0] < lengths.count else { throw damaged() }
            // Over-subscribed or incomplete codes are damaged, except the
            // one-symbol code deflate allows for distances.
            var left = 1
            for len in 1...15 {
                left <<= 1
                left -= counts[len]
                guard left >= 0 else { throw damaged() }
            }
            if left > 0 {
                let total = lengths.count - counts[0]
                guard total == 1 else { throw damaged() }
            }
            var offs = [Int](repeating: 0, count: 16)
            for len in 1..<15 { offs[len + 1] = offs[len] + counts[len] }
            symbols = [Int](repeating: 0, count: lengths.count - counts[0])
            for (sym, l) in lengths.enumerated() where l != 0 {
                symbols[offs[l]] = sym
                offs[l] += 1
            }
        }
        func decode(_ bits: inout Bits) throws -> Int {
            var code = 0, first = 0, index = 0
            for len in 1...15 {
                code |= try bits.bits(1)
                let count = counts[len]
                if code - first < count { return symbols[index + (code - first)] }
                index += count
                first = (first + count) << 1
                code <<= 1
            }
            throw damaged()
        }
    }

    private static func damaged() -> SaveTransfer.Problem {
        SaveTransfer.Problem(message: "zip 파일이 손상되었습니다")
    }

    private static let lengthBase = [3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
                                     35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258]
    private static let lengthExtra = [0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
                                      3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0]
    private static let distBase = [1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
                                   257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
                                   8193, 12289, 16385, 24577]
    private static let distExtra = [0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
                                    7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13]

    static func inflate(_ data: Data, maxSize: Int) throws -> Data {
        var bits = Bits(bytes: [UInt8](data))
        var out = [UInt8]()
        out.reserveCapacity(min(maxSize, 1 << 20))
        while true {
            let last = try bits.bits(1)
            let blockType = try bits.bits(2)
            switch blockType {
            case 0:   // stored
                bits.alignByte()
                // Whole bytes still buffered come first.
                var header: [UInt8] = []
                while header.count < 4 {
                    if bits.bitCnt >= 8 {
                        header.append(UInt8(bits.bitBuf & 0xFF))
                        bits.bitBuf >>= 8
                        bits.bitCnt -= 8
                    } else {
                        guard bits.pos < bits.bytes.count else { throw damaged() }
                        header.append(bits.bytes[bits.pos])
                        bits.pos += 1
                    }
                }
                let len = Int(header[0]) | Int(header[1]) << 8
                let nlen = Int(header[2]) | Int(header[3]) << 8
                guard len == (~nlen & 0xFFFF) else { throw damaged() }
                guard out.count + len <= maxSize else {
                    throw SaveTransfer.Problem(message: "세이브 파일이 너무 큽니다")
                }
                for _ in 0..<len {
                    if bits.bitCnt >= 8 {
                        out.append(UInt8(bits.bitBuf & 0xFF))
                        bits.bitBuf >>= 8
                        bits.bitCnt -= 8
                    } else {
                        guard bits.pos < bits.bytes.count else { throw damaged() }
                        out.append(bits.bytes[bits.pos])
                        bits.pos += 1
                    }
                }
            case 1, 2:
                let lit: Huffman, dist: Huffman
                if blockType == 1 {
                    lit = try Huffman(lengths: (0..<288).map {
                        $0 < 144 ? 8 : $0 < 256 ? 9 : $0 < 280 ? 7 : 8
                    })
                    dist = try Huffman(lengths: [Int](repeating: 5, count: 32))
                } else {
                    let hlit = try bits.bits(5) + 257
                    let hdist = try bits.bits(5) + 1
                    let hclen = try bits.bits(4) + 4
                    guard hlit <= 288, hdist <= 32 else { throw damaged() }
                    let order = [16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15]
                    var clen = [Int](repeating: 0, count: 19)
                    for i in 0..<hclen { clen[order[i]] = try bits.bits(3) }
                    let code = try Huffman(lengths: clen)
                    var lengths: [Int] = []
                    while lengths.count < hlit + hdist {
                        let sym = try code.decode(&bits)
                        switch sym {
                        case 0...15:
                            lengths.append(sym)
                        case 16:
                            guard let prev = lengths.last else { throw damaged() }
                            lengths.append(contentsOf: repeatElement(prev, count: try bits.bits(2) + 3))
                        case 17:
                            lengths.append(contentsOf: repeatElement(0, count: try bits.bits(3) + 3))
                        case 18:
                            lengths.append(contentsOf: repeatElement(0, count: try bits.bits(7) + 11))
                        default:
                            throw damaged()
                        }
                    }
                    guard lengths.count == hlit + hdist else { throw damaged() }
                    lit = try Huffman(lengths: Array(lengths[0..<hlit]))
                    dist = try Huffman(lengths: Array(lengths[hlit...]))
                }
                while true {
                    let sym = try lit.decode(&bits)
                    if sym < 256 {
                        guard out.count < maxSize else {
                            throw SaveTransfer.Problem(message: "세이브 파일이 너무 큽니다")
                        }
                        out.append(UInt8(sym))
                    } else if sym == 256 {
                        break
                    } else {
                        let li = sym - 257
                        guard li < lengthBase.count else { throw damaged() }
                        let length = lengthBase[li] + (try bits.bits(lengthExtra[li]))
                        let dsym = try dist.decode(&bits)
                        guard dsym < distBase.count else { throw damaged() }
                        let distance = distBase[dsym] + (try bits.bits(distExtra[dsym]))
                        guard distance <= out.count else { throw damaged() }
                        guard out.count + length <= maxSize else {
                            throw SaveTransfer.Problem(message: "세이브 파일이 너무 큽니다")
                        }
                        var from = out.count - distance
                        for _ in 0..<length {
                            out.append(out[from])
                            from += 1
                        }
                    }
                }
            default:
                throw damaged()
            }
            if last == 1 { break }
        }
        return Data(out)
    }

}
