"""Configure Tab5 networking via an explicitly selected USB serial port."""

import argparse
import getpass
import ipaddress
import json
import time

import serial


def validate(ssid, password, auth_key, server_ip, port):
    network = ipaddress.ip_network("100.64.0.0/10")
    address = ipaddress.ip_address(server_ip)
    if address.version != 4 or address not in network:
        raise ValueError("接続先はTailscale IPv4アドレスを指定してください")
    if not 1 <= len(ssid.encode()) <= 32 or "\0" in ssid:
        raise ValueError("SSIDはUTF-8で1〜32バイトです")
    length = len(password.encode())
    if length and not 8 <= length <= 63 or "\0" in password:
        raise ValueError("パスワードは空欄またはUTF-8で8〜63バイトです")
    if not 1 <= len(auth_key.encode()) <= 255 or "\0" in auth_key:
        raise ValueError("Tailscale認証キーを入力してください")
    if not 1 <= port <= 65535:
        raise ValueError("ポート番号は1〜65535です")


def exchange(port, request, timeout=10):
    payload = (json.dumps(request, ensure_ascii=False) + "\n").encode()
    port.write(payload)
    deadline = time.monotonic() + timeout
    pending = bytearray()
    while time.monotonic() < deadline:
        pending.extend(port.read(512))
        if len(pending) > 65536:
            raise RuntimeError("端末の応答が大きすぎます")
        while b"\n" in pending:
            line, _, rest = pending.partition(b"\n")
            pending[:] = rest
            try:
                result = json.loads(line)
            except (ValueError, UnicodeError):
                continue
            if isinstance(result, dict) and result.get("type") == request["type"]:
                return result
    raise TimeoutError("端末から応答がありません")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True, help="Tab5のUSBシリアルポート")
    parser.add_argument("--status", action="store_true", help="Wi-Fi・Tailnetの状態を確認")
    parser.add_argument("--server-ip", help="ブリッジPCのTailscale IPv4")
    parser.add_argument("--server-port", type=int, default=18767)
    args = parser.parse_args()
    if args.status:
        request = {"type": "network_status"}
    else:
        if not args.server_ip:
            parser.error("初回設定には--server-ipが必要です")
        ssid = input("Wi-Fi SSID: ")
        password = getpass.getpass("Wi-Fiパスワード（非表示）: ")
        auth_key = getpass.getpass("Tailscale認証キー（非表示）: ")
        validate(ssid, password, auth_key, args.server_ip, args.server_port)
        request = {"type": "network_setup", "ssid": ssid, "password": password,
                   "auth_key": auth_key, "server_ip": args.server_ip, "port": args.server_port}
    with serial.Serial(args.port, 115200, timeout=0.2, write_timeout=5, exclusive=True) as port:
        result = exchange(port, request)
    if args.status:
        print(json.dumps(result, ensure_ascii=False))
    elif result.get("saved") is True:
        print("設定を保存しました。反映にはTab5を再起動してください。")
    else:
        raise RuntimeError("設定を保存できませんでした")


if __name__ == "__main__":
    main()
