"""Exercise the real CLI and pyserial using an OS pseudo-terminal."""

import json
import os
import pty
import select
import subprocess
import sys
import time
from pathlib import Path

import pytest


@pytest.mark.skipif(sys.platform != "linux", reason="Linux pseudo-terminal integration")
def test_cli_usb_frame_to_http_and_back(api):
    client, calls, _ = api
    master, slave = pty.openpty()
    root = Path(__file__).resolve().parents[1]
    process = subprocess.Popen(
        [
            sys.executable,
            str(root / "host/bridge.py"),
            "--port",
            os.ttyname(slave),
            "--url",
            client.base_url,
        ],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        env={**os.environ, "XANGI_TAB5_TOKEN": "secret"},
    )
    buffer = bytearray()

    def wait_for(kind):
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            if select.select([master], [], [], 0.1)[0]:
                buffer.extend(os.read(master, 65536))
            while b"\n" in buffer:
                line, _, rest = buffer.partition(b"\n")
                buffer[:] = rest
                try:
                    packet = json.loads(line)
                except ValueError:
                    continue
                if packet.get("type") == kind:
                    return packet
        raise AssertionError(f"No {kind} frame; process={process.poll()}")

    try:
        wait_for("ready")
        # Broken/oversized input is drained through the next newline.
        os.write(master, b"not json\n")
        os.write(
            master, json.dumps({"type": "submit", "id": "usb-1", "text": "hello"}).encode() + b"\n"
        )
        assert wait_for("working")["id"] == "usb-1"
        assert wait_for("reply") == {"type": "reply", "id": "usb-1", "text": "こんにちは"}
        assert calls[1][1]["appSessionId"] == "tab5-own-session"
        os.write(master, b'{"type":"new","id":"usb-2"}\n')
        assert wait_for("reset")["id"] == "usb-2"
    finally:
        process.terminate()
        process.communicate(timeout=5)
        os.close(master)
        os.close(slave)
