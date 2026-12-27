"""Explicit USB device -> xangi Web Chat API. No listeners or shell execution."""

import argparse
import array
import io
import json
import os
import re
import sys
import threading
import time
import wave
from collections import deque
from datetime import datetime, timedelta, timezone
from urllib.parse import urlencode, urlsplit
from urllib.request import HTTPRedirectHandler, Request, build_opener

import serial

from ime import JapaneseInput

MAX_FRAME = 49152
MAX_TEXT = 2048
MAX_REPLY_BYTES = 12000
MAX_AUDIO_BYTES = 320000


JST = timezone(timedelta(hours=9))


def heartbeat():
    now = datetime.now(JST)
    return {"type": "ready", "clock": now.strftime("%H:%M"), "date": now.strftime("%Y/%m/%d")}


def desk_rows(entries):
    rows = entries[:5]
    if len(entries) > 5:
        rows.append(f"ほか {len(entries) - 5} 件")
    return rows


def today_tasks(data):
    """Use xangi-tasks' JST date policy and keep private task details off the device."""
    tasks, summaries = data["tasks"], data["dateSummaries"]
    if not isinstance(tasks, list) or not isinstance(summaries, dict):
        raise ValueError("Invalid task list")
    deadlines, goals = [], []
    for task in tasks:
        if task["status"] != "open":
            continue
        dates = summaries[task["id"]]
        if type(dates["deadlineToday"]) is not bool or type(dates["targetToday"]) is not bool:
            raise ValueError("Invalid date summary")
        if dates["deadlineToday"]:
            deadlines.append("締切 " + task["title"])
        elif dates["targetToday"]:
            goals.append("・" + task["title"])
    return desk_rows(deadlines + goals)


def today_events(data, today):
    partial = data.get("incomplete") is True
    confirmed = data.get("confirmedDays")
    verified = isinstance(confirmed, list) and today.isoformat() in confirmed
    if not partial and data.get("error") and not data.get("events"):
        return ["カレンダー接続エラー"]
    entries = []
    for item in data["events"]:
        raw = item["start"]
        start = datetime.fromisoformat(raw)
        if start.tzinfo:
            start = start.astimezone(JST)
        if start.date() == today:
            time_label = "終日" if item.get("all_day") or len(raw) == 10 else start.strftime("%H:%M")
            title = str(item.get("summary") or item.get("title") or "予定")
            entries.append((start.time(), f"{time_label}  {title}"))
    warnings = ["前回の取得値"] if data.get("stale") else []
    if partial and not verified:
        warnings.append("一部の予定は未確認")
    return warnings + desk_rows([line for _, line in sorted(entries)])


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        # A redirect must not forward credentials or replay a chat request.
        return None


def clip_reply(text):
    raw = text.encode("utf-8")
    if len(raw) <= MAX_REPLY_BYTES:
        return text
    return raw[:MAX_REPLY_BYTES].decode("utf-8", errors="ignore") + "\n[続きはxangiのWeb画面で確認]"


def sse_events(response):
    """Parse SSE incrementally, including CRLF, comments and multiline data."""
    event, data, size = "message", [], 0
    for raw in response:
        if len(raw) > 1024 * 1024:
            raise ValueError("SSE line too large")
        line = raw.decode("utf-8").rstrip("\r\n")
        if not line:
            if data:
                yield event, json.loads("\n".join(data))
            event, data, size = "message", [], 0
        elif line.startswith("event:"):
            event = line[6:].strip()
        elif line.startswith("data:"):
            data.append(line[5:].lstrip(" "))
            size += len(line)
            if size > 1024 * 1024:
                raise ValueError("SSE event too large")


def prepare_recording(pcm):
    """Give Whisper context on both edges without trimming or clipping speech."""
    samples = array.array("h", pcm)
    if sys.byteorder != "little":
        samples.byteswap()
    peak = max(map(abs, samples), default=0)
    gain = min(6, max(1, 12000 // peak)) if peak >= 320 else 1
    if gain > 1:
        samples = array.array("h", (sample * gain for sample in samples))
        if sys.byteorder != "little":
            samples.byteswap()
        pcm = samples.tobytes()
    # Pad inside the existing ten-second budget; never cut the recording.
    pad = bytes(min(256 * 32, max(0, (MAX_AUDIO_BYTES - len(pcm)) // 4 * 2)))
    return pad + pcm + pad, peak, gain


class LongSpeech(ValueError):
    pass


class Xangi:
    def __init__(self, base_url, token="", timeout=600):
        url = urlsplit(base_url)
        if url.scheme not in ("http", "https") or not url.hostname or url.username:
            raise ValueError("Use an http(s) URL without embedded credentials")
        if url.query or url.fragment or url.path not in ("", "/"):
            raise ValueError("Use the xangi origin URL without path/query")
        if url.scheme == "http" and url.hostname not in ("localhost", "127.0.0.1", "::1"):
            raise ValueError("Remote xangi requires HTTPS; use loopback for a local bridge")
        if not isinstance(token, str) or "\r" in token or "\n" in token:
            raise ValueError("Invalid authentication token")
        self.base_url, self.token, self.timeout = base_url.rstrip("/"), token, timeout
        self.session_id = None
        self.avatar_session_id = None
        self.avatar_agent_id = None
        self.avatar_language = "ja-JP"
        self.avatar_stt = "whisper"
        self.avatar_tts = "browser"
        self.avatar_speaker = 1

    def request(self, path, body):
        headers = {"Content-Type": "application/json", "Accept": "application/json"}
        if self.token:
            headers["Authorization"] = "Bearer " + self.token
        return build_opener(NoRedirect).open(
            Request(self.base_url + path, json.dumps(body, ensure_ascii=False).encode(), headers),
            timeout=self.timeout,
        )

    def get_json(self, path):
        headers = {"Accept": "application/json"}
        if self.token:
            headers["Authorization"] = "Bearer " + self.token
        with build_opener(NoRedirect).open(
            Request(self.base_url + path, headers=headers), timeout=min(self.timeout, 30)
        ) as response:
            data = response.read(1024 * 1024 + 1)
        if len(data) > 1024 * 1024:
            raise ValueError("Response too large")
        return json.loads(data)

    def desk(self):
        base = "/api/extensions/xangi-dashboard/service/api/"
        today = datetime.now(JST).date()
        lines = [today.strftime("%m/%d") + "  天気  /  Open-Meteo"]

        def section(path, render):
            try:
                entries = render(self.get_json(path))
                lines.extend([" ".join(str(line).split())[:64] for line in entries] or ["なし"])
            except (OSError, ValueError, TypeError, KeyError, RuntimeError, AttributeError):
                lines.append("取得できません")

        def weather(data):
            for day in data["days"]:
                if day["date"] == today.isoformat():
                    temps = "  ".join(f"{name} {day[key]}度" for name, key in
                                      (("最高", "high"), ("最低", "low")) if day.get(key) is not None)
                    return [day["description"] + "  " + temps + ("（前回値）" if data.get("stale") else "")]
            return ["未設定・取得できません"]

        section(base + "weather", weather)
        lines.append("\n今日の予定")
        section(base + "calendar?month=" + today.strftime("%Y-%m"), lambda data: today_events(data, today))
        lines.append("\n今日のタスク")
        section("/api/extensions/xangi-tasks/service/api/tasks", today_tasks)
        return "\n".join(lines)

    def transcribe(self, pcm):
        if self.avatar_stt != "whisper":
            raise ValueError("Avatar server speech recognition is not selected")
        wav = io.BytesIO()
        with wave.open(wav, "wb") as out:
            out.setnchannels(1)
            out.setsampwidth(2)
            out.setframerate(16000)
            out.writeframes(pcm)
        headers = {"Content-Type": "audio/wav", "Accept": "application/json"}
        if self.token:
            headers["Authorization"] = "Bearer " + self.token
        query = urlencode({"language": self.avatar_language})
        req = Request(self.base_url + "/api/extensions/xangi-avatar/service/api/avatar/stt?" + query,
                      wav.getvalue(), headers)
        with build_opener(NoRedirect).open(req, timeout=min(self.timeout, 120)) as response:
            body = response.read(1024 * 1024 + 1)
        if len(body) > 1024 * 1024:
            raise ValueError("Speech response too large")
        text = json.loads(body).get("text")
        if not isinstance(text, str):
            raise ValueError("Invalid speech response")
        raw = text.encode("utf-8")
        if len(raw) > MAX_TEXT:
            raise ValueError("Speech result too large")
        return text

    def synthesize(self, text):
        if self.avatar_tts not in ("piper", "voicevox"):
            raise ValueError("Server speech synthesis is not selected")
        headers = {"Content-Type": "application/json", "Accept": "audio/wav"}
        if self.token:
            headers["Authorization"] = "Bearer " + self.token
        body = json.dumps({"text": text, "provider": self.avatar_tts,
                           "speaker": self.avatar_speaker, "language": self.avatar_language}, ensure_ascii=False).encode()
        req = Request(self.base_url + "/api/extensions/xangi-avatar/service/api/avatar/tts", body, headers)
        with build_opener(NoRedirect).open(req, timeout=min(self.timeout, 120)) as response:
            data = response.read(2 * 1024 * 1024 + 1)
        if len(data) > 2 * 1024 * 1024:
            raise ValueError("Speech audio too large")
        with wave.open(io.BytesIO(data), "rb") as audio:
            rate, channels, width, frames = audio.getframerate(), audio.getnchannels(), audio.getsampwidth(), audio.getnframes()
            if not 8000 <= rate <= 48000 or channels not in (1, 2) or width != 2 or audio.getcomptype() != "NONE":
                raise ValueError("Unsupported speech audio format")
            samples = (frames * 16000 + rate - 1) // rate
            if not 0 < samples <= MAX_AUDIO_BYTES // 2:
                raise LongSpeech("Speech audio exceeds ten seconds")
            pcm = audio.readframes(frames)
        if len(pcm) != frames * channels * 2:
            raise ValueError("Incomplete speech audio")
        output = bytearray()
        for index in range(samples):
            offset = (index * rate // 16000) * channels * 2
            value = int.from_bytes(pcm[offset:offset + 2], "little", signed=True)
            if channels == 2:
                value = (value + int.from_bytes(pcm[offset + 2:offset + 4], "little", signed=True)) // 2
            output.extend(value.to_bytes(2, "little", signed=True))
        return bytes(output)

    def chat(self, text, avatar=False, on_text=None):
        # Explicitly create our own session; never reuse someone else's latest session.
        session = self.avatar_session_id if avatar else self.session_id
        if avatar and not self.avatar_agent_id:
            raise ValueError("Avatar agent not selected")
        if session is None:
            with self.request("/api/sessions", {"agentId": self.avatar_agent_id} if avatar else {}) as response:
                session = json.load(response)["sessionId"]
            if avatar:
                self.avatar_session_id = session
            else:
                self.session_id = session
        with self.request("/api/chat", {"appSessionId": session, "message": text}) as r:
            if "text/event-stream" not in r.headers.get("Content-Type", ""):
                raise ValueError("Expected an SSE response")
            for event, data in sse_events(r):
                if event == "error":
                    raise RuntimeError("xangi reported an error; check the server log")
                if event == "text" and on_text and isinstance(data.get("fullText"), str):
                    on_text(clip_reply(data["fullText"]))
                if event == "done":
                    text = data.get("response", data.get("result"))
                    if not isinstance(text, str):
                        raise ValueError("Missing final response")
                    session = data.get("sessionId", data.get("appSessionId", session))
                    if avatar:
                        self.avatar_session_id = session
                    else:
                        self.session_id = session
                    return clip_reply(text)
        raise RuntimeError("Disconnected before completion; message was not retried")


def log_duration(stage, started):
    print(json.dumps({"event": "duration", "stage": stage,
                      "ms": round((time.monotonic() - started) * 1000)}), flush=True)


class Narration:
    """One consumer synthesizes and transfers while SSE updates the latest snapshot."""

    def __init__(self, bridge, ident):
        self.bridge, self.ident = bridge, ident
        self.condition = threading.Condition()
        self.latest = ""
        self.finished = self.cancelled = self.failed = False
        self.started = time.monotonic()
        self.first = True
        self.announced = False
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    def update(self, text, final=False):
        with self.condition:
            self.latest, self.finished = text[:2000], final
            self.condition.notify()

    def cancel(self):
        with self.condition:
            self.cancelled = True
            self.condition.notify()
        with self.bridge.playback_condition:
            self.bridge.playback_condition.notify_all()

    def speak(self, phrase):
        if not phrase or self.cancelled or self.bridge.closed.is_set():
            return
        if not self.announced:
            self.announced = True
            self.bridge.send({"type": "speech_start", "id": self.ident})
            if self.cancelled:
                return
        started = time.monotonic()
        try:
            pcm = self.bridge.client.synthesize(phrase)
        except LongSpeech:
            if len(phrase) < 2:
                raise
            mid = len(phrase) // 2
            self.speak(phrase[:mid])
            self.speak(phrase[mid:])
            return
        log_duration("synthesize", started)
        if self.cancelled or self.bridge.closed.is_set():
            return
        self.bridge.transfer(self.ident, pcm, self)
        if self.first:
            log_duration("first_play", self.started)
            self.first = False

    def run(self):
        previous = None
        spoken = ""
        try:
            while True:
                with self.condition:
                    self.condition.wait_for(lambda: self.cancelled or self.finished or self.latest != previous)
                    full, final = self.latest, self.finished
                if self.cancelled or self.bridge.closed.is_set():
                    return
                if final and previous and previous.endswith(full):
                    spoken = spoken[len(previous) - len(full):]
                if not full.startswith(spoken):
                    # A revised snapshot is not necessarily an append. Wait for
                    # the final answer and skip any already spoken suffix.
                    if not final:
                        previous = full
                        continue
                    overlap = next(i for i in range(min(len(full), len(spoken)), -1, -1)
                                   if spoken.endswith(full[:i]))
                    spoken = full[:overlap]
                previous = full
                rest = full[len(spoken):]
                while rest and not self.cancelled:
                    boundary = re.search(r"[。！？!?\n]|\.(?=\s)", rest[:36])
                    if not boundary and len(rest) < 36 and not final:
                        break
                    length = boundary.end() if boundary else min(len(rest), 36)
                    if not boundary and length == 36:
                        pause = list(re.finditer(r"[、，,\s]", rest[16:length]))
                        if pause:
                            length = 16 + pause[-1].end()
                    phrase, rest = rest[:length], rest[length:]
                    spoken += phrase
                    self.speak(phrase.strip())
                    if not final and (self.latest != full or self.finished):
                        break
                if final:
                    return
        except Exception as exc:
            if not self.cancelled:
                self.failed = True
                print(json.dumps({"event": "speech_error", "error": type(exc).__name__}), flush=True)


class Bridge:
    def __init__(self, client, send, ime=None):
        self.client, self.send = client, send
        self.ime = ime or JapaneseInput()
        self.busy = threading.Lock()
        self.seen = deque(maxlen=64)
        self.worker = None
        self.pet = None
        self.agent_sessions = {}
        self.home_worker = None
        self.usage_worker = None
        self.session_refs = {}
        self.previous_refs = {}
        self.usage_lock = threading.Lock()
        self.usage_pending = None
        self.closed = threading.Event()
        self.audio = None
        self.playback = None
        self.playback_condition = threading.Condition()
        self.narration = None

    def shutdown(self):
        self.closed.set()
        narration = self.narration
        if narration:
            narration.cancel()
        if self.audio is not None:
            self.audio = None
            self.busy.release()
        with self.playback_condition:
            self.playback_condition.notify_all()

    def transfer(self, ident, pcm, narration=None):
        started = time.monotonic()
        with self.playback_condition:
            if narration and narration.cancelled:
                return
            playback = {"id": ident, "expected": -1, "acked": -2, "error": False}
            self.playback = playback

        def interrupted():
            return playback["error"] or self.closed.is_set() or (narration and narration.cancelled)

        def wait_ack(index):
            with self.playback_condition:
                ok = self.playback_condition.wait_for(
                    lambda: playback["acked"] == index or interrupted(), timeout=15
                )
                if not ok or interrupted():
                    raise RuntimeError("Audio transfer interrupted")
        try:
            self.send({"type": "audio_play_begin", "id": ident, "size": len(pcm)})
            wait_ack(-1)
            count = 0
            for offset in range(0, len(pcm), 4096):
                with self.playback_condition:
                    playback["expected"] = count
                self.send({"type": "audio_play_chunk", "id": ident,
                           "index": count, "data": pcm[offset:offset + 4096].hex()})
                wait_ack(count)
                count += 1
            with self.playback_condition:
                playback["expected"] = count
            self.send({"type": "audio_play_end", "id": ident, "index": count})
            wait_ack(count)
            log_duration("segment_ready" if narration else "playback_transfer", started)
        finally:
            with self.playback_condition:
                if self.playback is playback:
                    self.playback = None

    def refresh_usage(self):
        from usage import activity, conversation, summary

        while not self.closed.is_set():
            with self.usage_lock:
                ident, avatar, graphical, running, ref, page = self.usage_pending
                self.usage_pending = None
            chart = {"bars": []}
            refs = {}
            if ref is not None:
                text = conversation(self.client, self.session_refs.get(ref) or self.previous_refs.get(ref))
            elif running:
                text = activity(self.client, chart, refs, page)
            else:
                text = summary(self.client, avatar, chart) if graphical else summary(self.client, avatar)
            with self.usage_lock:
                if self.usage_pending:
                    continue
                if not self.closed.is_set():
                    if ref is None and running:
                        # A tap may open details while an automatic refresh is in flight.
                        self.previous_refs, self.session_refs = self.session_refs, refs
                    self.send({"type": "conversation" if ref is not None else "usage", "id": ident,
                               "text": text, **(chart if graphical and ref is None else {})})
                self.usage_worker = None
                return

    def stream_turn(self, ident, text, kind, narration):
        started = time.monotonic()
        last = None

        def update(full, final=False):
            nonlocal last
            if not full or self.closed.is_set():
                return
            now = time.monotonic()
            if last is None:
                log_duration("first_text", started)
            if final or last is None or now - last >= 0.15:
                self.send({"type": "reply_part", "id": ident, "text": full})
                last = now
            if narration:
                narration.update(full, final)

        try:
            if kind == "avatar_submit":
                reply = self.client.chat(text, avatar=True, on_text=update)
                log_duration("agent", started)
                update(reply, True)
                packet = {"type": "reply", "id": ident, "text": reply, "stream": True}
                if not reply and narration:
                    narration.cancel()
            else:
                if narration:
                    narration.update(text, True)
                packet = {"type": "audio_speak_done", "id": ident}
            if narration:
                while not narration.cancelled and narration.thread.is_alive():
                    narration.thread.join(0.1)
                packet["speechError"] = narration.failed
                packet["stopped"] = narration.cancelled
            if not self.closed.is_set():
                self.send(packet)
        finally:
            if narration:
                narration.cancel()
            self.narration = None

    def handle(self, message):
        if not isinstance(message, dict):
            return
        kind, ident = message.get("type"), message.get("id")
        if kind == "hello":
            self.send(heartbeat())
            return
        if not isinstance(ident, str) or not 1 <= len(ident) <= 64:
            return
        if kind == "pet_next":
            index = message.get("index")
            pet = self.pet
            if pet and ident == pet[0] and type(index) is int and 0 <= index < len(pet[1]):
                frame = pet[1][index]
                first = pet[1].index(frame) if message.get("reuse") is True else index
                payload = {"copy": first} if first < index else {"pixels": frame}
                self.send({"type": "pet_frame", "id": ident, "index": index, **payload})
            return
        if kind == "desk" and message.get("independent") is True:
            if self.home_worker and self.home_worker.is_alive():
                return

            def refresh_home():
                try:
                    text = self.client.desk()
                except Exception:
                    text = "ホーム情報の取得に失敗しました"
                if not self.closed.is_set():
                    self.send({"type": "desk", "id": ident, "text": text})

            self.home_worker = threading.Thread(target=refresh_home, daemon=True)
            self.home_worker.start()
            return
        if kind in ("usage", "conversation"):
            ref = message.get("ref") if kind == "conversation" else None
            if kind == "conversation" and not isinstance(ref, str):
                return
            # Coalesce repeated taps; only the latest pane is still visible.
            with self.usage_lock:
                self.usage_pending = (ident, message.get("avatar") is True, message.get("chart") is True,
                                      message.get("activity") is True and message.get("chart") is True, ref,
                                      message.get("page", 0))
                if not self.usage_worker or not self.usage_worker.is_alive():
                    self.usage_worker = threading.Thread(target=self.refresh_usage, daemon=True)
                    self.usage_worker.start()
            return
        if kind == "audio_cancel":
            narration = self.narration
            if narration and narration.ident == ident:
                narration.cancel()
            return
        if kind in ("audio_play_ack", "audio_play_error"):
            with self.playback_condition:
                playback = self.playback
                if playback and playback["id"] == ident:
                    index = message.get("index")
                    if kind == "audio_play_error":
                        playback["error"] = True
                    elif isinstance(index, int) and not isinstance(index, bool) and index == playback["expected"]:
                        playback["acked"] = index
                    self.playback_condition.notify_all()
            return
        if self.audio is not None and time.monotonic() - self.audio["last"] > 30:
            self.audio = None
            self.busy.release()
        if kind == "audio_begin":
            size = message.get("size")
            if ident in self.seen or not isinstance(size, int) or isinstance(size, bool) or not 0 < size <= MAX_AUDIO_BYTES or size % 2:
                self.send({"type": "error", "id": ident, "text": "録音データが不正です"})
                return
            if not self.busy.acquire(blocking=False):
                self.send({"type": "error", "id": ident, "text": "処理中です"})
                return
            self.seen.append(ident)
            self.audio = {"started": time.monotonic(), "id": ident, "size": size, "data": bytearray(), "index": 0,
                          "last": time.monotonic()}
            self.send({"type": "audio_ready", "id": ident})
            return
        if kind in ("audio_chunk", "audio_commit", "audio_abort"):
            state = self.audio
            if not state or state["id"] != ident:
                return
            state["last"] = time.monotonic()
            if kind == "audio_abort":
                self.audio = None
                self.busy.release()
                self.send({"type": "error", "id": ident, "text": "録音を中止しました"})
                return
            if kind == "audio_chunk":
                data, index = message.get("data"), message.get("index")
                try:
                    if not isinstance(data, str) or len(data) > 8192 or len(data) % 2 or not isinstance(index, int) or isinstance(index, bool) or index != state["index"]:
                        raise ValueError("Invalid audio chunk")
                    raw = bytes.fromhex(data)
                    if not raw or len(state["data"]) + len(raw) > state["size"]:
                        raise ValueError("Invalid audio length")
                    state["data"].extend(raw)
                    state["index"] += 1
                except ValueError:
                    self.audio = None
                    self.busy.release()
                    self.send({"type": "error", "id": ident, "text": "録音データを受信できません"})
                return
            self.audio = None
            if len(state["data"]) != state["size"]:
                self.busy.release()
                self.send({"type": "error", "id": ident, "text": "録音データが不足しています"})
                return
            self.send({"type": "working", "id": ident})

            log_duration("upload", state["started"])

            def transcribe():
                started = time.monotonic()
                try:
                    pcm, peak, gain = prepare_recording(bytes(state["data"]))
                    result = self.client.transcribe(pcm).strip()
                    print(json.dumps({"event": "stt", "outcome": "ok" if result else "empty",
                                      "record_ms": state["size"] // 32, "peak": peak, "gain": gain}), flush=True)
                    packet = {"type": "audio_transcript", "id": ident, "text": result}
                except Exception as exc:
                    print(json.dumps({"event": "stt", "outcome": "error",
                                      "error": type(exc).__name__, "record_ms": state["size"] // 32}), flush=True)
                    packet = {"type": "error", "id": ident, "text": "音声認識に失敗しました"}
                finally:
                    self.busy.release()
                log_duration("transcribe", started)
                # An immediate avatar_submit can arrive as soon as the transcript is sent.
                if not self.closed.is_set():
                    self.send(packet)
            self.worker = threading.Thread(target=transcribe, daemon=True)
            self.worker.start()
            return
        if kind == "ime":
            raw = message.get("text")
            if isinstance(raw, str) and raw.isascii() and len(raw) <= 96:
                self.send({"type": "ime", "id": ident, **self.ime.convert(raw)})
            return
        if ident in self.seen:
            self.send({"type": "error", "id": ident, "text": "重複送信を止めました"})
            return
        if kind not in ("submit", "new", "agents", "avatar_open", "avatar_submit", "avatar_new", "avatar_speak", "desk"):
            return
        if kind in ("avatar_submit", "avatar_new", "avatar_speak") and "agentId" in message:
            if message["agentId"] != self.client.avatar_agent_id:
                self.send({"type": "error", "id": ident, "text": "エージェントを選び直してください"})
                return
        text = message.get("text", "")
        if kind == "avatar_speak" and (not isinstance(text, str) or not text.strip() or len(text) > 2000 or len(text.encode()) > MAX_REPLY_BYTES):
            self.send({"type": "error", "id": ident, "text": "読み上げは2000文字までです"})
            return
        if kind in ("submit", "avatar_submit") and (
            not isinstance(text, str) or not text.strip() or len(text.encode()) > MAX_TEXT
        ):
            self.send(
                {"type": "error", "id": ident, "text": "入力は空欄不可・UTF-8で2048バイトまで"}
            )
            return
        if not self.busy.acquire(blocking=False):
            self.send({"type": "error", "id": ident, "text": "処理中です。完了を待ってください"})
            return
        self.seen.append(ident)
        print(json.dumps({"event": "request", "type": kind, "id": ident}), flush=True)
        if kind in ("new", "avatar_new"):
            if kind == "avatar_new":
                self.client.avatar_session_id = None
            else:
                self.client.session_id = None
            self.send({"type": "reset", "id": ident})
            self.busy.release()
            return
        streaming = kind in ("avatar_submit", "avatar_speak") and message.get("stream") is True
        voice = streaming and self.client.avatar_tts in ("piper", "voicevox")
        self.send({"type": "working", "id": ident})
        narration = Narration(self, ident) if voice else None
        self.narration = narration

        def run():
            try:
                if streaming:
                    self.stream_turn(ident, text, kind, narration)
                    return
                if kind == "desk":
                    self.send({"type": "desk", "id": ident, "text": self.client.desk()})
                    return
                if kind == "agents":
                    from avatar import agent_choices

                    self.send({"type": "agents", "id": ident, "agents": agent_choices(self.client)})
                    return
                if kind == "avatar_open":
                    from avatar import selected_avatar

                    info = selected_avatar(self.client, animate=message.get("pet") is True,
                                           agent_id=message.get("agentId"))
                    self.pet = None
                    if message.get("agentId"):
                        info["chosen"] = True
                    rows = info.pop("pet")
                    if rows:
                        self.pet = (ident, [frame for row in rows for frame in row])
                        info["counts"] = [len(row) for row in rows]
                    previous = self.client.avatar_agent_id
                    if previous != info["agentId"]:
                        if previous:
                            self.agent_sessions[previous] = self.client.avatar_session_id
                        self.client.avatar_session_id = self.agent_sessions.pop(info["agentId"], None)
                    self.client.avatar_agent_id = info["agentId"]
                    self.client.avatar_language = info["language"]
                    self.client.avatar_stt = info["stt"]
                    self.client.avatar_tts = info["tts"]
                    self.client.avatar_speaker = info["speaker"]
                    mouth = info.pop("mouthPixels")
                    self.send({"type": "avatar_ready", "id": ident, **info})
                    if not rows or not message.get("pull"):
                        self.send({"type": "avatar_mouth", "id": ident, "pixels": mouth})
                    return
                if kind == "avatar_speak":
                    started = time.monotonic()
                    pcm = self.client.synthesize(text)
                    log_duration("synthesize", started)
                    self.transfer(ident, pcm)
                    self.send({"type": "audio_speak_done", "id": ident})
                    return
                if kind == "avatar_submit":
                    started = time.monotonic()
                    reply = self.client.chat(text, avatar=True)
                    log_duration("agent", started)
                else:
                    reply = self.client.chat(text)
                self.send({"type": "reply", "id": ident, "text": reply})
                print(
                    json.dumps(
                        {
                            "event": "reply_sent",
                            "id": ident,
                            "bytes": len(reply.encode("utf-8")),
                            "session_id": self.client.avatar_session_id if kind == "avatar_submit" else self.client.session_id,
                        }
                    ),
                    flush=True,
                )
            except Exception as exc:
                print(
                    json.dumps(
                        {"event": "request_error", "id": ident, "error": type(exc).__name__}
                    ),
                    flush=True,
                )
                # Don't expose URLs, tokens, prompts or server error bodies on the device/log.
                explanation = f"接続エラー ({type(exc).__name__})。自動再送していません"
                if kind == "avatar_open":
                    explanation = "xangi-avatarのAgent設定とPNG画像を確認してください"
                elif kind == "avatar_speak":
                    explanation = "読み上げに失敗しました。音声設定と10秒以内の長さを確認してください"
                self.send(
                    {
                        "type": "error",
                        "id": ident,
                        "text": explanation,
                    }
                )
            finally:
                self.busy.release()

        self.worker = threading.Thread(target=run, daemon=True)
        self.worker.start()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True, help="Explicit USB serial path")
    parser.add_argument("--url", default="http://127.0.0.1:18888")
    parser.add_argument("--check-startup", action="store_true", help="Log device counters for the first minute")
    parser.add_argument("--startup-agent-id", help="Restore this agent on the first avatar open only")
    args = parser.parse_args()
    client = Xangi(args.url, os.environ.get("XANGI_TAB5_TOKEN", ""))
    with serial.Serial(args.port, 115200, timeout=0.2, write_timeout=5, exclusive=True) as port:
        lock = threading.Lock()

        def send(message):
            packet = (json.dumps(message, ensure_ascii=False) + "\n").encode()
            if args.check_startup and message.get("type") in ("avatar_ready", "avatar_mouth", "pet_frame", "error"):
                print("USB", message["type"], len(packet), message.get("counts"), message.get("index"), flush=True)
            if len(packet) > MAX_FRAME:
                raise ValueError("Frame too large")
            with lock:
                # Leave time for the ESP USB driver to drain its 8 KiB ring.
                delay = {"pet_frame": 0.015, "audio_play_chunk": 0.001}.get(message.get("type"), 0.005)
                for start in range(0, len(packet), 512):
                    if start:
                        time.sleep(delay)
                    port.write(packet[start:start + 512])

        bridge = Bridge(client, send)
        check_until = time.monotonic() + 60 if args.check_startup else 0
        buffer, dropping, last_heartbeat = bytearray(), False, 0.0
        print("USB bridge running. Ctrl-C to stop. No automatic message retries.", flush=True)
        try:
            while True:
                now = time.monotonic()
                if now - last_heartbeat >= 2:
                    send(heartbeat())
                    if now < check_until:
                        send({"type": "ping"})
                    last_heartbeat = now
                # Short playback ACKs must not wait for a full 1 KiB read timeout.
                for byte in port.read(min(4096, port.in_waiting) or 1):
                    if byte == 10:
                        if not dropping:
                            try:
                                message = json.loads(buffer)
                                if (now < check_until and isinstance(message, dict)
                                        and message.get("type") == "status"):
                                    keys = ("uptime_ms", "busy", "connected", "home_loaded", "pet_frames", "pet_step", "pet_loading", "pet_ready",
                                            "face_state", "face_stage", "face_frames",
                                            "face_candidates", "face_detections", "face_rotation", "face_box_only")
                                    print(json.dumps({k: message[k] for k in keys
                                                      if type(message.get(k)) in (int, bool)}), flush=True)
                                if (args.startup_agent_id and isinstance(message, dict)
                                        and message.get("type") == "avatar_open"):
                                    message.setdefault("agentId", args.startup_agent_id)
                                    args.startup_agent_id = None
                                bridge.handle(message)
                            except (ValueError, UnicodeError):
                                pass  # Boot logs / malformed frame; next newline restores framing.
                        buffer.clear()
                        dropping = False
                    elif not dropping:
                        buffer.append(byte)
                        if len(buffer) > MAX_FRAME:
                            buffer.clear()
                            dropping = True
        finally:
            bridge.shutdown()


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
