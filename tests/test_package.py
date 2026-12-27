"""Distribution integrity must reject damaged or incomplete archives."""
import hashlib
import importlib.util
import json
import zipfile
from pathlib import Path

import pytest

spec = importlib.util.spec_from_file_location('package_firmware', Path(__file__).resolve().parents[1] / 'tools/package_firmware.py')
package = importlib.util.module_from_spec(spec)
spec.loader.exec_module(package)


def make_archive(path, tamper=False, missing=False):
    files = {name: b'license' for name in ('LICENSE', 'FLASH.md', 'licenses/font/NotoSansJP.txt',
             'licenses/esp-idf/LICENSE', 'licenses/toolchain/gcc/COPYING.RUNTIME')}
    files['firmware/app.bin'] = b'firmware'
    files['manifest.json'] = json.dumps({'flash_files': {'0x10000': 'firmware/app.bin'}}).encode()
    if missing:
        del files['licenses/font/NotoSansJP.txt']
    hashes = {name: hashlib.sha256(data).hexdigest() for name, data in files.items()}
    if tamper:
        files['firmware/app.bin'] = b'changed'
    with zipfile.ZipFile(path, 'w') as archive:
        for name, data in files.items():
            archive.writestr(name, data)
        archive.writestr('SHA256.json', json.dumps(hashes))


def test_archive_verification(tmp_path):
    path = tmp_path / 'firmware.zip'
    make_archive(path)
    package.verify_archive(path)
    make_archive(path, tamper=True)
    with pytest.raises(ValueError, match='Hash mismatch'):
        package.verify_archive(path)
    make_archive(path, missing=True)
    with pytest.raises(ValueError, match='Missing required'):
        package.verify_archive(path)


def test_nested_notices_and_embedded_copyright(tmp_path):
    nested = tmp_path / 'vendor'
    nested.mkdir()
    (nested / 'LICENCE.txt').write_text('Permission notice')
    (nested / 'source.c').write_text('/* Copyright Example; SPDX-License-Identifier: MIT */\nint value;')
    files = {}
    assert package.collect_notices(tmp_path, 'sdk', files) == 1
    assert files['licenses/sdk/vendor/LICENCE.txt'] == b'Permission notice'
    notices = package.source_notices(tmp_path)
    assert b'Copyright Example' in notices and b'int value;' not in notices


def test_microlink_source_fingerprint_detects_changes(tmp_path, monkeypatch):
    import subprocess

    root = tmp_path / 'project'
    vendor = root / 'firmware/vendor'
    for path in (vendor / 'blake2', vendor / 'microlink-patches'):
        path.mkdir(parents=True)
        (path / 'LICENSE').write_text('test license')
    dest = root / 'firmware/.deps/microlink'
    (dest / 'components').mkdir(parents=True)
    (dest / 'components/source.c').write_text('initial')
    subprocess.run(['git', 'init', '-q', str(dest)], check=True)
    subprocess.run(['git', '-C', str(dest), 'add', 'components/source.c'], check=True)
    subprocess.run(['git', '-C', str(dest), '-c', 'user.name=Test', '-c', 'user.email=test@example.invalid', 'commit', '-qm', 'fixture'], check=True)
    revision = subprocess.check_output(['git', '-C', str(dest), 'rev-parse', 'HEAD'], text=True).strip()
    setup_spec = importlib.util.spec_from_file_location('setup_microlink_test', Path(__file__).resolve().parents[1] / 'tools/setup_microlink.py')
    setup = importlib.util.module_from_spec(setup_spec)
    setup_spec.loader.exec_module(setup)
    monkeypatch.setattr(setup, 'ROOT', root)
    monkeypatch.setattr(setup, 'DEST', dest)
    monkeypatch.setattr(setup, 'REVISION', revision)
    monkeypatch.setattr(setup, 'STAMP', dest / '.tab5-prepared.json')
    setup.STAMP.write_text(json.dumps({'revision': revision, 'sha256': setup.fingerprint()}))
    assert setup.verify_prepared()
    (dest / 'components/source.c').write_text('changed')
    assert not setup.verify_prepared()


def test_fft_missing_archive_licenses_are_collected(tmp_path):
    module = package
    files = {}
    path = tmp_path / "espressif__dl_fft"
    path.mkdir()
    assert module.collect_component_notices(path, "components/fft", files) == 2
    assert any(b"MIT License" in value for value in files.values())
    assert any(b"Apache License" in value for value in files.values())
    # The exception is scoped to this dependency; others still need notices.
    assert module.collect_component_notices(tmp_path / "other", "other", {}) == 0
