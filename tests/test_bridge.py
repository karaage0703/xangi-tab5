import io
import threading
from urllib.error import HTTPError

import pytest

from bridge import Bridge, Xangi, clip_reply, prepare_recording, sse_events


def test_sse_multiline_crlf_comments():
    wire = b': keepalive\r\nevent: done\r\ndata: {"response":\r\ndata: "ok"}\r\n\r\n'
    assert list(sse_events(io.BytesIO(wire))) == [("done", {"response": "ok"})]


def test_clip_utf8_boundary():
    result = clip_reply("あ" * 8000)
    assert result.startswith("あ" * 4000)
    assert "続き" in result
    assert "�" not in result


@pytest.mark.parametrize(
    "url",
    [
        "http://example.com",
        "https://u:p@example.com",
        "file:///tmp/x",
        "https://example.com/?token=secret",
    ],
)
def test_reject_unsafe_urls(url):
    with pytest.raises(ValueError):
        Xangi(url)


def test_real_http_sse_new_session_and_continuation(api):
    client, calls, _ = api
    assert client.chat("hello") == "こんにちは"
    assert client.chat("again") == "こんにちは"
    assert [c[0] for c in calls] == ["/api/sessions", "/api/chat", "/api/chat"]
    assert calls[1][1] == {"appSessionId": "tab5-own-session", "message": "hello"}
    assert all(c[2] == "Bearer secret" for c in calls)


@pytest.mark.parametrize("failure", ["disconnect", "error", "unauthorized", "redirect"])
def test_http_failure_no_retry(api, failure):
    client, calls, mode = api
    mode["value"] = failure
    with pytest.raises((RuntimeError, HTTPError)):
        client.chat("hello")
    assert sum(path == "/api/chat" for path, _, _ in calls) <= 1
    assert not any(path == "/redirected" for path, _, _ in calls)


def test_bridge_duplicate_busy_validation_and_reset():
    started, release = threading.Event(), threading.Event()

    class Client:
        session_id = "old"
        count = 0

        def chat(self, text):
            self.count += 1
            started.set()
            release.wait(2)
            return "返事"

    sent = []
    client = Client()
    bridge = Bridge(client, sent.append)
    bridge.handle({"type": "hello"})
    bridge.handle({"type": "submit", "id": "bad", "text": "あ" * 1000})
    assert client.count == 0
    bridge.handle({"type": "submit", "id": "1", "text": "hi"})
    assert started.wait(1)
    bridge.handle({"type": "submit", "id": "1", "text": "hi"})
    bridge.handle({"type": "new", "id": "2"})
    assert client.session_id == "old"
    release.set()
    bridge.worker.join(2)
    assert client.count == 1
    assert any(m["type"] == "reply" and m["text"] == "返事" for m in sent)
    bridge.handle({"type": "new", "id": "3"})
    assert client.session_id is None
    assert sent[-1] == {"type": "reset", "id": "3"}


def test_avatar_uses_separate_agent_session(api):
    client, calls, _ = api
    client.avatar_agent_id = "agent-a"
    assert client.chat("hello", avatar=True) == "こんにちは"
    assert calls[0][1] == {"agentId": "agent-a"}
    assert client.session_id is None
    assert client.avatar_session_id == "tab5-own-session"
    assert client.chat("regular") == "こんにちは"
    assert calls[2][1] == {}


def test_audio_stream_requires_order_and_preserves_request_identity():
    class Client:
        session_id = None
        def transcribe(self, pcm):
            assert pcm == bytes(8192) + b"\x06\x0c\x12\x18" + bytes(8192)
            return "こんにちは"
    sent = []
    bridge = Bridge(Client(), sent.append)
    bridge.handle({"type": "audio_begin", "id": "record-1", "size": 4})
    assert sent[-1]["type"] == "audio_ready"
    bridge.handle({"type": "audio_chunk", "id": "record-1", "index": 0, "data": "0102"})
    bridge.handle({"type": "audio_chunk", "id": "record-1", "index": 1, "data": "0304"})
    bridge.handle({"type": "audio_commit", "id": "record-1"})
    bridge.worker.join(2)
    assert sent[-1] == {"type": "audio_transcript", "id": "record-1", "text": "こんにちは"}
    bridge.handle({"type": "audio_begin", "id": "record-2", "size": 4})
    bridge.handle({"type": "audio_chunk", "id": "record-2", "index": 1, "data": "0102"})
    assert sent[-1]["type"] == "error"
    assert bridge.busy.acquire(blocking=False)
    bridge.busy.release()


def test_playback_waits_for_acknowledgements():
    class Client:
        session_id = None
        def synthesize(self, text):
            assert text == "返事"
            return b"\x01\x02" * 5000
    sent = []
    bridge = None
    def send(message):
        sent.append(message)
        kind = message["type"]
        if kind == "audio_play_begin":
            bridge.handle({"type": "audio_play_ack", "id": message["id"], "index": -1})
        elif kind in ("audio_play_chunk", "audio_play_end"):
            bridge.handle({"type": "audio_play_ack", "id": message["id"], "index": message["index"]})
    bridge = Bridge(Client(), send)
    bridge.handle({"type": "avatar_speak", "id": "speak-1", "text": "返事"})
    bridge.worker.join(3)
    assert not bridge.worker.is_alive()
    assert [m["type"] for m in sent] == ["working", "audio_play_begin", "audio_play_chunk", "audio_play_chunk", "audio_play_chunk", "audio_play_end", "audio_speak_done"]
    assert b"".join(bytes.fromhex(m["data"]) for m in sent if m["type"] == "audio_play_chunk") == b"\x01\x02" * 5000


def test_desk_partial_and_today_tasks_only():
    client = Xangi("http://localhost")

    def read(path):
        assert not path.endswith("/items")
        if path == "/api/extensions/xangi-tasks/service/api/tasks":
            return {
                "tasks": [
                    {"id": "a", "status": "open", "title": "目標", "description": "非表示"},
                    {"id": "b", "status": "open", "title": "提出"},
                    {"id": "c", "status": "closed", "title": "完了"},
                    {"id": "d", "status": "inbox", "title": "受信"},
                    {"id": "e", "status": "open", "title": "明日"},
                ],
                "dateSummaries": {
                    "a": {"targetToday": True, "deadlineToday": False},
                    "b": {"targetToday": True, "deadlineToday": True},
                    "e": {"targetToday": False, "deadlineToday": False},
                },
            }
        if path.endswith("/weather"):
            raise TimeoutError
        return {"events": []}

    client.get_json = read
    sent = []
    bridge = Bridge(client, sent.append)
    bridge.handle({"type": "desk", "id": "desk-1"})
    bridge.worker.join(2)
    assert sent[-1]["type"] == "desk" and sent[-1]["id"] == "desk-1"
    text = sent[-1]["text"]
    assert "今日のタスク\n締切 提出\n・目標" in text
    assert text.count("提出") == 1
    assert all(word not in text for word in ("買い物", "非表示", "明日", "完了", "受信"))
    assert "取得できません" in text and "今日の予定\nなし" in text


def test_desk_japan_date_and_heartbeat():
    from datetime import date

    from bridge import heartbeat, today_events

    events = [{"start": "2026-12-25T15:30:00Z", "summary": "会議"},
              {"start": "2026-12-26", "title": "終日予定"},
              {"start": "2026-12-26T15:30:00Z", "summary": "翌日"}]
    assert today_events({"events": events}, date(2026, 12, 26)) == ["終日  終日予定", "00:30  会議"]
    packet = heartbeat()
    assert packet["type"] == "ready" and len(packet["clock"]) == 5 and len(packet["date"]) == 10


def test_today_events_partial_month_and_confirmed_empty_day():
    from datetime import date

    from bridge import today_events

    today = date(2026, 12, 26)
    data = {"incomplete": True, "error": "一部未確認", "events": [],
            "confirmedDays": ["2026-12-26"]}
    assert today_events(data, today) == []
    data["events"] = [{"start": "2026-12-27T00:00:00+09:00", "all_day": True,
                       "summary": "休日"}]
    assert today_events(data, today) == []
    assert today_events(data, date(2026, 12, 27)) == ["一部の予定は未確認", "終日  休日"]
    assert today_events(data, date(2026, 12, 28)) == ["一部の予定は未確認"]
    assert today_events({"events": [], "error": "接続失敗"}, today) == ["カレンダー接続エラー"]
    assert today_events({"events": [], "stale": True}, today) == ["前回の取得値"]


def test_desk_partial_calendar_warning_does_not_count_as_an_event():
    from datetime import datetime

    from bridge import JST

    client = Xangi("http://localhost")
    day = datetime.now(JST).date().isoformat()
    events = []
    client.get_json = lambda path: {"days": [], "events": events, "incomplete": True}
    assert "一部の予定は未確認\n\n今日のタスク" in client.desk()
    events.extend({"start": day, "summary": str(i)} for i in range(6))
    assert "終日 4\nほか 1 件" in client.desk()

def test_desk_tasks_empty_unavailable_and_limit():
    client = Xangi("http://localhost")
    data = {"tasks": [], "dateSummaries": {}, "events": [], "days": []}
    client.get_json = lambda path: data
    assert "今日のタスク\nなし" in client.desk()
    data["tasks"] = [{"id": i, "status": "open", "title": "タスク" + i} for i in "123456"]
    assert "今日のタスク\n取得できません" in client.desk()
    data["dateSummaries"] = {i: {"targetToday": False, "deadlineToday": True} for i in "123456"}
    assert "締切 タスク5\nほか 1 件" in client.desk()


def test_transcript_can_trigger_immediate_submit():
    replied = threading.Event()

    class Client:
        avatar_session_id = None

        def transcribe(self, pcm):
            return " はい "

        def chat(self, text, avatar=False):
            assert avatar and text == "はい"
            return "了解"

    sent = []

    def send(message):
        sent.append(message)
        if message["type"] == "reply":
            replied.set()
        if message["type"] == "audio_transcript":
            bridge.handle({"type": "avatar_submit", "id": "next", "text": message["text"]})

    bridge = Bridge(Client(), send)
    bridge.handle({"type": "audio_begin", "id": "mic", "size": 2})
    bridge.handle({"type": "audio_chunk", "id": "mic", "index": 0, "data": "1234"})
    bridge.handle({"type": "audio_commit", "id": "mic"})
    assert replied.wait(2)
    assert [m["type"] for m in sent] == ["audio_ready", "working", "audio_transcript", "working", "reply"]

def test_prepare_recording_keeps_full_length_and_avoids_clipping():
    loud = b"\x00\x80\xff\x7f" * 80000
    assert prepare_recording(loud) == (loud, 32768, 1)
    padded, peak, gain = prepare_recording(loud[:-6])
    assert padded == b"\0\0" + loud[:-6] + b"\0\0"
    assert (peak, gain) == (32768, 1)
    assert prepare_recording(bytes(32000)) == (bytes(48384), 0, 1)
    assert prepare_recording(b"\x01\x00" * 16000)[2] == 1


@pytest.mark.parametrize("failure", [False, True])
def test_empty_recognition_and_failures_are_distinct(capsys, failure):
    class Client:
        def transcribe(self, pcm):
            if failure:
                raise RuntimeError("private")
            return " "

    sent = []
    bridge = Bridge(Client(), sent.append)
    bridge.handle({"type": "audio_begin", "id": "mic", "size": 2})
    bridge.handle({"type": "audio_chunk", "id": "mic", "index": 0, "data": "1234"})
    bridge.handle({"type": "audio_commit", "id": "mic"})
    bridge.worker.join(2)
    log = capsys.readouterr().out
    assert "private" not in log and "1234" not in log
    assert ('"outcome": "error"' if failure else '"outcome": "empty"') in log
    assert sent[-1]["type"] == ("error" if failure else "audio_transcript")
    assert not bridge.busy.locked()
