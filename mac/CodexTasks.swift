import Foundation

struct CodexTaskStatus: Equatable {
    var active: UInt8?
    var completed = false
    var needsInput = false
}

func syncStatusPacket(active: UInt8?, quotaFailed: Bool, completed: Bool,
                      needsInput: Bool = false, disabled: Bool = false) -> Data {
    if disabled { return Data([1, 16, 0]) }
    let alert = active != nil && completed
    let flags: UInt8 = (quotaFailed ? 1 : 0) | (active == nil ? 0 : 2) | (alert ? 4 : 0) | (alert && needsInput ? 8 : 0)
    return Data([1, flags, active ?? 0])
}

/// 判断本轮回复尾部是否在向用户提问、请求确认或要求做选择（用于区分「任务完成」与「等待确认」）。
func messageNeedsUserInput(_ text: String?) -> Bool {
    guard let text else { return false }
    // 先移除代码块，避免代码片段中的问号、注释或关键词干扰判断。
    let withoutCodeBlocks = text.replacingOccurrences(of: #"```[\s\S]*?```"#, with: "", options: .regularExpression)
    let lines = withoutCodeBlocks
        .trimmingCharacters(in: .whitespacesAndNewlines)
        .split(whereSeparator: \.isNewline)
        .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
        .filter { line in
            guard !line.isEmpty else { return false }
            if line.range(of: #"^[-*_]{3,}$"#, options: .regularExpression) != nil { return false }
            if line.range(of: #"^!\[[^\]]*\]\([^)]+\)$"#, options: .regularExpression) != nil { return false }
            return true
        }
    guard let last = lines.last else { return false }
    func stripCodeAndURLs(_ raw: String) -> String {
        raw
            .replacingOccurrences(of: #"`[^`]*`"#, with: "", options: .regularExpression)
            .replacingOccurrences(of: #"(?:https?|file)://\S+"#, with: "", options: .regularExpression)
    }
    // 仅检测最后一行非引用/非表格正文中的问号，避免前文说明或行内代码里的 `?` 误触。
    if !last.hasPrefix(">") && !last.hasPrefix("|") {
        let cleanedLast = stripCodeAndURLs(last)
        if cleanedLast.contains("？") || cleanedLast.contains("?") {
            return true
        }
    }
    let tailRaw = String(lines.suffix(4).joined(separator: "\n").suffix(320))
    let tail = stripCodeAndURLs(tailRaw)
    if tail.range(
        of: #"(请确认|等待你确认|确认后我|请回复|回复.{0,12}(?:确认|批准|即可)|请告诉我你的|你的决定|选哪|哪一种|哪一个|确认一下|是否继续|请选择|你选|你看.*还是|你更倾向|还是\s*\**[ABC]\b)"#,
        options: .regularExpression
    ) != nil {
        return true
    }
    // 以 B./C. 选项列表结尾时（且前文含 A.），通常是在等用户挑选方案。
    if last.range(of: #"^(?:[-*]\s*)?\**[BC][.、)）]"#, options: .regularExpression) != nil &&
        tailRaw.range(of: #"(?:^|\n)(?:[-*]\s*)?\**A[.、)）]"#, options: .regularExpression) != nil {
        return true
    }
    if tail.range(
        of: #"\b(would you like|do you want|which option|please confirm|should i proceed|waiting for your confirmation)\b"#,
        options: [.regularExpression, .caseInsensitive]
    ) != nil {
        return true
    }
    return false
}

final class CodexTaskJournal {
    private struct Event: Decodable {
        struct Payload: Decodable {
            let type: String
            let turnId: String?
            let rootTurnId: String?
            let completedAt: Int?
            let lastAgentMessage: String?
        }
        let type: String
        let payload: Payload
    }

    private struct Session {
        var cursor: UInt64 = 0
        var active: Set<String> = []
        var isSubagent: Bool?
    }

    private static let lifecycleTags = ["task_started", "task_complete", "turn_aborted"]
        .map { Data(("\"" + $0 + "\"").utf8) }
    private static let baselineLimit: UInt64 = 8 * 1024 * 1024
    private let root: URL
    private var sessions: [URL: Session] = [:]
    private var previousScan: Date?
    private let decoder: JSONDecoder

    init(root: URL? = nil) {
        let home = ProcessInfo.processInfo.environment["CODEX_HOME"].map { URL(fileURLWithPath: $0) }
            ?? FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent(".codex")
        self.root = root ?? home.appendingPathComponent("sessions")
        decoder = JSONDecoder()
        decoder.keyDecodingStrategy = .convertFromSnakeCase
    }

    // Cross-session work can have a different root turn even in a user-visible session.
    private static func readIsSubagent(_ file: FileHandle) throws -> Bool? {
        var line = Data()
        while line.count < Int(baselineLimit) {
            let count = min(16 * 1024, Int(baselineLimit) - line.count)
            guard let chunk = try file.read(upToCount: count), !chunk.isEmpty else { return nil }
            guard let newline = chunk.firstIndex(of: 10) else {
                line.append(chunk)
                continue
            }
            line.append(chunk[..<newline])
            guard let meta = (try? JSONSerialization.jsonObject(with: line)) as? [String: Any],
                  meta["type"] as? String == "session_meta",
                  let payload = meta["payload"] as? [String: Any] else { return nil }
            if let source = payload["source"] as? String { return source == "subagent" }
            if let source = payload["source"] as? [String: Any], source["subagent"] != nil { return true }
            return nil
        }
        return nil
    }

    func scan(now: Date = Date(), baseline: Bool = false) -> CodexTaskStatus {
        if baseline { sessions.removeAll(); previousScan = nil }
        // 最近写入的会话来自同一台 Mac。只消费生命周期记录，旧完成事件用于建立基线。
        let keys: Set<URLResourceKey> = [.contentModificationDateKey, .fileSizeKey, .isRegularFileKey]
        var candidates: [(URL, Date, Int)] = []
        var scanFailed = false
        guard let files = FileManager.default.enumerator(
            at: root, includingPropertiesForKeys: Array(keys),
            options: [.skipsHiddenFiles, .skipsPackageDescendants],
            errorHandler: { _, _ in scanFailed = true; return false }
        ) else { return CodexTaskStatus(active: nil) }
        do {
            for case let file as URL in files where file.pathExtension == "jsonl" {
                let attrs = try file.resourceValues(forKeys: keys)
                guard attrs.isRegularFile == true, let updated = attrs.contentModificationDate,
                      now.timeIntervalSince(updated) < 7200, let size = attrs.fileSize else { continue }
                candidates.append((file, updated, size))
            }
        } catch { return CodexTaskStatus(active: nil) }
        if scanFailed { return CodexTaskStatus(active: nil) }

        var next: [URL: Session] = [:]
        var completed = false
        var needsInput = false
        do {
            for (file, _, bytes) in candidates.sorted(by: { $0.1 > $1.1 }).prefix(64) {
                var state = sessions[file] ?? Session()
                let size = UInt64(bytes)
                if size < state.cursor { state = Session() }
                if state.isSubagent == true {
                    next[file] = state
                    continue
                }
                // 首次连接时长任务的开始事件可能已经隔了许多输出和附件。
                // 用较长的尾段建立基线，随后只处理追加内容。
                let limit: UInt64 = state.cursor == 0 ? Self.baselineLimit : 512 * 1024
                let floor = size > limit ? size - limit : 0
                let start = max(floor, state.cursor)
                if start != state.cursor { state.active.removeAll() }
                if start < size {
                    let handle = try FileHandle(forReadingFrom: file)
                    defer { try? handle.close() }
                    if state.cursor == 0 {
                        state.isSubagent = try Self.readIsSubagent(handle)
                        if state.isSubagent == true {
                            state.cursor = size
                            next[file] = state
                            continue
                        }
                    }
                    try handle.seek(toOffset: start)
                    if let chunk = try handle.read(upToCount: Int(size - start)) {
                        var lineStart = chunk.startIndex
                        var skipFirst = start != state.cursor
                        // 光标停在最后一个换行，下一次可以继续消费尚未写完的记录。
                        for lineEnd in chunk.indices where chunk[lineEnd] == 10 {
                            defer { lineStart = lineEnd + 1 }
                            guard !skipFirst else { skipFirst = false; continue }
                            let line = chunk[lineStart..<lineEnd]
                            guard Self.lifecycleTags.contains(where: { line.range(of: $0) != nil }),
                                  let event = try? decoder.decode(Event.self, from: line),
                                  event.type == "event_msg", let turn = event.payload.turnId,
                                  state.isSubagent == false || event.payload.rootTurnId == nil ||
                                    event.payload.rootTurnId == turn else { continue }
                            switch event.payload.type {
                            case "task_started": state.active.insert(turn)
                            case "task_complete":
                                let seen = state.active.remove(turn) != nil
                                if seen, let previousScan, let finished = event.payload.completedAt,
                                   finished >= Int(previousScan.timeIntervalSince1970),
                                   finished <= Int(now.timeIntervalSince1970) {
                                    completed = true
                                    if messageNeedsUserInput(event.payload.lastAgentMessage) {
                                        needsInput = true
                                    }
                                }
                            case "turn_aborted": state.active.remove(turn)
                            default: break
                            }
                        }
                        state.cursor = start + UInt64(lineStart)
                    }
                }
                next[file] = state
            }
        } catch {
            return CodexTaskStatus(active: nil)
        }
        sessions = next
        previousScan = now
        let count = sessions.values.reduce(0) { $0 + $1.active.count }
        return CodexTaskStatus(active: UInt8(clamping: count), completed: completed, needsInput: completed && needsInput)
    }
}
