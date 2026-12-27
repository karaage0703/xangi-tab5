"""Local romaji input and word candidates; no network or chat requests."""
import sqlite3
from pathlib import Path

ROWS = {
    "": "あいうえお", "k": "かきくけこ", "g": "がぎぐげご",
    "s": "さしすせそ", "z": "ざじずぜぞ", "t": "たちつてと",
    "d": "だぢづでど", "n": "なにぬねの", "h": "はひふへほ",
    "b": "ばびぶべぼ", "p": "ぱぴぷぺぽ", "m": "まみむめも",
    "r": "らりるれろ", "x": "ぁぃぅぇぉ", "l": "ぁぃぅぇぉ",
}
ROMAJI = {prefix + vowel: kana for prefix, row in ROWS.items()
          for vowel, kana in zip("aiueo", row)}
ROMAJI.update(dict(shi="し", chi="ち", tsu="つ", fu="ふ", ji="じ",
                   ya="や", yu="ゆ", yo="よ", wa="わ", wo="を", wi="うぃ", we="うぇ",
                   xtsu="っ", ltsu="っ", xtu="っ", ltu="っ", vu="ゔ"))
for prefix, kana in {"ky": "き", "gy": "ぎ", "sy": "し", "sh": "し", "zy": "じ",
                     "j": "じ", "jy": "じ", "ty": "ち", "ch": "ち", "cy": "ち",
                     "dy": "ぢ", "ny": "に", "hy": "ひ", "by": "び", "py": "ぴ",
                     "my": "み", "ry": "り"}.items():
    for vowel, small in zip("auo", "ゃゅょ"):
        ROMAJI[prefix + vowel] = kana + small
for prefix in ("x", "l"):
    for vowel, kana in zip("auo", "ゃゅょ"):
        ROMAJI[prefix + "y" + vowel] = kana
for prefix, kana in {"f": "ふ", "v": "ゔ", "th": "て", "dh": "で"}.items():
    for vowel, small in zip("aiueo", "ぁぃぅぇぉ"):
        ROMAJI.setdefault(prefix + vowel, kana + small)
ROMAJI.update(she="しぇ", che="ちぇ", je="じぇ")
PUNCT = {",": "、", ".": "。", "-": "ー", "[": "「", "]": "」"}


def to_kana(raw, final=False):
    text, out = raw.lower(), []
    while text:
        if text.startswith("n'"):
            out.append("ん")
            text = text[2:]
            continue
        if text[0] == "n":
            if len(text) == 1:
                out.append("ん" if final else "n")
                break
            if text[1] == "n":
                out.append("ん")
                text = text[1:] if len(text) > 2 and text[2] in "aiueoy" else text[2:]
                continue
            if text[1] not in "aiueoy":
                out.append("ん")
                text = text[1:]
                continue
        if len(text) > 1 and text[0] == text[1] and text[0] in "bcdfghjklmpqrstvwxyz":
            out.append("っ")
            text = text[1:]
            continue
        match = next((text[:n] for n in (4, 3, 2, 1) if text[:n] in ROMAJI), None)
        if match:
            out.append(ROMAJI[match])
            text = text[len(match):]
        elif not final and any(key.startswith(text) for key in ROMAJI):
            out.append(text)
            break
        else:
            out.append(PUNCT.get(text[0], text[0]))
            text = text[1:]
    return "".join(out)


class JapaneseInput:
    def __init__(self, path=None):
        path = Path(path or Path(__file__).resolve().parents[1] / "data/ime.sqlite3")
        self.db = sqlite3.connect(path.resolve().as_uri() + "?mode=ro", uri=True) if path.is_file() else None

    def convert(self, raw):
        kana = to_kana(raw, final=True)
        words = []
        if self.db:
            words = [row[0] for row in self.db.execute(
                "SELECT word FROM words WHERE reading=? ORDER BY cost, word LIMIT 12", (kana,))]
        katakana = "".join(chr(ord(c) + 0x60) if "ぁ" <= c <= "ゖ" else c for c in kana)
        candidates = list(dict.fromkeys([*words, kana, katakana]))[:16]
        return {"kana": to_kana(raw), "reading": kana, "candidates": candidates, "dictionary": self.db is not None}
