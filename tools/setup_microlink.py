"""Prepare the pinned MicroLink source and substitute its BLAKE2s implementation."""
import hashlib
import json
import shutil
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEST = ROOT / "firmware/.deps/microlink"
REVISION = "216da3300f0493b0860247d43f7af5ce29df63a5"
REPOSITORY = "https://github.com/CamM2325/microlink.git"
STAMP = DEST / ".tab5-prepared.json"


def fingerprint():
    digest = hashlib.sha256()
    roots = [DEST / "components", ROOT / "firmware/vendor/blake2", ROOT / "firmware/vendor/microlink-patches"]
    for root in roots:
        for path in sorted(root.rglob("*")):
            if path.is_file():
                name = str(path.relative_to(root)).encode()
                content = path.read_bytes()
                digest.update(len(name).to_bytes(4, "big"))
                digest.update(name)
                digest.update(len(content).to_bytes(8, "big"))
                digest.update(content)
    return digest.hexdigest()


def verify_prepared():
    try:
        actual = subprocess.check_output(["git", "-C", str(DEST), "rev-parse", "HEAD"], text=True).strip()
        stamp = json.loads(STAMP.read_text())
    except (OSError, ValueError, subprocess.CalledProcessError):
        return False
    return actual == REVISION and stamp == {"revision": REVISION, "sha256": fingerprint()}


def main():
    if DEST.exists():
        if verify_prepared():
            print(f"MicroLink {REVISION} already prepared and verified")
            return
        raise SystemExit(f"{DEST} differs from the prepared copy; move it aside before preparing again")
    DEST.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(["git", "clone", "--no-checkout", REPOSITORY, str(DEST)], check=True)
    subprocess.run(["git", "-C", str(DEST), "checkout", "--detach", REVISION], check=True)
    actual = subprocess.check_output(["git", "-C", str(DEST), "rev-parse", "HEAD"], text=True).strip()
    if actual != REVISION:
        raise RuntimeError("Unexpected MicroLink revision")
    patches = ROOT / "firmware/vendor/microlink-patches"
    for patch in sorted(patches.glob("*.patch")):
        subprocess.run(["git", "-C", str(DEST), "apply", "--ignore-space-change",
                        "--ignore-whitespace", "--check", str(patch)], check=True)
        subprocess.run(["git", "-C", str(DEST), "apply", "--ignore-space-change",
                        "--ignore-whitespace", str(patch)], check=True)
    component = DEST / "components/microlink"
    core = component / "src/microlink.c"
    source = core.read_text()
    hooks = """    /* Route cJSON to PSRAM */
    cJSON_Hooks hooks = {
        .malloc_fn = cjson_psram_malloc,
        .free_fn = free
    };
    cJSON_InitHooks(&hooks);
"""
    if source.count(hooks) != 1:
        raise RuntimeError("Unexpected MicroLink cJSON initialization")
    core.write_text(source.replace(hooks, "    /* Leave process-wide cJSON hooks unchanged for the Tab5 UI. */\n"))
    crypto = component / "components/wireguard_lwip/src/crypto/refc"
    vendor = ROOT / "firmware/vendor/blake2"
    for path in vendor.iterdir():
        if path.is_file():
            shutil.copy2(path, crypto / path.name)
    # The original RFC-derived source is deliberately excluded from the build and replacement tree.
    (crypto / "blake2s.c").unlink()
    cmake = component / "components/wireguard_lwip/CMakeLists.txt"
    text = cmake.read_text()
    before = '"src/crypto/refc/blake2s.c"'
    if text.count(before) != 1:
        raise RuntimeError("Unexpected MicroLink build configuration")
    cmake.write_text(text.replace(before, '"src/crypto/refc/blake2s_reference.c"\n        "src/crypto/refc/blake2s_compat.c"'))
    shutil.copy2(DEST / "LICENSE", component / "LICENSE")
    shutil.copy2(DEST / "x25519-license.txt", component / "x25519-license.txt")
    STAMP.write_text(json.dumps({"revision": REVISION, "sha256": fingerprint()}) + "\n")
    print(f"MicroLink {REVISION} prepared")


if __name__ == "__main__":
    main()
