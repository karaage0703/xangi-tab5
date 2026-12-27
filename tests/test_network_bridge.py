import socket
import threading

import pytest

from network_bridge import serve_connection, validate_tailnet


def test_tailnet_peer_validation():
    status = {"Self": {"TailscaleIPs": ["100.64.0.1"]},
              "Peer": {"key": {"TailscaleIPs": ["100.64.0.2"]}}}
    validate_tailnet(status, "100.64.0.1", "100.64.0.2")
    for local, peer in [("127.0.0.1", "100.64.0.2"), ("100.64.0.1", "100.64.0.3"),
                        ("100.64.0.1", "100.64.0.1")]:
        with pytest.raises(ValueError):
            validate_tailnet(status, local, peer)


def test_tcp_heartbeat_and_ime():
    left, right = socket.socketpair()
    class Client:
        session_id = None
    worker = threading.Thread(target=serve_connection, args=(left, Client()), daemon=True)
    worker.start()
    try:
        right.settimeout(3)
        stream = right.makefile("rb")
        assert b'"type": "ready"' in stream.readline()
        right.sendall(b'{"type":"ime","id":"1","text":"nihongo"}\n')
        assert b'"type": "ime"' in stream.readline()
    finally:
        right.close()
        stream.close()
        worker.join(3)
        left.close()
    assert not worker.is_alive()
