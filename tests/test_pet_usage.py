import json

import pytest

import pets
from bridge import MAX_FRAME, Bridge, Xangi
from usage import quotas, summary


def test_agent_pet_and_device_frames(monkeypatch):
    c = Xangi("http://localhost")
    c.get_json = lambda path: {"characterSettings": {
        "selectedCharacter": "one", "customCharacters": [{"id": "one", "agentId": "agent:1"}]}}
    frames = [[f"{i:04x}" * 9216] for i in range(4)]
    monkeypatch.setattr(pets, "selected_pet", lambda client, agent: frames if agent == "agent:1" else None)
    sent = []
    b = Bridge(c, sent.append)
    b.handle({"type": "avatar_open", "id": "a", "pet": True})
    b.worker.join(2)
    assert sent[-2]["counts"] == [1] * 4
    assert sent[-1]["pixels"] == frames[3][0]
    before = len(sent)
    for ident, index in [("old", 0), ("a", -1), ("a", True), ("a", 4)]:
        b.handle({"type": "pet_next", "id": ident, "index": index})
    assert len(sent) == before
    for i in range(4):
        b.handle({"type": "pet_next", "id": "a", "index": i})
        assert sent[-1]["pixels"] == frames[i][0]
    assert all(len(json.dumps(m).encode()) < MAX_FRAME for m in sent)


@pytest.mark.parametrize("url", ["https://evil.invalid/image", "//evil.invalid", "/api/agents/a/pet/image/extra"])
def test_pet_reject_other_locations(url):
    c = Xangi("http://localhost")
    c.get_json = lambda path: {"status": "ready", "imageUrl": url}
    with pytest.raises(ValueError):
        pets.pet_atlas(c, "a")
    c.get_json = lambda path: {"status": "hidden"}
    assert pets.selected_pet(c, "a") is None


def test_rows_ignore_empty_and_reject_missing():
    atlas = bytearray(1536 * 1872 * 4)
    with pytest.raises(ValueError):
        pets.pack_rows(atlas)
    for row in pets.ROWS:
        start = row * 208 * 1536 * 4
        atlas[start:start+4] = bytes([255, 0, 0, 255])
    rows = pets.pack_rows(atlas)
    assert [len(row) for row in rows] == [1]*4
    assert rows[0][0][16:20] == "00f8"


def test_usage_exact_session_only_and_cache_not_added():
    c = Xangi("http://localhost")
    c.avatar_session_id = "active"
    c.get_json = lambda path: {"sessions": [
        {"id": "inactive", "tokenUsage": {"inputTokens": 9999, "outputTokens": 50}},
        {"id": "active", "tokenUsage": {"inputTokens": 100, "cachedInputTokens": 20, "outputTokens": 3}},
    ]}
    assert "合計 103 " in summary(c, True)
    assert "会話開始後" in summary(c, False)
    sent = []
    b = Bridge(c, sent.append)
    b.handle({"type": "usage", "id": "u", "avatar": True})
    worker = b.usage_worker
    if worker:
        worker.join(2)
    assert sent[0]["type"] == "usage" and "103" in sent[0]["text"]


def test_quota_boundaries_and_stale():
    rows = quotas({"stale": True, "providers": [{"label": "X", "groups": [{"windows": [
        {"usedPercent": 25, "resetsAt": 3700}, {"usedPercent": True}, {"usedPercent": 110}
    ]}]}]}, 100)
    assert len(rows) == 2
    assert "残り 75%" in rows[0] and "1時間0分" in rows[0] and "前回値" in rows[0]
    assert "残り 0%" in rows[1]


def test_usage_refresh_keeps_last_tap(monkeypatch):
    from threading import Event

    started, release = Event(), Event()

    def delayed(client, avatar):
        started.set()
        assert release.wait(2)
        return "pet" if avatar else "chat"

    monkeypatch.setattr("usage.summary", delayed)
    sent = []
    b = Bridge(Xangi("http://localhost"), sent.append)
    b.handle({"type": "usage", "id": "first"})
    assert started.wait(2)
    worker = b.usage_worker
    b.handle({"type": "usage", "id": "last", "avatar": True})
    release.set()
    worker.join(2)
    assert sent == [{"type": "usage", "id": "last", "text": "pet"}]


def test_pull_does_not_wait_for_mouth_and_home_is_independent(monkeypatch):
    import avatar

    frames = [["abcd"] for _ in range(4)]
    monkeypatch.setattr(avatar, "selected_avatar", lambda *a, **kw: {
        "agentId": "one", "language": "ja", "speaker": 1, "stt": "whisper",
        "tts": "voicevox", "pet": frames, "mouthPixels": "abcd", "pixels": "abcd"})
    sent = []
    client = Xangi("http://localhost")
    client.desk = lambda: "晴れ"
    b = Bridge(client, sent.append)
    b.handle({"type": "avatar_open", "pet": True, "pull": True, "id": "pet"})
    b.worker.join(2)
    assert [m["type"] for m in sent] == ["working", "avatar_ready"]
    b.busy.acquire()
    b.handle({"type": "desk", "independent": True, "id": "home"})
    b.home_worker.join(2)
    assert sent[-1]["text"] == "晴れ" and b.busy.locked()
    b.handle({"type": "pet_next", "id": "pet", "index": 0})
    assert sent[-1]["type"] == "pet_frame"


def test_graph_uses_real_counts_and_clamps_quota():
    c = Xangi("http://localhost")
    c.avatar_session_id = "a"
    c.get_json = lambda path: {
        "sessions": [{"id": "a", "tokenUsage": {"inputTokens": 123, "outputTokens": 45}}],
        "providers": [{"id": "test", "groups": [{"windows": [{"usedPercent": 110}]}]}]}
    chart = {"bars": []}
    summary(c, True, chart)
    assert chart["tokens"] == [123, 45]
    assert chart["bars"][0]["used"] == 100


def test_monitor_alignment():
    chart = {"bars": []}
    quotas({"providers": [{"label": "Codex", "groups": [
        {"id": "codex_bengalfox", "windows": [{"usedPercent": 43}]},
        {"id": "codex", "windows": [{"label": "5h", "usedPercent": 12.5,
                                     "resetsAt": 1900, "windowDurationMins": 60}]}
    ]}]}, 100, chart)
    assert len(chart["bars"][0].pop("key")) == 14
    assert chart["bars"] == [{"label": "Codex 5h", "used": 12.5,
                              "pace": 50, "detail": "01/01 09:31"}]


def test_monitor_default_sources_and_pagination():
    from usage import activity

    class Client:
        def get_json(self, path):
            assert path.startswith("/api/sessions?") and "lifecycle=open" in path
            def row(i, **kw):
                return dict(id=i, title=i, lifecycle="open", **kw)
            if "offset=0&" in path:
                return {"sessions": [row("idle"), row("hidden", sessionMode="stateless"),
                                     row("auto", executionOrigin="automation"), row("schedule", scope="scheduler"),
                                     dict(row("old"), lifecycle="closed")],
                        "meta": {"hasMore": True, "nextOffset": 5}}
            assert "offset=5&" in path
            return {"sessions": [row("idle"), row("demo", isActive=True, sessionMode="stateless",
                                     activity={"state": "tool", "textPreview": "private"},
                                     progressCard={"plan": [{"status": "in_progress", "step": "build"}]}),
                                 row("child", agentRunStatus="queued"), row("worker", agentRunStatus="running")]}

    chart = {}
    text = activity(Client(), chart)
    assert "実行中  3件" in text and "作業中  4件" in text
    assert [r["state"] for r in chart["activity"]] == ["実行中", "実行待ち", "実行中", "入力待ち"]
    assert chart["activity"][0]["detail"] == "build"
    assert "private" not in str(chart)


def test_activity_partial_failure():
    from usage import activity

    class Offline:
        def get_json(self, path):
            raise TimeoutError

    chart = {}
    assert "取得失敗" in activity(Offline(), chart)
    assert chart["activity"] == []


def test_quota_visibility_follows_identity_across_refresh():
    def keys(order, used):
        chart = {"bars": []}
        quotas({"providers": [{"id": pid, "label": "Codex", "groups": [
            {"id": "codex", "windows": [{"label": "5h", "usedPercent": used}]}
        ]} for pid in order]}, 0, chart)
        return [item["key"] for item in chart["bars"]]

    first = keys(["a", "b"], 20)
    assert len(set(first)) == 2
    assert keys(["b", "a"], 35) == first[::-1]


def test_session_details_fit_device_frame():
    import json

    from bridge import MAX_FRAME
    from usage import activity

    class Client:
        def get_json(self, path):
            return {"sessions": [{"id": i, "title": "長" * 150, "isActive": True, "lifecycle": "open",
                                  "progressCard": {"plan": [{"status": "in_progress", "step": "あ" * 500}]}}
                                 for i in range(12)]}

    chart = {}
    text = activity(Client(), chart)
    row = chart["activity"][0]
    assert row["title"] == "長" * 150
    assert row["steps"].startswith("[現在]") and row["steps"].endswith("…")
    assert len(json.dumps(dict(chart, text=text), ensure_ascii=False).encode()) + 128 < MAX_FRAME


def test_monitor_history_requires_selection_and_is_read_only():
    sent, paths = [], []

    class Client:
        def get_json(self, path):
            paths.append(path)
            if path.startswith("/api/sessions?"):
                return {"sessions": [{"id": "session/a", "title": "demo", "lifecycle": "open"}]}
            assert path == "/api/sessions/session%2Fa?limit=12&cursor=tail"
            return {"id": "session/a", "messages": [
                {"role": "system", "content": "secret"},
                {"role": "user", "content": "[__XANGI_AUTOTALK_INTERNAL__]secret"},
                {"role": "user", "content": "質問"},
                {"role": "tool", "content": "secret"},
                {"role": "assistant", "content": "返答", "attachments": ["secret"]}]}

    b = Bridge(Client(), sent.append)

    def call(kind, **kwargs):
        b.handle(dict(type=kind, id="test", **kwargs))
        worker = b.usage_worker
        if worker:
            worker.join(3)
        return sent.pop()

    ref = call("usage", activity=True, chart=True)["activity"][0]["ref"]
    assert len(ref) == 24 and len(paths) == 1
    assert "選び直して" in call("conversation", ref="session/a")["text"]
    assert len(paths) == 1
    call("usage", activity=True, chart=True)
    assert call("conversation", ref=ref) == {
        "type": "conversation", "id": "test", "text": "【xangi】\n返答\n\n【ユーザー】\n質問"}
    call("usage", activity=True, chart=True)
    assert "選び直して" in call("conversation", ref=ref)["text"]


def test_monitor_history_limit_and_mismatched_id():
    from usage import conversation

    class Client:
        def get_json(self, path):
            return {"id": "demo", "messages": [
                {"role": "assistant", "content": str(i) + "例" * 1000} for i in range(10)]}

    result = conversation(Client(), "demo")
    assert result.count("【xangi】") == 6 and result.count("…") == 6
    assert result.startswith("【xangi】\n9") and "例" not in conversation(Client(), "other")


def test_duplicate_pet_frames_require_device_opt_in():
    sent = []
    b = Bridge(Xangi("http://localhost"), sent.append)
    b.pet = ("pet", ["a", "b", "a"])
    for index in (0, 1, 2):
        b.handle({"type": "pet_next", "id": "pet", "index": index, "reuse": True})
    assert sent[0]["pixels"] == "a" and sent[1]["pixels"] == "b"
    assert sent[2] == {"type": "pet_frame", "id": "pet", "index": 2, "copy": 0}
    b.handle({"type": "pet_next", "id": "pet", "index": 2})
    assert sent[-1]["pixels"] == "a"


def test_activity_pages_and_shrinking_list():
    class Client:
        count = 25

        def get_json(self, path):
            return {"sessions": [{"id": str(i), "title": str(i), "lifecycle": "open"}
                                 for i in range(self.count)]}

    sent = []
    b = Bridge(Client(), sent.append)

    def load(page):
        b.handle(dict(type="usage", id="page", chart=True, activity=True, page=page))
        worker = b.usage_worker
        if worker:
            worker.join(3)
        return sent.pop()

    pages = [load(i) for i in range(3)]
    assert [p["page"] for p in pages] == [0, 1, 2]
    assert all(p["pages"] == 3 for p in pages)
    assert [r["title"] for p in pages for r in p["activity"]] == list(map(str, range(25)))
    b.client.count = 12
    assert load(2)["page"] == 0
    assert load(-1)["page"] == 0
