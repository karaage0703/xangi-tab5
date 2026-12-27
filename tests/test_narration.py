import threading

import pytest

from bridge import Bridge, LongSpeech, Xangi


def stream(chat, synth, action=None, kind="avatar_submit", text="質問"):
    sent = []
    client = Xangi("http://localhost")
    client.avatar_tts = "piper"
    client.chat = chat
    client.synthesize = synth

    def send(packet):
        sent.append(packet)
        if action and action(bridge, packet):
            return
        if packet["type"].startswith("audio_play_"):
            bridge.handle({"id": "turn", "type": "audio_play_ack", "index": packet.get("index", -1)})

    bridge = Bridge(client, send)
    bridge.handle({"type": kind, "id": "turn", "text": text, "stream": True})
    bridge.worker.join(3)
    assert not bridge.busy.locked()
    return sent


def test_early_audio_and_next_transfer_before_final():
    second = threading.Event()
    spoken = []
    ends = []

    def chat(text, avatar, on_text):
        on_text("一。二。途中")
        assert second.wait(2)
        on_text("一。二。途中")
        return "一。二。途中です"

    def action(bridge, packet):
        if packet["type"] == "audio_play_end":
            ends.append(packet)
            if len(ends) == 2:
                second.set()

    sent = stream(chat, lambda s: spoken.append(s) or b"00", action)
    assert spoken == ["一。", "二。", "途中です"]
    assert sent[1]["type"] == "reply_part"
    assert sent[-1]["type"] == "reply" and sent[-1]["stream"]
    assert sent[-1]["text"] == "一。二。途中です"


def test_cancel_during_transfer_preserves_answer():
    spoken = []

    def stop(bridge, packet):
        if packet["type"] == "audio_play_chunk":
            bridge.handle({"type": "audio_cancel", "id": "turn"})
            return True

    sent = stream(lambda *a, **kw: "先。次。", lambda s: spoken.append(s) or b"00", stop)
    assert sent[-1]["text"] == "先。次。" and sent[-1]["stopped"]
    assert spoken == ["先。"]
    assert not any(m["type"] == "audio_play_end" for m in sent)


def test_manual_replay_splits_long_audio():
    spoken = []

    def synth(s):
        if len(s) > 3:
            raise LongSpeech()
        spoken.append(s)
        return b"00"

    sent = stream(None, synth, kind="avatar_speak", text="あいうえお。")
    assert spoken == ["あいう", "えお。"]
    assert sent[-1]["type"] == "audio_speak_done" and not sent[-1]["speechError"]


def test_failure_does_not_lose_text():
    def synth(s):
        raise RuntimeError()

    sent = stream(lambda *a, **kw: "回答", synth)
    assert sent[-1]["speechError"] and sent[-1]["text"] == "回答"


def test_sse_text_before_disconnect(api):
    client, _, mode = api
    mode["value"] = "disconnect"
    updates = []
    with pytest.raises(RuntimeError):
        client.chat("hello", on_text=updates.append)
    assert updates == ["partial"]


def test_stop_during_queued_segment_never_starts_third():
    spoken = []

    def action(bridge, packet):
        if packet["type"] == "audio_play_end" and len(spoken) == 2:
            bridge.handle({"type": "audio_cancel", "id": "turn"})
            return True

    sent = stream(lambda *a, **kw: "一。二。三。", lambda s: spoken.append(s) or b"00", action)
    assert sent[-1]["stopped"] and spoken == ["一。", "二。"]


def test_final_omits_progress_without_repeat():
    sent_audio = threading.Event()
    spoken = []

    def chat(text, avatar, on_text):
        on_text("確認します。回答。")
        assert sent_audio.wait(2)
        return "回答。"

    def synth(s):
        spoken.append(s)
        if s == "回答。":
            sent_audio.set()
        return b"00"

    sent = stream(chat, synth)
    assert sent[-1]["text"] == "回答。"
    assert spoken == ["確認します。", "回答。"]
