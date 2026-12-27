"""Fetch pinned Mozc word data and preserve all accompanying license notices."""
import hashlib
import json
import sqlite3
from pathlib import Path
from urllib.request import urlopen

REVISION = "d766d25d253141eff71e25c593aaf753f8d91cee"
BASE = f"https://raw.githubusercontent.com/google/mozc/{REVISION}/"
ROOT = Path(__file__).resolve().parents[1] / "data"


def main():
    ROOT.mkdir(exist_ok=True)
    target = ROOT / "ime.sqlite3"
    temporary = ROOT / "ime.build.sqlite3"
    temporary.unlink(missing_ok=True)
    hashes = {}
    with sqlite3.connect(temporary) as db:
        db.execute("CREATE TABLE words (reading TEXT, word TEXT, cost INTEGER, PRIMARY KEY(reading, word))")
        for filename in ["LICENSE", "src/data/dictionary_oss/README.txt"] + [
            f"src/data/dictionary_oss/dictionary{i:02}.txt" for i in range(10)
        ]:
            with urlopen(BASE + filename, timeout=60) as response:
                data = response.read()
            hashes[filename] = hashlib.sha256(data).hexdigest()
            if not filename.split("/")[-1].startswith("dictionary"):
                (ROOT / ("MOZC_LICENSE.txt" if filename == "LICENSE" else "MOZC_DICTIONARY_LICENSE.txt")).write_bytes(data)
                continue
            rows = []
            for line in data.decode("utf-8").splitlines():
                fields = line.split("\t")
                if len(fields) < 5:
                    continue
                reading, _, _, cost, word = fields[:5]
                if len(reading) <= 96 and len(word.encode()) <= 256:
                    rows.append((reading, word, int(cost)))
            db.executemany("INSERT INTO words VALUES(?,?,?) ON CONFLICT(reading,word) DO UPDATE SET cost=min(cost,excluded.cost)", rows)
            print(filename, len(rows), flush=True)
        db.execute("CREATE INDEX candidates ON words(reading,cost)")
        print("entries", db.execute("SELECT count(*) FROM words").fetchone()[0])
    temporary.replace(target)
    (ROOT / "ime-source.json").write_text(json.dumps({"revision": REVISION, "sha256": hashes}, indent=2) + "\n")


if __name__ == "__main__":
    main()
