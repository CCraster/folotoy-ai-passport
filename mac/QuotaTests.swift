import Foundation
import CoreBluetooth

func testQuotaData() throws {
    let raw = Data(#"{"rateLimitsByLimitId":{"codex":{"primary":{"windowDurationMins":300,"usedPercent":25,"resetsAt":1700000001}}},"rateLimitResetCredits":{"availableCount":3,"credits":[{"status":"available","expiresAt":1796068200},{"status":"available","expiresAt":1796163892},{"status":"available","expiresAt":1797114020}]}}"#.utf8)
    let value = try QuotaData.decode(raw)
    let date = Date(timeIntervalSince1970: 1700000000)
    precondition(value.resets?.availableCount == 3 && value.resets?.complete == true)
    precondition(value.resets?.nextExpiry == 1796068200)
    precondition(Array(quotaPacket(at: date, offset: 480, windows: value.windows)) == [0,241,83,101,224,1,44,1,75,1,241,83,101,0,0,0,0,0,0,0])
    let packet = resetPacket(at: date, resets: value.resets)
    precondition(Array(packet) == [1,7,3,0,104,211,13,107,0,241,83,101])
    let unknown = try QuotaData.decode(Data(#"{"rateLimitResetCredits":null}"#.utf8))
    precondition(unknown.resets == nil && resetPacket(at: date, resets: nil)[1] == 0)
    let zero = try QuotaData.decode(Data(#"{"rateLimitResetCredits":{"availableCount":0,"credits":[]}}"#.utf8))
    precondition(zero.resets?.availableCount == 0 && resetPacket(at: date, resets: zero.resets)[1] == 5)
    let capped = try QuotaData.decode(Data(#"{"rateLimitResetCredits":{"availableCount":4,"credits":[{"status":"available","expiresAt":1796068200}]}}"#.utf8))
    precondition(capped.resets?.availableCount == 4 && capped.resets?.complete == false)
    let noDates = try QuotaData.decode(Data(#"{"rateLimitResetCredits":{"availableCount":2,"credits":null}}"#.utf8))
    precondition(noDates.resets?.nextExpiry == nil && noDates.resets?.complete == false)
    for json in [#"{"rateLimitResetCredits":{"availableCount":-1}}"#,
                 #"{"rateLimitResetCredits":{"availableCount":65536}}"#,
                 #"{"rateLimits":{"primary":{"windowDurationMins":300,"usedPercent":101}}}"#] {
        do { _ = try QuotaData.decode(Data(json.utf8)); fatalError("Malformed external data accepted") }
        catch { }
    }
    precondition(resetMessageUnsupported(NSError(domain: CBATTErrorDomain, code: CBATTError.invalidAttributeValueLength.rawValue)))
    precondition(!resetMessageUnsupported(NSError(domain: CBATTErrorDomain, code: CBATTError.insufficientAuthentication.rawValue)))
    precondition(!resetMessageUnsupported(NSError(domain: "transport", code: CBATTError.invalidAttributeValueLength.rawValue)))
    precondition(combinedTaskCount(local: 2, remote: 3) == 5)
    precondition(combinedTaskCount(local: 2, remote: nil) == 2)
    precondition(combinedTaskCount(local: nil, remote: 0) == 0)
    precondition(combinedTaskCount(local: nil, remote: nil) == nil)
    precondition(combinedTaskCount(local: 250, remote: 10) == 255)
    precondition(isValidSSHHost("dev_box"))
    precondition(isValidSSHHost("codex.example.net"))
    precondition(!isValidSSHHost("-oProxyCommand"))
    precondition(!isValidSSHHost("user@host"))
    precondition(!isValidSSHHost("host\n"))
    precondition(!isValidSSHHost(""))
    var remoteCompletion = RemoteCompletionCursor()
    precondition(remoteCompletion.consume(RemoteTaskSnapshot(active: 1, observedAt: 10, latestCompletionAt: 8)) == (false, false))
    precondition(remoteCompletion.consume(RemoteTaskSnapshot(active: 0, observedAt: 20, latestCompletionAt: 17, latestCompletionNeedsInput: true)) == (true, true))
    precondition(remoteCompletion.consume(RemoteTaskSnapshot(active: 0, observedAt: 30, latestCompletionAt: 17)) == (false, false))
    precondition(remoteCompletion.consume(nil) == (false, false))
    precondition(remoteCompletion.consume(RemoteTaskSnapshot(active: 0, observedAt: 40, latestCompletionAt: 38)) == (false, false))
    precondition(remoteCompletion.consume(RemoteTaskSnapshot(active: 0, observedAt: 50, latestCompletionAt: 38)) == (false, false))
    precondition(remoteCompletion.consume(RemoteTaskSnapshot(active: 0, observedAt: 60, latestCompletionAt: 55)) == (true, false))
    precondition(messageNeedsUserInput("你现在是 A、B 还是 C？"))
    precondition(messageNeedsUserInput("各项检查完成，等待你确认是否继续。"))
    precondition(messageNeedsUserInput("请告诉我你的决定（例如全部按推荐）。"))
    precondition(messageNeedsUserInput("请选择方案：\n- A. 双行数值\n- B. 迷你进度条"))
    precondition(messageNeedsUserInput("Would you like me to proceed?"))
    precondition(!messageNeedsUserInput("已完成部署并推送，详情见 https://example.com/run?id=123"))
    precondition(!messageNeedsUserInput("全部测试通过。"))
    // 客套收尾、陈述提及或行内代码/代码块中的问号不应误判为等待确认。
    precondition(!messageNeedsUserInput("文档已更新完毕，有想微调措辞的地方随时告诉我。"))
    precondition(!messageNeedsUserInput("All done! Let me know if you need anything else."))
    precondition(!messageNeedsUserInput("已按推荐完成配置，并新增等待确认提示音。"))
    precondition(!messageNeedsUserInput("已将 `value: String?` 改为非空类型并完成自测。"))
    precondition(!messageNeedsUserInput("已修复：\n```swift\nlet x = ok ? 1 : 0\n```"))
    try testTaskJournal()
    try testAntigravity()
    print("Quota checks passed: windows, reset count, unknown/zero, partial details, bounds, BLE packets and Antigravity.")
}

private func testAntigravity() throws {
    let usageJSON = Data(#"{"status":"SUCCESS","command":{"name":"usage","data":{"groups":[{"name":"Gemini Models","buckets":[{"id":"gemini-weekly","window":"weekly","remaining_fraction":0.96408,"reset_time":"2026-12-16T14:29:14Z"},{"id":"gemini-5h","window":"5h","remaining_fraction":0.8923,"reset_time":"2026-12-09T19:29:14Z"}]},{"name":"Claude and GPT models","buckets":[{"id":"3p-weekly","window":"weekly","remaining_fraction":1}]}]}}}"#.utf8)
    let windows = try decodeAntigravityUsage(usageJSON)
    precondition(windows.count == 2)
    precondition(windows[0].minutes == 300 && windows[0].remaining == 89 && windows[0].resetAt > 1_700_000_000)
    precondition(windows[1].minutes == 10080 && windows[1].remaining == 96 && windows[1].resetAt > windows[0].resetAt)

    let creditsJSON = Data(#"{"status":"SUCCESS","command":{"name":"credits","data":{"remaining_credits":250}}}"#.utf8)
    let credits = try decodeAntigravityCredits(creditsJSON)
    precondition(credits == 250)

    let date = Date(timeIntervalSince1970: 1_700_000_000)
    let agyData = AntigravityQuotaData(
        windows: [QuotaWindow(minutes: 300, remaining: 89, resetAt: 1_700_000_001),
                  QuotaWindow(minutes: 10080, remaining: 96, resetAt: 1_796_068_200)],
        credits: 250, usageFailed: false
    )
    let pkt = agyQuotaPacket(at: date, configured: true, data: agyData)
    precondition(Array(pkt) == [1,6, 0,241,83,101, 44,1,89,1,241,83,101, 96,39,96,104,211,13,107, 250,0,0,0])
    let offPkt = agyQuotaPacket(at: date, configured: false, data: nil)
    precondition(offPkt.count == 24 && offPkt[0] == 1 && offPkt.dropFirst().allSatisfy { $0 == 0 })
    precondition(Array(agyStatusPacket(configured: true, active: 2, completed: true)) == [1,7,2,0])
    precondition(Array(agyStatusPacket(configured: true, active: 2, completed: true, needsInput: true)) == [1,15,2,0])
    precondition(Array(agyStatusPacket(configured: false, active: 2, completed: true, needsInput: true)) == [1,0,0,0])

    // 验证 AntigravityTaskJournal：顶层活跃、子会话忽略、完成触发与基线防重放。
    let root = FileManager.default.temporaryDirectory.appendingPathComponent("passport-agy-tests-" + UUID().uuidString)
    try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
    defer { try? FileManager.default.removeItem(at: root) }
    func transcriptURL(_ id: String) throws -> URL {
        let dir = root.appendingPathComponent(id).appendingPathComponent(".system_generated/logs")
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir.appendingPathComponent("transcript.jsonl")
    }
    func appendLine(_ url: URL, _ text: String) throws {
        let data = Data((text + "\n").utf8)
        if !FileManager.default.fileExists(atPath: url.path) { try data.write(to: url); return }
        let handle = try FileHandle(forWritingTo: url)
        defer { try? handle.close() }
        try handle.seekToEnd()
        try handle.write(contentsOf: data)
    }
    let mainLog = try transcriptURL("conv-main")
    let subLog = try transcriptURL("conv-sub")
    let start = Date()
    let iso = ISO8601DateFormatter()
    try appendLine(mainLog, #"{"step_index":0,"source":"USER_EXPLICIT","type":"USER_INPUT","status":"DONE","created_at":"\#(iso.string(from: start))"}"#)
    try appendLine(mainLog, #"{"step_index":1,"source":"MODEL","type":"PLANNER_RESPONSE","status":"DONE","tool_calls":[{"name":"read_file"}]}"#)
    try appendLine(subLog, #"{"step_index":0,"source":"SYSTEM","type":"USER_INPUT","status":"DONE"}"#)
    let journal = AntigravityTaskJournal(roots: [root])
    precondition(journal.scan(now: start) == CodexTaskStatus(active: 1, completed: false))
    let doneAt = start.addingTimeInterval(3)
    // 模拟最后一轮思考耗时 30 秒：created_at 早于 previousScan，仍应通过状态跃迁触发完成提示。
    let slowStart = start.addingTimeInterval(-30)
    try appendLine(mainLog, #"{"step_index":2,"source":"MODEL","type":"PLANNER_RESPONSE","status":"DONE","created_at":"\#(iso.string(from: slowStart))","content":"done"}"#)
    precondition(journal.scan(now: doneAt) == CodexTaskStatus(active: 0, completed: true))
    precondition(journal.scan(now: doneAt.addingTimeInterval(3)) == CodexTaskStatus(active: 0, completed: false))
    // 模拟 3 秒轮询间隔内完整起止的极短新回合：未经 activeFiles 也应通过 step_index 触发完成。
    let fastAt = doneAt.addingTimeInterval(6)
    try appendLine(mainLog, #"{"step_index":3,"source":"USER_EXPLICIT","type":"USER_INPUT","status":"DONE"}"#)
    try appendLine(mainLog, #"{"step_index":4,"source":"MODEL","type":"PLANNER_RESPONSE","status":"DONE","content":"quick"}"#)
    precondition(journal.scan(now: fastAt) == CodexTaskStatus(active: 0, completed: true, needsInput: false))
    precondition(journal.scan(now: fastAt.addingTimeInterval(3)) == CodexTaskStatus(active: 0, completed: false))
    // 模拟后台 task 运行中发进度说明让出回合：不应触发完成提示音，且保持进行中。
    let bgAt = fastAt.addingTimeInterval(6)
    try appendLine(mainLog, #"{"step_index":5,"source":"MODEL","type":"GENERIC","status":"RUNNING","content":"Tool is running as a background task with task id: conv-main/task-5"}"#)
    try appendLine(mainLog, #"{"step_index":6,"source":"MODEL","type":"PLANNER_RESPONSE","status":"DONE","content":"正在后台编译中。"}"#)
    precondition(journal.scan(now: bgAt) == CodexTaskStatus(active: 1, completed: false, needsInput: false))
    // 模拟 60 秒仍在运行心跳通知（含 sender=conv-main/task-5）：绝不能误清后台任务并触发提前响铃。
    let heartbeatAt = bgAt.addingTimeInterval(3)
    try appendLine(mainLog, #"{"step_index":7,"source":"SYSTEM","type":"SYSTEM_MESSAGE","status":"DONE","content":"[Message] sender=conv-main/task-5 content=Background command is still running after 60s: build"}"#)
    try appendLine(mainLog, #"{"step_index":8,"source":"MODEL","type":"PLANNER_RESPONSE","status":"DONE","content":"仍在拉取中，稍候汇报。"}"#)
    precondition(journal.scan(now: heartbeatAt) == CodexTaskStatus(active: 1, completed: false, needsInput: false))
    // 后台 task 结束并给出需用户决策的回复：触发等待确认（needsInput = true）。
    let bgDoneAt = heartbeatAt.addingTimeInterval(3)
    try appendLine(mainLog, #"{"step_index":9,"source":"SYSTEM","type":"SYSTEM_MESSAGE","status":"DONE","content":"Task id \"conv-main/task-5\" finished with result: ok"}"#)
    try appendLine(mainLog, #"{"step_index":10,"source":"MODEL","type":"PLANNER_RESPONSE","status":"DONE","content":"构建完成，请问是否立即部署？"}"#)
    precondition(journal.scan(now: bgDoneAt) == CodexTaskStatus(active: 0, completed: true, needsInput: true))
    precondition(journal.scan(now: bgDoneAt.addingTimeInterval(3)) == CodexTaskStatus(active: 0, completed: false))
    // 模拟 ask_question 交互弹窗与 CANCELED 取消状态。
    let askAt = bgDoneAt.addingTimeInterval(6)
    try appendLine(mainLog, #"{"step_index":11,"source":"MODEL","type":"PLANNER_RESPONSE","status":"DONE","tool_calls":[{"name":"ask_question"}]}"#)
    precondition(journal.scan(now: askAt) == CodexTaskStatus(active: 0, completed: true, needsInput: true))
    precondition(journal.scan(now: askAt.addingTimeInterval(3)) == CodexTaskStatus(active: 0, completed: false))
    try appendLine(mainLog, #"{"step_index":12,"source":"MODEL","type":"GENERIC","status":"CANCELED"}"#)
    precondition(journal.scan(now: askAt.addingTimeInterval(6)) == CodexTaskStatus(active: 0, completed: false))
    // 模拟派发子 Agent（invoke_subagent）后发进度说明等待回调：不应提前响铃。
    let subAt = askAt.addingTimeInterval(9)
    try appendLine(mainLog, #"{"step_index":13,"source":"MODEL","type":"GENERIC","status":"DONE","content":"Created the following subagent:\n{\n  \"conversationId\": \"sub-11\"\n}"}"#)
    try appendLine(mainLog, #"{"step_index":14,"source":"MODEL","type":"PLANNER_RESPONSE","status":"DONE","content":"正在用内置浏览器打开页面，完成后发你确认。"}"#)
    precondition(journal.scan(now: subAt) == CodexTaskStatus(active: 1, completed: false, needsInput: false))
    let subDoneAt = subAt.addingTimeInterval(3)
    try appendLine(mainLog, #"{"step_index":15,"source":"SYSTEM","type":"SYSTEM_MESSAGE","status":"DONE","content":"[Message] sender=sub-11 content=done"}"#)
    try appendLine(mainLog, #"{"step_index":16,"source":"MODEL","type":"PLANNER_RESPONSE","status":"DONE","content":"已上传完成，有问题随时告诉我。"}"#)
    precondition(journal.scan(now: subDoneAt) == CodexTaskStatus(active: 0, completed: true, needsInput: false))
    // 模拟 run_command 标准输出里打印了其他会话的子 Agent 日志：不应被误认为当前会话仍有运行中子 Agent。
    let noiseAt = subDoneAt.addingTimeInterval(6)
    try appendLine(mainLog, #"{"step_index":17,"source":"MODEL","type":"GENERIC","status":"DONE","content":"Created At: 2026-12-10T12:00:00+08:00\nCompleted At: 2026-12-10T12:00:01+08:00\nCommand exited with code 0.\n\nCommand output:\nCreated the following subagent:\n{\n  \"conversationId\": \"foreign-sub\"\n}"}"#)
    try appendLine(mainLog, #"{"step_index":18,"source":"MODEL","type":"PLANNER_RESPONSE","status":"DONE","content":"排查完毕。"}"#)
    precondition(journal.scan(now: noiseAt) == CodexTaskStatus(active: 0, completed: true, needsInput: false))
    precondition(journal.scan(now: noiseAt.addingTimeInterval(3), baseline: true) == CodexTaskStatus(active: 0, completed: false))
    print("Antigravity checks passed: usage/credits decode, 24B/4B BLE packets and transcript task journal.")
}


private func testTaskJournal() throws {
    let root = FileManager.default.temporaryDirectory.appendingPathComponent("passport-task-tests-" + UUID().uuidString)
    try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
    defer { try? FileManager.default.removeItem(at: root) }
    let first = root.appendingPathComponent("one.jsonl"), second = root.appendingPathComponent("two.jsonl")
    let child = root.appendingPathComponent("child.jsonl")
    let start = Date()
    func writeSource(_ file: URL, _ source: Any) throws {
        let meta = ["type": "session_meta", "payload": ["source": source]] as [String: Any]
        try (JSONSerialization.data(withJSONObject: meta) + Data([10])).write(to: file)
    }
    func append(_ file: URL, _ kind: String, _ turn: String, root: String? = nil, finished: Date? = nil, message: String? = nil) throws {
        var event: [String: Any] = ["type":kind, "turn_id":turn, "root_turn_id":root ?? turn]
        if let finished { event["completed_at"] = Int(finished.timeIntervalSince1970) }
        if let message { event["last_agent_message"] = message }
        let line = try JSONSerialization.data(withJSONObject: ["type":"event_msg", "payload":event]) + Data([10])
        if !FileManager.default.fileExists(atPath: file.path) { try line.write(to: file); return }
        let stream = try FileHandle(forWritingTo: file)
        defer { try? stream.close() }
        try stream.seekToEnd()
        try stream.write(contentsOf: line)
    }
    try writeSource(first, "vscode")
    try writeSource(child, ["subagent": "review"])
    try append(child, "task_started", "child")
    try append(first, "task_started", "historic")
    try append(first, "task_complete", "historic", finished: start)
    try append(first, "task_started", "a", root: "another-session-turn")
    // 模拟附件和工具输出把开始事件推离最后 512 KiB。
    let output = try FileHandle(forWritingTo: first)
    try output.seekToEnd()
    try output.write(contentsOf: Data(repeating: 120, count: 700_000) + Data([10]))
    try output.close()
    try append(second, "task_started", "b")
    try append(second, "task_started", "subagent", root: "b")
    let journal = CodexTaskJournal(root: root)
    precondition(journal.scan(now: start) == CodexTaskStatus(active: 2))
    let secondPoll = start.addingTimeInterval(3)
    try append(first, "task_complete", "a", root: "another-session-turn", finished: secondPoll, message: "需要继续吗？")
    precondition(journal.scan(now: secondPoll) == CodexTaskStatus(active: 1, completed: true, needsInput: true))
    try append(second, "turn_aborted", "b")
    try append(second, "task_complete", "b", finished: secondPoll)
    precondition(journal.scan(now: secondPoll.addingTimeInterval(3)) == CodexTaskStatus(active: 0))
    precondition(journal.scan(now: secondPoll.addingTimeInterval(4), baseline: true) == CodexTaskStatus(active: 0))
    precondition(Array(syncStatusPacket(active: 2, quotaFailed: true, completed: true)) == [1,7,2])
    precondition(Array(syncStatusPacket(active: 2, quotaFailed: true, completed: true, needsInput: true)) == [1,15,2])
    precondition(Array(syncStatusPacket(active: nil, quotaFailed: true, completed: true, needsInput: true)) == [1,1,0])
    precondition(Array(syncStatusPacket(active: 2, quotaFailed: true, completed: true, needsInput: true, disabled: true)) == [1,16,0])
    print("Task status checks passed: parallel and cross-session tasks, subagent filtering, completion, abort and reconnect baseline.")
}
