import binascii
import struct
import zlib

import pytest

from avatar import IMAGE_SIZE, png_rgb565, selected_avatar
from bridge import Xangi


def chunk(kind, body):
    return struct.pack("!I", len(body)) + kind + body + struct.pack("!I", binascii.crc32(kind + body) & 0xffffffff)


def png(colour, row, width=1, height=1, prefix=b""):
    header = struct.pack("!IIBBBBB", width, height, 8, colour, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + prefix + chunk(b"IDAT", zlib.compress(b"\0" + row)) + chunk(b"IEND", b"")


@pytest.mark.parametrize("colour,row,expected", [(2, b"\xff\0\0", b"\x00\xf8"), (6, b"\0\xff\0\xff", b"\xe0\x07"), (0, b"\0", b"\x00\x00")])
def test_png_converts_to_rgb565(colour, row, expected):
    result = bytes.fromhex(png_rgb565(png(colour, row)))
    assert len(result) == IMAGE_SIZE * IMAGE_SIZE * 2
    assert result[:2] == expected


def test_reject_bad_png():
    image = bytearray(png(2, b"\xff\0\0"))
    image[29] ^= 1
    with pytest.raises(ValueError):
        png_rgb565(bytes(image))
    with pytest.raises(ValueError):
        png_rgb565(b"not-png")


def test_avatar_requires_selected_agent():
    client = Xangi("http://localhost")
    client.get_json = lambda _: {"characterSettings": {"selectedCharacter": "missing", "customCharacters": []}}
    with pytest.raises(ValueError, match="Agent"):
        selected_avatar(client)


def test_selected_avatar_fetches_agent_workspace_image(monkeypatch):
    client = Xangi("http://localhost", "secret")
    client.get_json = lambda _: {"characterSettings": {"selectedCharacter": "c1", "customCharacters": [{"id": "c1", "agentId": "agent", "imageClosed": "assets/my face.png"}]}, "agents": [{"id": "agent", "name": "助手"}]}
    requests = []
    class Response:
        def __enter__(self): return self
        def __exit__(self, *args): pass
        def read(self, limit): return png(2, b"\xff\0\0")
    class Opener:
        def open(self, request, timeout):
            requests.append(request)
            return Response()
    monkeypatch.setattr("avatar.build_opener", lambda *args: Opener())
    result = selected_avatar(client)
    assert result["name"] == "助手" and result["agentId"] == "agent"
    assert len(result["pixels"]) == IMAGE_SIZE * IMAGE_SIZE * 4
    assert result["mouthAvailable"] is True and result["mouthPixels"] == result["pixels"]
    assert "agentId=agent" in requests[0].full_url
    assert "path=assets%2Fmy+face.png" in requests[0].full_url
    assert requests[0].get_header("Authorization") == "Bearer secret"


def test_transcribe_sends_wav_to_avatar(monkeypatch):
    import io
    import json
    import wave

    client = Xangi("http://localhost", "secret", timeout=2)
    client.avatar_language = "ja-JP"
    captured = []
    class Response:
        def __enter__(self): return self
        def __exit__(self, *args): pass
        def read(self, limit): return json.dumps({"text": "こんにちは"}).encode()
    class Opener:
        def open(self, request, timeout):
            captured.append(request)
            return Response()
    monkeypatch.setattr("bridge.build_opener", lambda *args: Opener())
    assert client.transcribe(b"\x00\x00\x01\x00") == "こんにちは"
    with wave.open(io.BytesIO(captured[0].data), "rb") as wav:
        assert (wav.getframerate(), wav.getnchannels(), wav.getsampwidth()) == (16000, 1, 2)
        assert wav.readframes(2) == b"\x00\x00\x01\x00"


def test_synthesize_converts_stereo_pcm_to_16k(monkeypatch):
    import io
    import wave

    encoded = io.BytesIO()
    with wave.open(encoded, "wb") as wav:
        wav.setnchannels(2)
        wav.setsampwidth(2)
        wav.setframerate(32000)
        wav.writeframes(struct.pack("<hhhhhhhh", 1000, 3000, 0, 0, -1000, 1000, 0, 0))
    class Response:
        def __enter__(self): return self
        def __exit__(self, *args): pass
        def read(self, limit): return encoded.getvalue()
    class Opener:
        def open(self, request, timeout): return Response()
    monkeypatch.setattr("bridge.build_opener", lambda *args: Opener())
    client = Xangi("http://localhost")
    client.avatar_tts = "piper"
    assert client.synthesize("hello") == struct.pack("<hh", 2000, 0)


@pytest.mark.parametrize("width,height", [(2, 1586), (1586, 2), (992, 1586)])
def test_avatar_fit_without_stretching(width, height):
    raw = (b"\0" + b"\xff" * width) * height
    result = bytes.fromhex(png_rgb565(png(0, raw[1:], width, height)))
    assert len(result) == IMAGE_SIZE**2 * 2
    assert result[:2] != b"\xff\xff"
    center = (IMAGE_SIZE - 1) // 2
    offset = (center * IMAGE_SIZE + center) * 2
    assert result[offset:offset + 2] == b"\xff\xff"


def test_avatar_rejects_oversized_header():
    with pytest.raises(ValueError, match="Unsupported PNG format"):
        png_rgb565(png(0, b"", 2049, 1))


def test_device_agent_switch_isolated_sessions_and_failed_selection(monkeypatch):
    from bridge import Bridge

    config = {"agents": [{"id": "a", "name": "Alpha"}, {"id": "b", "name": "Beta"}],
              "characterSettings": {"selectedCharacter": "one", "customCharacters": [
                  {"id": "one", "agentId": "a", "tts": "voicevox", "speaker": 5}]}}
    client = Xangi("http://localhost")
    client.get_json = lambda _: config
    client.session_id = "normal"
    frames = [["0000" * 9216] for _ in range(4)]
    monkeypatch.setattr("pets.selected_pet", lambda c, agent: frames if agent == "a" else None)
    sent = []
    bridge = Bridge(client, sent.append)

    def select(agent):
        bridge.handle({"type": "avatar_open", "id": str(len(sent)), "agentId": agent, "pet": True})
        bridge.worker.join(2)
        assert not bridge.worker.is_alive()

    bridge.handle({"type": "agents", "id": "list"})
    bridge.worker.join(2)
    assert sent[-1]["agents"] == config["agents"]
    select("a")
    assert bridge.pet and client.avatar_speaker == 5
    client.avatar_session_id = "first"
    select("b")
    assert not bridge.pet and client.avatar_session_id is None
    assert sent[-2]["name"] == "Beta" and len(sent[-2]["pixels"]) == 96 * 96 * 4
    client.avatar_session_id = "second"
    select("a")
    assert client.avatar_session_id == "first" and client.avatar_agent_id == "a"
    select("missing")
    assert sent[-1]["type"] == "error" and bridge.pet and client.avatar_agent_id == "a"
    bridge.handle({"type": "avatar_submit", "id": "wrong", "agentId": "b", "text": "test"})
    assert sent[-1]["type"] == "error"
    bridge.handle({"type": "avatar_new", "id": "clear", "agentId": "a"})
    select("b")
    assert client.avatar_session_id == "second"
    select("a")
    assert client.avatar_session_id is None and client.session_id == "normal"
    assert config["characterSettings"]["selectedCharacter"] == "one"
