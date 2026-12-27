import json

import pytest

from network_setup import exchange, validate


def test_validate_network_settings():
    validate("ssid", "password", "tskey-auth-example", "100.64.1.2", 18767)
    for ssid, password, key, ip, port in [
        ("", "password", "key", "100.64.1.2", 1),
        ("ssid", "short", "key", "100.64.1.2", 1),
        ("ssid", "password", "", "100.64.1.2", 1),
        ("ssid", "password", "key", "192.168.1.2", 1),
        ("ssid", "password", "key", "100.64.1.2", 0),
    ]:
        with pytest.raises(ValueError):
            validate(ssid, password, key, ip, port)


def test_exchange_ignores_boot_log_and_waits_for_response():
    class Port:
        def __init__(self):
            self.received = [b'boot log\n{"type":"ready"}\n', b'{"type":"network_setup","saved":true}\n']
            self.sent = None
        def write(self, data):
            self.sent = json.loads(data)
        def read(self, count):
            return self.received.pop(0)
    port = Port()
    request = {"type": "network_setup", "ssid": "家庭"}
    assert exchange(port, request)["saved"] is True
    assert port.sent == request
