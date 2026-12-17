"""通过 SSH 在会话所属机器上统计最近活动的 Codex 顶层任务。"""

import heapq
from datetime import datetime
import json
import os
from pathlib import Path
import re
import time

EVENTS = re.compile(rb'"(?:task_started|task_complete|turn_aborted)"')
LIMIT = 8 * 1024 * 1024
FENCE_PATTERN = re.compile(r"```[\s\S]*?```")
INLINE_CODE_PATTERN = re.compile(r"`[^`]*`")
URL_PATTERN = re.compile(r"(?:https?|file)://\S+")
RULE_LINE_PATTERN = re.compile(r"^[-*_]{3,}$")
IMAGE_LINE_PATTERN = re.compile(r"^!\[[^\]]*\]\([^)]+\)$")
INPUT_ZH = re.compile(
    r"(请确认|等待你确认|确认后我|请回复|回复.{0,12}(?:确认|批准|即可)|请告诉我你的|你的决定|选哪|哪一种|哪一个|确认一下|是否继续|请选择|你选|你看.*还是|你更倾向|还是\s*\**[ABC]\b)"
)
INPUT_EN = re.compile(
    r"\b(would you like|do you want|which option|please confirm|should i proceed|waiting for your confirmation)\b",
    re.I,
)
OPTION_BC = re.compile(r"^(?:[-*]\s*)?\**[BC][.、)）]")
OPTION_A = re.compile(r"(?:^|\n)(?:[-*]\s*)?\**A[.、)）]")
BG_TASK_START = re.compile(r"^Tool is running as a background task with task id: (\S+)")
SUBAGENT_START = re.compile(r'^Created the following subagent:\n\{[\s\S]*?"conversationId"\s*:\s*"([^"]+)"')
BG_TASK_END = re.compile(r'Task id "([^"]+)"')
SYSTEM_SENDER = re.compile(r"sender=(\S+)")


def _strip_tool_headers(text):
    while text.startswith("Created At: ") or text.startswith("Completed At: "):
        nl = text.find("\n")
        if nl < 0:
            return ""
        text = text[nl + 1:]
    return text


def _strip_code_and_urls(text):
    return URL_PATTERN.sub("", INLINE_CODE_PATTERN.sub("", text))


def message_needs_user_input(text):
    if not isinstance(text, str) or not text.strip():
        return False
    without_code_blocks = FENCE_PATTERN.sub("", text)
    lines = []
    for raw in without_code_blocks.strip().splitlines():
        line = raw.strip()
        if not line or RULE_LINE_PATTERN.match(line) or IMAGE_LINE_PATTERN.match(line):
            continue
        lines.append(line)
    if not lines:
        return False
    last = lines[-1]
    if not last.startswith(">") and not last.startswith("|"):
        cleaned_last = _strip_code_and_urls(last)
        if "？" in cleaned_last or "?" in cleaned_last:
            return True
    tail_raw = "\n".join(lines[-4:])[-320:]
    tail = _strip_code_and_urls(tail_raw)
    if INPUT_ZH.search(tail) or INPUT_EN.search(tail):
        return True
    if OPTION_BC.search(last) and OPTION_A.search(tail_raw):
        return True
    return False


def is_subagent_session(row):
    try:
        meta = json.loads(row)
    except (ValueError, UnicodeError):
        return None
    if not isinstance(meta, dict) or meta.get("type") != "session_meta":
        return None
    payload = meta.get("payload")
    source = payload.get("source") if isinstance(payload, dict) else None
    if isinstance(source, str):
        return source == "subagent"
    if isinstance(source, dict) and "subagent" in source:
        return True
    return None


def task_snapshot(root, now):
    # 与 Mac 的日志范围一致。每次查询独立，SSH 断开无须维护远端进程。
    def candidates():
        def walk_error(error):
            raise error
        for folder, _, names in os.walk(root, onerror=walk_error):
            for name in names:
                if not name.endswith(".jsonl"):
                    continue
                path = Path(folder) / name
                try:
                    stat = path.stat()
                except FileNotFoundError:
                    continue
                if now - stat.st_mtime < 7200 and path.is_file():
                    yield stat.st_mtime, path

    count = 0
    latest_completion = None
    latest_needs_input = False
    for _, path in heapq.nlargest(64, candidates()):
        active = set()
        try:
            with path.open("rb") as stream:
                is_subagent = is_subagent_session(stream.readline(LIMIT))
                if is_subagent is True:
                    continue
                start = max(0, os.fstat(stream.fileno()).st_size - LIMIT)
                if start:
                    stream.seek(start - 1)
                    at_boundary = stream.read(1) == b"\n"
                else:
                    stream.seek(0)
                    at_boundary = True
                rows = stream.read(LIMIT).split(b"\n")
        except FileNotFoundError:
            continue
        for row in rows[0 if at_boundary else 1:-1]:
            if not EVENTS.search(row):
                continue
            try:
                event = json.loads(row)
            except (ValueError, UnicodeError):
                continue
            if not isinstance(event, dict) or event.get("type") != "event_msg":
                continue
            record = event.get("payload")
            if not isinstance(record, dict):
                continue
            kind, turn = record.get("type"), record.get("turn_id")
            if not isinstance(turn, str) or not turn:
                continue
            # Legacy logs without session metadata still use the root turn as a fallback.
            if is_subagent is None and record.get("root_turn_id") not in (None, turn):
                continue
            if kind == "task_started":
                active.add(turn)
            elif kind == "task_complete":
                active.discard(turn)
                stamp = event.get("timestamp")
                if isinstance(stamp, str):
                    try:
                        finished = datetime.fromisoformat(stamp.replace("Z", "+00:00")).timestamp()
                    except (ValueError, OSError, OverflowError):
                        continue
                else:
                    finished = record.get("completed_at")
                if type(finished) in (int, float) and now - 120 <= finished:
                    if latest_completion is None or finished > latest_completion:
                        latest_completion = finished
                        latest_needs_input = message_needs_user_input(record.get("last_agent_message"))
            elif kind == "turn_aborted":
                active.discard(turn)
        count += len(active)
    return {
        "active": min(count, 255),
        "observedAt": now,
        "latestCompletionAt": latest_completion,
        "latestCompletionNeedsInput": latest_needs_input if latest_completion is not None else None,
    }


def agy_task_snapshot(home, now):
    """只读扫描远端 Antigravity 原生 transcript.jsonl，统计顶层活跃会话和最近完成时刻。"""
    gemini = home / ".gemini"
    roots = [
        gemini / "antigravity" / "brain",
        gemini / "antigravity-cli" / "brain",
        gemini / "antigravity-ide" / "brain",
    ]
    candidates = []
    existing_root = False
    for root in roots:
        if not root.is_dir():
            continue
        existing_root = True
        try:
            entries = list(root.iterdir())
        except OSError:
            continue
        for entry in entries:
            transcript = entry / ".system_generated" / "logs" / "transcript.jsonl"
            try:
                stat = transcript.stat()
            except OSError:
                continue
            if now - stat.st_mtime < 7200 and transcript.is_file():
                candidates.append((stat.st_mtime, stat.st_size, transcript))
    if not existing_root:
        return 0, None, None

    active = 0
    latest_completion = None
    latest_needs_input = False
    for mtime, size, path in heapq.nlargest(64, candidates):
        try:
            with path.open("rb") as stream:
                first_raw = stream.readline(256 * 1024)
                first = json.loads(first_raw)
                if not isinstance(first, dict) or first.get("source") != "USER_EXPLICIT" or first.get("type") != "USER_INPUT":
                    continue
                start = max(0, size - 512 * 1024)
                stream.seek(start)
                tail_lines = [line for line in stream.read(512 * 1024).split(b"\n") if line.strip()]
        except (OSError, ValueError, UnicodeError):
            continue
        last = None
        open_tasks = set()
        open_subagents = set()
        for row in tail_lines:
            try:
                parsed = json.loads(row)
                if not isinstance(parsed, dict):
                    continue
            except (ValueError, UnicodeError):
                continue
            last = parsed
            step_type = parsed.get("type")
            step_status = parsed.get("status")
            content = parsed.get("content") if isinstance(parsed.get("content"), str) else ""
            if step_type == "GENERIC" and step_status == "RUNNING":
                match = BG_TASK_START.match(_strip_tool_headers(content))
                if match:
                    open_tasks.add(match.group(1))
            elif step_type == "GENERIC" and step_status == "DONE":
                match = SUBAGENT_START.match(_strip_tool_headers(content))
                if match:
                    open_subagents.add(match.group(1))
            elif step_type == "SYSTEM_MESSAGE":
                match = BG_TASK_END.search(content)
                if match:
                    open_tasks.discard(match.group(1))
                sender = SYSTEM_SENDER.search(content)
                if sender:
                    open_subagents.discard(sender.group(1))
            elif step_status in ("ERROR", "CANCELLED", "CANCELED"):
                open_tasks.clear()
                open_subagents.clear()
        if not last:
            continue
        tool_calls = last.get("tool_calls") or []
        status = last.get("status")
        is_ask_question = last.get("type") == "PLANNER_RESPONSE" and any(
            isinstance(tc, dict) and tc.get("name") == "ask_question" for tc in tool_calls
        )
        is_terminal = (not open_tasks and not open_subagents) and last.get("type") == "PLANNER_RESPONSE" and status in (None, "DONE") and not tool_calls
        is_aborted = status in ("ERROR", "CANCELLED", "CANCELED")
        if is_terminal or is_ask_question:
            # created_at 记录模型开始生成时间，用文件落盘 mtime 准确反映回复结束时刻。
            if now - 120 <= mtime:
                if latest_completion is None or mtime > latest_completion:
                    latest_completion = mtime
                    latest_needs_input = is_ask_question or message_needs_user_input(last.get("content"))
        elif not is_aborted and now - mtime < 900:
            active += 1
    return min(active, 255), latest_completion, (latest_needs_input if latest_completion is not None else None)


if __name__ == "__main__":
    now = time.time()
    user_home = Path.home()
    codex_home = Path(os.environ.get("CODEX_HOME") or (user_home / ".codex"))
    result = task_snapshot(codex_home / "sessions", now)
    agy_active, agy_completed, agy_needs_input = agy_task_snapshot(user_home, now)
    result["agyActive"] = agy_active
    result["agyLatestCompletionAt"] = agy_completed
    result["agyLatestCompletionNeedsInput"] = agy_needs_input
    print(json.dumps(result))
