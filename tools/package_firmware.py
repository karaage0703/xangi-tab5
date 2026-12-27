"""Package built firmware with notices, source metadata, flash instructions and hashes."""
import argparse
import hashlib
import importlib.util
import io
import json
import re
import subprocess
import tarfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
NOTICE_PREFIXES = ('license', 'licence', 'copying', 'notice', 'copyright')


def collect_notices(root, prefix, files):
    found = 0
    for path in sorted(root.rglob('*')):
        if '.git' in path.parts or not path.is_file():
            continue
        if path.name.lower().startswith(NOTICE_PREFIXES) or path.name.lower().endswith('-license.txt'):
            files[f'licenses/{prefix}/{path.relative_to(root).as_posix()}'] = path.read_bytes()
            found += 1
    return found


def collect_component_notices(path, prefix, files):
    count = collect_notices(path, prefix, files)
    # dl_fft 0.8.0's registry archive omits license texts. Retain the MIT
    # license from its declared upstream revision and Apache-2.0 for ASM.
    if path.name == 'espressif__dl_fft' and not count:
        count = collect_notices(ROOT / 'firmware/vendor/dl_fft', prefix, files)
    return count


def source_notices(root):
    """Retain embedded copyright/license headers as well as separate license files."""
    notices = []
    for path in sorted(root.rglob('*')):
        if path.suffix not in ('.c', '.h', '.cpp', '.hpp', '.S') or not path.is_file():
            continue
        text = path.read_text(errors='replace')
        blocks = re.findall(r'/\*.*?\*/|(?m:^\s*//[^\n]*(?:\n\s*//[^\n]*)*)', text, re.S)
        selected = [block for block in blocks if re.search(r'copyright|SPDX-License', block, re.I)]
        if selected:
            notices.append(path.relative_to(root).as_posix() + '\n' + '\n'.join(selected))
    return '\n\n'.join(notices).encode()


def verify_archive(path):
    with zipfile.ZipFile(path) as archive:
        hashes = json.loads(archive.read('SHA256.json'))
        if set(archive.namelist()) != set(hashes) | {'SHA256.json'}:
            raise ValueError('Archive contents differ from hash inventory')
        for name, expected in hashes.items():
            if Path(name).is_absolute() or '..' in Path(name).parts:
                raise ValueError('Unsafe archive path')
            if hashlib.sha256(archive.read(name)).hexdigest() != expected:
                raise ValueError(f'Hash mismatch: {name}')
        required = {'LICENSE', 'FLASH.md', 'manifest.json', 'licenses/font/NotoSansJP.txt',
                    'licenses/esp-idf/LICENSE', 'licenses/toolchain/gcc/COPYING.RUNTIME'}
        if not required <= set(hashes):
            raise ValueError('Missing required license or metadata')
        manifest = json.loads(archive.read('manifest.json'))
        if 'microlink' in manifest.get('components', []):
            required_micro = {'sources/microlink.tar.gz', 'licenses/microlink-patches/LICENSE',
                              'licenses/components/microlink/LICENSE',
                              'licenses/components/wireguard_lwip/LICENSE',
                              'licenses/components/wireguard_lwip/src/crypto/refc/LICENSE',
                              'licenses/components/wireguard_lwip/src/crypto/refc/x25519-license.txt'}
            if not required_micro <= set(hashes):
                raise ValueError('Missing MicroLink source or licenses')
        for name in manifest['flash_files'].values():
            if not archive.read(name):
                raise ValueError('Empty firmware')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build-dir', type=Path, default=ROOT / 'firmware/build')
    parser.add_argument('--output', type=Path, default=ROOT / 'dist/xangi-tab5-firmware.zip')
    args = parser.parse_args()
    build = args.build_dir.resolve()
    project = json.loads((build / 'project_description.json').read_text())
    flash = json.loads((build / 'flasher_args.json').read_text())
    idf = Path(project['idf_path'])
    files = {'LICENSE': (ROOT / 'LICENSE').read_bytes(),
             'licenses/font/NotoSansJP.txt': (ROOT / 'firmware/main/FONT_LICENSE.txt').read_bytes(),
             'dependencies.lock': (ROOT / 'firmware/dependencies.lock').read_bytes()}
    binaries = {}
    for offset, name in flash['flash_files'].items():
        path = (build / name).resolve()
        if not path.is_relative_to(build):
            raise ValueError('Flash input outside build directory')
        data = path.read_bytes()
        if not data or b'/home/' in data:
            raise ValueError('Empty firmware or private build path in firmware')
        binaries[offset] = 'firmware/' + name
        files[binaries[offset]] = data
    # All selected build components, with nested notices kept at their original relative paths.
    components = []
    for component in project['build_component_paths']:
        path = Path(component)
        if path == ROOT / 'firmware/main':
            continue
        prefix = 'esp-idf/components/' + path.relative_to(idf / 'components').as_posix() if path.is_relative_to(idf / 'components') else 'components/' + path.name
        count = collect_component_notices(path, prefix, files)
        embedded = source_notices(path)
        if embedded:
            files[f'licenses/{prefix}/SOURCE-NOTICES.txt'] = embedded
        if not path.is_relative_to(idf) and not count:
            raise ValueError(f'Missing component license: {path.name}')
        components.append(path.name)
    files['licenses/esp-idf/LICENSE'] = (idf / 'LICENSE').read_bytes()
    toolchain = Path(project['c_compiler']).resolve().parents[1] / 'share/licenses'
    for name in ('gcc', 'newlib', 'picolibc'):
        collect_notices(toolchain / name, 'toolchain/' + name, files)
    revision = subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=ROOT, text=True).strip()
    dirty = bool(subprocess.check_output(['git', 'status', '--porcelain'], cwd=ROOT, text=True).strip())
    if dirty:
        raise ValueError('Commit the source before creating a distributable firmware archive')
    version = subprocess.check_output(['git', 'describe', '--always', '--tags'], cwd=ROOT, text=True).strip()
    if project['project_version'] != version:
        raise ValueError('Build version differs from clean source; run idf.py reconfigure build')
    tracked = subprocess.check_output(['git', 'ls-files', 'firmware'], cwd=ROOT, text=True).splitlines()
    binary_time = (build / project['app_bin']).stat().st_mtime
    if any((ROOT / name).stat().st_mtime > binary_time for name in tracked):
        raise ValueError('Firmware sources are newer than the binary; rebuild first')
    files['source.tar.gz'] = subprocess.check_output(['git', 'archive', '--format=tar.gz', 'HEAD'], cwd=ROOT)
    micro = ROOT / 'firmware/.deps/microlink'
    if 'microlink' in components:
        if not (micro / 'components/microlink/LICENSE').is_file():
            raise ValueError('Missing MicroLink source or license')
        spec = importlib.util.spec_from_file_location('setup_microlink', ROOT / 'tools/setup_microlink.py')
        setup = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(setup)
        if not setup.verify_prepared():
            raise ValueError('MicroLink source differs from the prepared version')
        archive_data = io.BytesIO()
        with tarfile.open(fileobj=archive_data, mode='w:gz') as archive:
            archive.add(micro / 'components', arcname='microlink/components')
            archive.add(micro / 'LICENSE', arcname='microlink/LICENSE')
        files['sources/microlink.tar.gz'] = archive_data.getvalue()
        files['licenses/microlink-patches/LICENSE'] = (ROOT / 'firmware/vendor/microlink-patches/LICENSE').read_bytes()
    manifest = {'project': 'xangi-tab5', 'source_commit': revision, 'working_tree_dirty': dirty,
                'target': project['target'], 'idf_version': project['git_revision'],
                'components': components, 'flash_files': binaries, 'flash_settings': flash['flash_settings']}
    files['manifest.json'] = (json.dumps(manifest, indent=2) + '\n').encode()
    pairs = ' '.join(f'{offset} {name}' for offset, name in binaries.items())
    settings = flash['flash_settings']
    files['FLASH.md'] = f'''# xangi-tab5 ファームウェア

対象: M5Stack Tab5 / ESP32-P4 / 16MB Flash / 32MB PSRAM。
既存ファームをバックアップし、PCのUSBブリッジやシリアルモニターを停止してから書き込みます。
ZIPを展開したディレクトリでPORTを実際のTab5のポートに置き換えて実行してください。

```sh
uv run --with esptool==5.6.0 python -m esptool --chip esp32p4 --port PORT write-flash --flash-mode {settings['flash_mode']} --flash-size {settings['flash_size']} --flash-freq {settings['flash_freq']} {pairs}
```

書き込み後は同じソース版のhost/bridge.pyを起動します。使い方はソースのdocs/usage.mdを参照してください。
このZIPにはPythonブリッジ、日本語変換辞書、端末バックアップ、認証情報を含めません。

本体はMITです。第三者の許諾文・著作権表示はlicenses/に原文で収録しています。
Espressif製品での利用を条件とするコードを含むため、このファームはTab5向けとして配布します。
GCCのランタイム例外、newlibの許諾、フォントのOFLも保持しています。
ビルドに選択されたコンポーネントの許諾文を収録しており、未使用機能の記載も含む場合があります。
manifest.jsonでソース版とビルド構成、SHA256.jsonで全ファイルを照合できます。
'''.encode()
    files['SHA256.json'] = (json.dumps({name: hashlib.sha256(data).hexdigest() for name, data in sorted(files.items())}, indent=2) + '\n').encode()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    temporary = args.output.with_suffix('.tmp.zip')
    with zipfile.ZipFile(temporary, 'w', zipfile.ZIP_DEFLATED) as archive:
        for name, data in sorted(files.items()):
            archive.writestr(name, data)
    verify_archive(temporary)
    temporary.replace(args.output)
    print(f'Verified {args.output.name}: {len(files)} files, {len(components)} components')


if __name__ == '__main__':
    main()
