"""Bridge a single named Tailnet device to xangi over its Tailscale connection."""

import argparse
import ipaddress
import json
import os
import select
import socket
import subprocess
import threading
import time

from bridge import MAX_FRAME, Bridge, Xangi, heartbeat


def validate_tailnet(status, local, peer):
    network = ipaddress.ip_network("100.64.0.0/10")
    local_ip, peer_ip = ipaddress.ip_address(local), ipaddress.ip_address(peer)
    if local_ip.version != 4 or peer_ip.version != 4 or local_ip not in network or peer_ip not in network:
        raise ValueError("Use Tailscale IPv4 addresses")
    if local not in status.get("Self", {}).get("TailscaleIPs", []):
        raise ValueError("Listen address is not this host's Tailscale address")
    peers = status.get("Peer", {})
    if not isinstance(peers, dict) or not any(peer in p.get("TailscaleIPs", []) for p in peers.values()):
        raise ValueError("Device is not a registered Tailnet peer")
    if local == peer:
        raise ValueError("Device must be a different peer")


def serve_connection(sock, client):
    lock = threading.Lock()

    def send(message):
        packet = (json.dumps(message, ensure_ascii=False) + "\n").encode()
        if len(packet) > MAX_FRAME:
            raise ValueError("Frame too large")
        with lock:
            sock.sendall(packet)

    bridge = Bridge(client, send)
    try:
        return run_connection(sock, bridge, send)
    finally:
        bridge.shutdown()


def run_connection(sock, bridge, send):
    buffer, dropping, last_heartbeat = bytearray(), False, 0.0
    while True:
        now = time.monotonic()
        if now - last_heartbeat >= 2:
            send(heartbeat())
            last_heartbeat = now
        readable, _, _ = select.select([sock], [], [], 0.2)
        if not readable:
            continue
        data = sock.recv(4096)
        if not data:
            return
        for byte in data:
            if byte == 10:
                if not dropping:
                    try:
                        bridge.handle(json.loads(buffer))
                    except (ValueError, UnicodeError):
                        pass
                buffer.clear()
                dropping = False
            elif not dropping:
                buffer.append(byte)
                if len(buffer) > MAX_FRAME:
                    buffer.clear()
                    dropping = True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--listen-ip", required=True, help="This PC's Tailscale IPv4 address")
    parser.add_argument("--device-ip", required=True, help="Allowed Tab5 Tailscale IPv4 address")
    parser.add_argument("--port", type=int, default=18767)
    parser.add_argument("--url", default="http://127.0.0.1:18888")
    args = parser.parse_args()
    if not 1 <= args.port <= 65535:
        parser.error("port must be between 1 and 65535")
    status = json.loads(subprocess.run(["tailscale", "status", "--json"], check=True,
                                       capture_output=True, timeout=10).stdout)
    validate_tailnet(status, args.listen_ip, args.device_ip)
    # Validate the URL before opening a listener. Each connection has an isolated
    # session so a disconnected, still-running request cannot race a new device.
    Xangi(args.url, os.environ.get("XANGI_TAB5_TOKEN", ""))
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as listener:
        listener.bind((args.listen_ip, args.port))
        listener.listen(2)
        print("Tailnet bridge ready for configured device", flush=True)
        while True:
            conn, address = listener.accept()
            with conn:
                if address[0] != args.device_ip:
                    continue
                conn.settimeout(5)
                try:
                    serve_connection(conn, Xangi(args.url, os.environ.get("XANGI_TAB5_TOKEN", "")))
                except (OSError, ValueError):
                    print("Device disconnected; no messages were retried", flush=True)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
