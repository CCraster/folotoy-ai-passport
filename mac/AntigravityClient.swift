import Foundation
import Darwin

struct AntigravityQuotaData: Equatable {
    var windows: [QuotaWindow] = [QuotaWindow(), QuotaWindow()]
    var credits: UInt32?
    var usageFailed = false
}

extension QuotaWindow: Equatable {
    static func == (lhs: QuotaWindow, rhs: QuotaWindow) -> Bool {
        lhs.minutes == rhs.minutes && lhs.remaining == rhs.remaining && lhs.resetAt == rhs.resetAt
    }
}

private func parseAntigravityTimestamp(_ raw: String?) -> UInt32 {
    guard let raw, !raw.isEmpty else { return 0 }
    let fractional = ISO8601DateFormatter()
    fractional.formatOptions = [.withInternetDateTime, .withFractionalSeconds]
    let plain = ISO8601DateFormatter()
    plain.formatOptions = [.withInternetDateTime]
    guard let date = fractional.date(from: raw) ?? plain.date(from: raw) else { return 0 }
    let seconds = date.timeIntervalSince1970
    guard seconds >= 1_700_000_000, seconds <= 4_102_444_800 else { return 0 }
    return UInt32(seconds)
}

func decodeAntigravityUsage(_ data: Data) throws -> [QuotaWindow] {
    struct Bucket: Decodable {
        let id: String?
        let name: String?
        let window: String?
        let remainingFraction: Double?
        let resetTime: String?
    }
    struct Group: Decodable {
        let name: String?
        let buckets: [Bucket]?
    }
    struct Payload: Decodable {
        let groups: [Group]?
    }
    struct Command: Decodable {
        let data: Payload?
    }
    struct Envelope: Decodable {
        let status: String?
        let command: Command?
    }
    let decoder = JSONDecoder()
    decoder.keyDecodingStrategy = .convertFromSnakeCase
    let envelope = try decoder.decode(Envelope.self, from: data)
    guard envelope.status == nil || envelope.status == "SUCCESS" else { throw ReadError.unavailable }
    guard let groups = envelope.command?.data?.groups else { throw ReadError.protocolError }
    let geminiGroup = groups.first { group in
        if let name = group.name?.lowercased(), name.contains("gemini") { return true }
        return (group.buckets ?? []).contains { ($0.id ?? "").lowercased().hasPrefix("gemini") }
    }
    guard let buckets = geminiGroup?.buckets else { throw ReadError.protocolError }
    var fiveHour: QuotaWindow?
    var weekly: QuotaWindow?
    for bucket in buckets {
        guard let fraction = bucket.remainingFraction, fraction.isFinite, (0...1).contains(fraction) else {
            throw ReadError.protocolError
        }
        let remaining = UInt8((fraction * 100).rounded())
        let resetAt = parseAntigravityTimestamp(bucket.resetTime)
        let windowTag = (bucket.window ?? "").lowercased()
        let idTag = (bucket.id ?? "").lowercased()
        let nameTag = (bucket.name ?? "").lowercased()
        if windowTag == "5h" || idTag.contains("5h") || nameTag.contains("five hour") {
            fiveHour = QuotaWindow(minutes: 300, remaining: remaining, resetAt: resetAt)
        } else if windowTag == "weekly" || idTag.contains("weekly") || nameTag.contains("weekly") {
            weekly = QuotaWindow(minutes: 10080, remaining: remaining, resetAt: resetAt)
        }
    }
    let ordered = [fiveHour, weekly].compactMap { $0 }
    guard !ordered.isEmpty else { throw ReadError.unavailable }
    return [ordered[0], ordered.count > 1 ? ordered[1] : QuotaWindow()]
}

func decodeAntigravityCredits(_ data: Data) throws -> UInt32 {
    struct Payload: Decodable {
        let remainingCredits: Int64?
    }
    struct Command: Decodable {
        let data: Payload?
    }
    struct Envelope: Decodable {
        let status: String?
        let command: Command?
    }
    let decoder = JSONDecoder()
    decoder.keyDecodingStrategy = .convertFromSnakeCase
    let envelope = try decoder.decode(Envelope.self, from: data)
    guard envelope.status == nil || envelope.status == "SUCCESS" else { throw ReadError.unavailable }
    guard let credits = envelope.command?.data?.remainingCredits,
          credits >= 0, credits <= Int64(UInt32.max) else { throw ReadError.protocolError }
    return UInt32(credits)
}

private func runAgyCommand(agy: String, arguments: [String], cancellation: QueryCancellation) throws -> Data {
    let process = Process()
    let output = Pipe()
    process.executableURL = URL(fileURLWithPath: agy)
    process.arguments = arguments
    var environment = ProcessInfo.processInfo.environment
    let agyDirectory = URL(fileURLWithPath: agy).deletingLastPathComponent().path
    environment["PATH"] = agyDirectory + ":/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin" +
        (environment["PATH"].map { ":" + $0 } ?? "")
    process.environment = environment
    process.standardInput = FileHandle.nullDevice
    process.standardOutput = output
    process.standardError = FileHandle.nullDevice
    try cancellation.start(process)
    let child = process.processIdentifier
    let timeout = DispatchWorkItem {
        if process.isRunning { _ = kill(child, SIGKILL) }
    }
    DispatchQueue.global(qos: .utility).asyncAfter(deadline: .now() + 25, execute: timeout)
    defer {
        if process.isRunning { process.terminate() }
        process.waitUntilExit()
        timeout.cancel()
    }
    var collected = Data()
    while collected.count < 512 * 1024 {
        let chunk = output.fileHandleForReading.availableData
        if chunk.isEmpty { break }
        collected.append(chunk)
    }
    process.waitUntilExit()
    guard process.terminationStatus == 0 else { throw ReadError.unavailable }
    // agy 偶发在 JSON 前后带空白行，截取外层 JSON 对象。
    guard let start = collected.firstIndex(of: 0x7b), let end = collected.lastIndex(of: 0x7d), start <= end else {
        throw ReadError.protocolError
    }
    return Data(collected[start...end])
}

func readAntigravityLimits(agy: String, includeCredits: Bool = true,
                           cancellation: QueryCancellation = QueryCancellation()) -> (data: AntigravityQuotaData, error: Error?) {
    var result = AntigravityQuotaData()
    var firstError: Error?
    do {
        let usageRaw = try runAgyCommand(agy: agy, arguments: ["usage", "--json"], cancellation: cancellation)
        result.windows = try decodeAntigravityUsage(usageRaw)
    } catch {
        result.usageFailed = true
        firstError = error
    }
    // 常规后台轮询按降频策略跳过 /credits，除非额度将耗尽（<= 5%）需要实时观察 AI 点数。
    let lowQuota = !result.usageFailed && result.windows.contains { $0.minutes > 0 && $0.remaining <= 5 }
    if includeCredits || lowQuota {
        do {
            let creditsRaw = try runAgyCommand(agy: agy, arguments: ["-p", "/credits", "--output-format", "json"], cancellation: cancellation)
            result.credits = try decodeAntigravityCredits(creditsRaw)
        } catch {
            if firstError == nil { firstError = error }
        }
    }
    return (result, firstError)
}

// 24 字节组合帧：首字节版本 1，第 2 字节标志（失败/点数已知/已配置），时间戳，2×7 字节窗口与 4 字节 AI 点数。
func agyQuotaPacket(at date: Date, configured: Bool, data: AntigravityQuotaData?) -> Data {
    if !configured {
        return Data([1] + Array(repeating: 0, count: 23))
    }
    var flags: UInt8 = 4
    if data == nil || data?.usageFailed == true { flags |= 1 }
    if data?.credits != nil { flags |= 2 }
    var bytes = Data([1, flags])
    func append<T: FixedWidthInteger>(_ value: T) {
        var little = value.littleEndian
        withUnsafeBytes(of: &little) { bytes.append(contentsOf: $0) }
    }
    let timestamp: UInt32 = (data != nil && data?.usageFailed == false) ? UInt32(date.timeIntervalSince1970) : 0
    append(timestamp)
    let windows = data?.windows ?? [QuotaWindow(), QuotaWindow()]
    for index in 0..<2 {
        let window = index < windows.count ? windows[index] : QuotaWindow()
        append(window.minutes); append(window.remaining); append(window.resetAt)
    }
    append(data?.credits ?? 0)
    return bytes
}

// 4 字节 Gemini 任务状态帧：与 Codex 3 字节状态包区分长度，兼容旧固件。
func agyStatusPacket(configured: Bool, active: UInt8?, completed: Bool, needsInput: Bool = false) -> Data {
    guard configured else { return Data([1, 0, 0, 0]) }
    let alert = active != nil && completed
    let flags: UInt8 = 1 | (active == nil ? 0 : 2) | (alert ? 4 : 0) | (alert && needsInput ? 8 : 0)
    return Data([1, flags, active ?? 0, 0])
}

func defaultAntigravityExecutable() -> String? {
    let home = FileManager.default.homeDirectoryForCurrentUser
    let path = ProcessInfo.processInfo.environment["PATH"] ?? ""
    let candidates = [
        home.appendingPathComponent(".local/bin/agy").path,
        "/opt/homebrew/bin/agy",
        "/usr/local/bin/agy",
    ] + path.split(separator: ":").map { String($0) + "/agy" }
    return candidates.first { candidate in
        guard candidate.hasPrefix("/") else { return false }
        let file = URL(fileURLWithPath: candidate).resolvingSymlinksInPath()
        let attrs = try? file.resourceValues(forKeys: [.isRegularFileKey])
        return attrs?.isRegularFile == true && FileManager.default.isExecutableFile(atPath: file.path)
    }
}

/// 通过只读扫描 Antigravity 原生落盘的 transcript.jsonl 统计本机顶层活跃会话与任务完成事件。
final class AntigravityTaskJournal {
    private struct Step: Decodable {
        let stepIndex: Int?
        let source: String?
        let type: String?
        let status: String?
        let createdAt: String?
        let content: String?
        let toolCalls: [ToolCall]?
        struct ToolCall: Decodable {
            let name: String?
        }
    }

    private struct TailState {
        let last: Step
        let hasOpenBackgroundTask: Bool
    }

    private static let tailLimit: UInt64 = 512 * 1024
    private static let staleActiveSeconds: TimeInterval = 900
    private let roots: [URL]
    private var activeFiles: Set<URL> = []
    private var lastTerminalStep: [URL: Int] = [:]
    private var topLevelCache: [URL: Bool] = [:]
    private var previousScan: Date?
    private let decoder: JSONDecoder

    init(roots: [URL]? = nil) {
        if let roots {
            self.roots = roots
        } else {
            let gemini = FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent(".gemini")
            self.roots = [
                gemini.appendingPathComponent("antigravity/brain"),
                gemini.appendingPathComponent("antigravity-cli/brain"),
                gemini.appendingPathComponent("antigravity-ide/brain"),
            ]
        }
        decoder = JSONDecoder()
        decoder.keyDecodingStrategy = .convertFromSnakeCase
    }

    private func isTopLevelConversation(_ file: URL) -> Bool {
        if let cached = topLevelCache[file] { return cached }
        guard let handle = try? FileHandle(forReadingFrom: file) else { return false }
        defer { try? handle.close() }
        var line = Data()
        while line.count < 256 * 1024 {
            guard let chunk = try? handle.read(upToCount: 16 * 1024), !chunk.isEmpty else { break }
            if let newline = chunk.firstIndex(of: 10) {
                line.append(chunk[..<newline])
                break
            }
            line.append(chunk)
        }
        guard !line.isEmpty, let first = try? decoder.decode(Step.self, from: line) else { return false }
        let result = first.source == "USER_EXPLICIT" && first.type == "USER_INPUT"
        topLevelCache[file] = result
        return result
    }

    private static func extractMatch(_ text: String, prefix: String, terminators: CharacterSet) -> String? {
        guard let range = text.range(of: prefix) else { return nil }
        let rest = text[range.upperBound...]
        let end = rest.firstIndex { $0.unicodeScalars.allSatisfy { terminators.contains($0) } } ?? rest.endIndex
        let value = String(rest[..<end])
        return value.isEmpty ? nil : value
    }

    private static func stripToolHeaders(_ text: String) -> Substring {
        var rest = text[...]
        while rest.hasPrefix("Created At: ") || rest.hasPrefix("Completed At: ") {
            guard let newline = rest.firstIndex(of: "\n") else { return "" }
            rest = rest[rest.index(after: newline)...]
        }
        return rest
    }

    private func inspectTail(_ file: URL, size: UInt64) -> TailState? {
        guard size > 0, let handle = try? FileHandle(forReadingFrom: file) else { return nil }
        defer { try? handle.close() }
        let start = size > Self.tailLimit ? size - Self.tailLimit : 0
        do {
            try handle.seek(toOffset: start)
            guard let chunk = try handle.read(upToCount: Int(size - start)), !chunk.isEmpty else { return nil }
            let lines = chunk.split(separator: 10, omittingEmptySubsequences: true)
            var last: Step?
            var openTasks: Set<String> = []
            var openSubagents: Set<String> = []
            // 顺序扫描尾段：后台命令与子 Agent 分开追踪，防止后台命令的「still running after 60s」心跳通过 sender= 误清 openTasks。
            for slice in lines {
                guard let step = try? decoder.decode(Step.self, from: Data(slice)) else { continue }
                last = step
                if step.type == "GENERIC", step.status == "RUNNING", let content = step.content {
                    let body = Self.stripToolHeaders(content)
                    if body.hasPrefix("Tool is running as a background task with task id: "),
                       let taskID = Self.extractMatch(String(body), prefix: "Tool is running as a background task with task id: ",
                                                      terminators: .whitespacesAndNewlines) {
                        openTasks.insert(taskID)
                    }
                } else if step.type == "GENERIC", step.status == "DONE", let content = step.content {
                    let body = Self.stripToolHeaders(content)
                    if body.hasPrefix("Created the following subagent:\n{"),
                       let subagentID = Self.extractMatch(String(body), prefix: "\"conversationId\": \"",
                                                          terminators: CharacterSet(charactersIn: "\"\n\r")) {
                        openSubagents.insert(subagentID)
                    }
                } else if step.type == "SYSTEM_MESSAGE", let content = step.content {
                    if let taskID = Self.extractMatch(content, prefix: "Task id \"",
                                                      terminators: CharacterSet(charactersIn: "\"\n\r")) {
                        openTasks.remove(taskID)
                    }
                    if let senderID = Self.extractMatch(content, prefix: "sender=",
                                                        terminators: .whitespacesAndNewlines) {
                        openSubagents.remove(senderID)
                    }
                } else if step.status == "ERROR" || step.status == "CANCELLED" || step.status == "CANCELED" {
                    // 对话被中止时清理遗留后台标记，避免长期卡在“进行中”。
                    openTasks.removeAll()
                    openSubagents.removeAll()
                }
            }
            guard let last else { return nil }
            return TailState(last: last, hasOpenBackgroundTask: !openTasks.isEmpty || !openSubagents.isEmpty)
        } catch { return nil }
    }

    func scan(now: Date = Date(), baseline: Bool = false) -> CodexTaskStatus {
        if baseline {
            activeFiles.removeAll()
            lastTerminalStep.removeAll()
            topLevelCache.removeAll()
            previousScan = nil
        }
        var existingRoot = false
        var candidates: [(URL, Date, UInt64)] = []
        let keys: Set<URLResourceKey> = [.contentModificationDateKey, .fileSizeKey, .isRegularFileKey]
        for root in roots {
            var isDir: ObjCBool = false
            guard FileManager.default.fileExists(atPath: root.path, isDirectory: &isDir), isDir.boolValue else { continue }
            existingRoot = true
            guard let dirs = try? FileManager.default.contentsOfDirectory(
                at: root, includingPropertiesForKeys: [.isDirectoryKey], options: [.skipsHiddenFiles]
            ) else { continue }
            for dir in dirs {
                let transcript = dir.appendingPathComponent(".system_generated/logs/transcript.jsonl")
                guard let attrs = try? transcript.resourceValues(forKeys: keys),
                      attrs.isRegularFile == true,
                      let updated = attrs.contentModificationDate,
                      now.timeIntervalSince(updated) < 7200,
                      let size = attrs.fileSize else { continue }
                candidates.append((transcript, updated, UInt64(size)))
            }
        }
        guard existingRoot else { return CodexTaskStatus(active: 0) }
        var nextActive: Set<URL> = []
        var nextTerminal: [URL: Int] = [:]
        var completed = false
        var needsInput = false
        for (file, updated, size) in candidates.sorted(by: { $0.1 > $1.1 }).prefix(64) {
            guard isTopLevelConversation(file), let tail = inspectTail(file, size: size) else { continue }
            let last = tail.last
            let isAskQuestion = last.type == "PLANNER_RESPONSE" &&
                (last.toolCalls?.contains(where: { $0.name == "ask_question" }) == true)
            let isTerminalReply = !tail.hasOpenBackgroundTask && last.type == "PLANNER_RESPONSE" &&
                (last.status == "DONE" || last.status == nil) &&
                (last.toolCalls == nil || last.toolCalls?.isEmpty == true)
            let isAborted = last.status == "ERROR" || last.status == "CANCELLED" || last.status == "CANCELED"
            if isTerminalReply || isAskQuestion {
                let step = last.stepIndex ?? -1
                nextTerminal[file] = step
                // 正常跃迁（活跃 -> 终态/提问弹窗）或两次 3 秒扫描间隔内完成的极短回合，均触发提醒。
                if let previousScan {
                    let fromActive = activeFiles.contains(file)
                    let advancedStep = if let previous = lastTerminalStep[file] {
                        step > previous
                    } else {
                        step >= 0 && updated.timeIntervalSince1970 >= previousScan.timeIntervalSince1970 - 2
                    }
                    if fromActive || advancedStep {
                        completed = true
                        if isAskQuestion || messageNeedsUserInput(last.content) {
                            needsInput = true
                        }
                    }
                }
            } else {
                if let previous = lastTerminalStep[file] { nextTerminal[file] = previous }
                if !isAborted && now.timeIntervalSince(updated) < Self.staleActiveSeconds {
                    nextActive.insert(file)
                }
            }
        }
        activeFiles = nextActive
        lastTerminalStep = nextTerminal
        previousScan = now
        return CodexTaskStatus(active: UInt8(clamping: nextActive.count), completed: completed, needsInput: completed && needsInput)
    }
}
