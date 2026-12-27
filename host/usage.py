"""Format only this device's conversation counts and provider quotas."""
import hashlib
import math
import secrets
import time
from datetime import datetime, timedelta, timezone
from urllib.parse import quote, urlencode


def token_line(client, session, chart=None):
    if not session:
        return "会話開始後に表示"
    query = urlencode({"q": session, "limit": 5, "includeConnections": "false"})
    for item in client.get_json("/api/sessions?" + query)["sessions"]:
        if item.get("id") != session:
            continue
        usage = item.get("tokenUsage") or {}
        inp, out = usage.get("inputTokens"), usage.get("outputTokens")
        if all(type(v) is int and v >= 0 for v in (inp, out)):
            if chart is not None:
                chart["tokens"] = [inp, out]
            return f"合計 {inp + out:,} トークン\n入力 {inp:,} / 出力 {out:,}"
    return "集計待ち・データなし"


def quotas(data, now, chart=None):
    rows = []
    for provider in data.get("providers", []):
        for group in provider.get("groups", []):
            if group.get("id") == "codex_bengalfox":
                continue
            for window in group.get("windows", []):
                used = window.get("usedPercent")
                if type(used) not in (int, float) or not -1e9 < used < 1e9:
                    continue
                name = provider.get("label") or provider.get("id", "")
                group_name = "Codex共通枠" if group.get("id") == "codex" else group.get("label", "")
                label = f"{name} {group_name} {window.get('label', '')}"
                pct = min(100, max(0, used))
                rounded = math.floor(pct + 0.5)
                row = " ".join(label.split())[:48] + f"\n使用 {rounded}%  残り {100 - rounded}%"
                reset = window.get("resetsAt")
                if type(reset) in (float, int) and now < reset < 1e11:
                    minutes = math.ceil((reset - now) / 60)
                    row += f"\nリセットまで {minutes // 60}時間{minutes % 60}分"
                if data.get("stale") or provider.get("sourceType") == "snapshot":
                    row += "（前回値）"
                if chart is not None and len(chart["bars"]) < 24:
                    detail = []
                    identity = [provider.get("id") or name, group.get("id") or group_name,
                                window.get("id") or window.get("label")]
                    key = hashlib.sha256(repr(identity).encode()).hexdigest()[:14]
                    short = name.replace("GitHub Copilot", "Copilot").replace("Claude Code", "Claude")
                    short = short.replace(" [", " ").replace("]", "").replace(" (mkj)", "")
                    if group_name not in ("Codex共通枠", "アカウント枠", name):
                        short += " " + group_name.removesuffix("共通枠")
                    period = window.get("label", "").replace("Chat / AI Credits", "Chat")
                    bar = {"label": " ".join((short + " " + period).split())[:48], "used": pct, "key": key}
                    if type(reset) in (float, int) and 0 < reset < 1e11:
                        zone = timezone(timedelta(hours=9))
                        detail.append(datetime.fromtimestamp(reset, zone).strftime("%m/%d %H:%M"))
                        duration = window.get("windowDurationMins")
                        if type(duration) in (float, int) and 0 < duration < 1e9:
                            elapsed = (now - (reset - duration * 60)) / (duration * 60)
                            bar["pace"] = min(100, max(0, elapsed * 100))
                    if provider.get("sourceType") == "snapshot":
                        detail.append("保存値")
                    if data.get("stale"):
                        detail.append("前回値")
                    bar["detail"] = "  ".join(detail)
                    chart["bars"].append(bar)
                rows.append(row)
    return rows


def summary(client, avatar, chart=None):
    session = client.avatar_session_id if avatar else client.session_id
    lines = ["Tab5  /  " + ("アバター" if avatar else "チャット")]
    try:
        lines.append(token_line(client, session, chart))
    except (OSError, ValueError, TypeError, KeyError, AttributeError):
        lines.append("トークン数を取得できません")
    lines.append("\nサービス別の利用枠")
    try:
        rows = quotas(client.get_json("/api/usage"), time.time(), chart)
        lines.append("\n\n".join(rows) or "データなし")
    except (OSError, ValueError, TypeError, KeyError, AttributeError):
        lines.append("利用枠を取得できません")
    return "\n".join(lines)[:3500]


def session_rows(client):
    # Match Monitor.tsx's default Chat + Web sources and working lane.
    offset, limit = 0, 100
    seen = set()
    while True:
        try:
            page = client.get_json(f"/api/sessions?limit={limit}&offset={offset}"
                                   "&lifecycle=open&includeConnections=true")
        except ValueError as error:
            if str(error) != "Response too large" or limit == 1:
                raise
            limit //= 2
            continue
        for s in page["sessions"]:
            if s.get("lifecycle") != "open" or s.get("scope") == "scheduler" or s.get("executionOrigin") == "automation":
                continue
            running = s.get("isActive") is True or s.get("agentRunStatus") in ("queued", "running")
            if not running and s.get("sessionMode") == "stateless":
                continue
            if s["id"] in seen:
                continue
            seen.add(s["id"])
            yield running, s
        meta = page.get("meta") or {}
        if not meta.get("hasMore"):
            return
        next_offset = meta.get("nextOffset") or offset + len(page["sessions"])
        if next_offset <= offset or not page["sessions"]:
            raise ValueError("Invalid session pagination")
        offset = next_offset


def bounded(value, limit):
    return value if len(value) <= limit else value[:limit - 1] + "…"


def compact(value, limit):
    return bounded(" ".join(value.split()), limit)


def activity(client, chart, refs=None, page=0):
    chart["activity"] = []
    try:
        sessions = sorted(session_rows(client), key=lambda x: (x[0], x[1].get("updatedAt") or ""), reverse=True)
        running = sum(active for active, _ in sessions)
        rows = []
        pages = max(1, (len(sessions) + 11) // 12)
        page = min(max(0, page), pages - 1) if type(page) is int else 0
        chart.update(page=page, pages=pages)
        for active, s in sessions[page * 12:(page + 1) * 12]:
            info = s.get("activity") or {}
            status = s.get("agentRunStatus")
            plan = (s.get("progressCard") or {}).get("plan") or []
            if active:
                state = "実行待ち" if status == "queued" else "実行中"
                phase = {"tool": "ツール実行中", "streaming": "応答中",
                         "thinking": "考え中"}.get(info.get("state"), "")
                step = next((p.get("step") for p in plan if p.get("status") == "in_progress"), "")
                detail = step or phase
            else:
                state = {"succeeded": "確認待ち", "failed": "失敗"}.get(status, "入力待ち")
                detail = {"succeeded": "結果確認待ち", "failed": "失敗・確認待ち"}.get(status, "")
                if not detail and info.get("state") in ("error", "aborted"):
                    state = "エラー" if info["state"] == "error" else "中断"
            source = s.get("selectedAgentId") or s.get("platform") or ""
            labels = {"completed": "完了", "in_progress": "現在", "pending": "予定"}
            steps = [f"[{labels[p['status']]}] {' '.join(p['step'].split())}"
                     for p in plan if p.get("status") in labels and p.get("step")]
            rows.append({"state": state, "title": compact(s.get("title") or "無題", 240),
                         "detail": compact("  /  ".join(filter(None, [source, detail])), 240),
                         "steps": bounded("\n".join(steps), 360)})
            if refs is not None and isinstance(s["id"], str) and s["id"] not in ("", ".", ".."):
                ref = secrets.token_hex(12)
                refs[ref] = s["id"]
                rows[-1]["ref"] = ref
        chart["activity"] = rows
        note = f"    {page + 1}/{pages} ページ" if pages > 1 else ""
        return f"実行中  {running}件     作業中  {len(sessions)}件（実行中を含む）{note}"
    except (OSError, TypeError, KeyError, ValueError, AttributeError, RuntimeError):
        return "セッション取得失敗"


def conversation(client, session):
    """Fetch only the explicitly selected conversation, without changing chat state."""
    if not session:
        return "一覧を更新してから選び直してください"
    try:
        data = client.get_json(f"/api/sessions/{quote(session, safe='')}?limit=12&cursor=tail")
        if data.get("id") != session:
            return "会話を確認できません"
        messages = []
        for item in reversed(data["messages"]):
            role = item.get("role")
            body = item.get("content")
            if role not in ("user", "assistant") or not isinstance(body, str):
                continue
            body = body.strip()
            if not body or body.startswith("[__XANGI_AUTOTALK_INTERNAL__]"):
                continue
            label = "ユーザー" if role == "user" else "xangi"
            messages.append(f"【{label}】\n{bounded(body, 900)}")
            if len(messages) == 6:
                break
        return "\n\n".join(messages) or "表示できる会話はありません"
    except (OSError, TypeError, KeyError, ValueError, AttributeError, RuntimeError):
        return "会話を取得できません。詳細に戻って再試行してください"
