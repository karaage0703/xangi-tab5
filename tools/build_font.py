"""Generate the Japanese font (Noto Sans JP, SIL OFL) with pinned converter/data."""

import hashlib
import subprocess
from pathlib import Path
from urllib.request import urlopen

from fontTools.ttLib import TTFont
from fontTools.varLib.instancer import instantiateVariableFont

ROOT = Path(__file__).resolve().parents[1]
CACHE = ROOT / "tools/font-cache"
SHA256 = "f4b373b226668ee33a6e54b02823dcd2d1209f17159f777421ae8c2275160369"
URL = "https://raw.githubusercontent.com/notofonts/noto-cjk/main/Sans/Variable/TTF/Subset/NotoSansJP-VF.ttf"


def main():
    CACHE.mkdir(parents=True, exist_ok=True)
    font = CACHE / "NotoSansJP.ttf"
    if not font.exists():
        with urlopen(URL, timeout=60) as response:
            content = response.read()
        if hashlib.sha256(content).hexdigest() != SHA256:
            raise ValueError("Upstream font changed; review before updating the pinned hash")
        font.write_bytes(content)
    if hashlib.sha256(font.read_bytes()).hexdigest() != SHA256:
        raise ValueError("Font SHA256 mismatch")
    regular = CACHE / "Tab5Japanese-Regular.ttf"
    with TTFont(font) as variable:
        instantiateVariableFont(variable, {"wght": 400}, inplace=True)
        variable.save(regular)
    # JIS X 0208 repertoire plus ASCII, kana and full-width punctuation.
    chars = set(chr(i) for i in range(0x20, 0x7F))
    for lead in range(0x21, 0x7F):
        for trail in range(0x21, 0x7F):
            try:
                chars.add((b"\x1b$B" + bytes([lead, trail]) + b"\x1b(B").decode("iso2022_jp"))
            except UnicodeDecodeError:
                pass
    chars.update(chr(i) for i in range(0xFF61, 0xFFA0))
    chars.add("�")
    symbols = CACHE / "symbols.txt"
    symbols.write_text("".join(sorted(chars)), encoding="utf-8")
    subprocess.run(
        [
            str(ROOT / "node_modules/.bin/lv_font_conv"),
            "--font",
            str(regular),
            "--symbols",
            symbols.read_text(),
            "--size",
            "24",
            "--bpp",
            "4",
            "--format",
            "lvgl",
            "--lv-font-name",
            "font_jp",
            "--no-compress",
            "-o",
            str(ROOT / "firmware/main/font_jp.c"),
        ],
        check=True,
    )
    print(f"Generated {len(chars)} glyphs: firmware/main/font_jp.c")


if __name__ == "__main__":
    main()
