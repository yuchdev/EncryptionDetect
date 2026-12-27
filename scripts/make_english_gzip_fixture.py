#!/usr/bin/env python3
"""Regenerate tests/fixtures/gzip/english.txt.gz (story 04.1).
(In a subdirectory: the 0001 fixture tests cap files directly in tests/fixtures at 64 KiB.)

Generates seeded English-like text from a small word list (Zipf-weighted sampler,
sentence/paragraph structure) and compresses it with `gzip -9 -n` (no name/mtime in the
header, so the output is byte-exact for a given gzip build). The fixture is committed;
tests never run this script.

Usage: python3 scripts/make_english_gzip_fixture.py [--text-bytes N] [--seed S] [--out PATH]
Defaults: ~5 MiB of text, seed 20261120, tests/fixtures/gzip/english.txt.gz (about 1.5 MiB).
The same sampler with a larger --text-bytes (>= 3 GiB) feeds the manual 1 GiB gzip run
(see docs/dev/threshold_manual_runs.md).
"""
import argparse
import random
import subprocess
import sys
from pathlib import Path

WORDS = """the of and to in a is that for it as was with be by on not he this are or his from at
which but have an had they you were their one all we can her has there been if more when will
would who so no out up said what about than into them could other time these two may then do
first any my now such like our over man me even most made after also did many before must
through back years where much your way well down should because each just those people how too
little state good very make world still own see men work long get here between both life being
under never day same another know while last might us great old year off come since against go
came right used take three house city number group problem fact water small place point hand
part school night story country family system program question government company money word
thought office study example reason moment river morning garden window letter mountain winter
summer village market machine library teacher doctor engine bridge forest island harbour
evening silence journey message station battery pattern network signal picture language
science history music nature energy memory season weather kitchen window travel orange
yellow silver golden quiet gentle ancient modern simple complex careful curious distant
hidden narrow shallow steady sudden bright heavy empty open close begin build carry change
choose climb create decide describe discover follow gather imagine listen measure notice
remember repeat return search settle share travel wander watch write""".split()


def build_text(nbytes: int, seed: int) -> bytes:
    rng = random.Random(seed)
    weights = [1.0 / (i + 1) ** 0.9 for i in range(len(WORDS))]
    out = []
    size = 0
    while size < nbytes:
        sentence = []
        for k in range(rng.randint(5, 22)):
            w = rng.choices(WORDS, weights)[0]
            sentence.append(w.capitalize() if k == 0 else w)
        text = " ".join(sentence) + rng.choice([".", ".", ".", "?", "!", ";"]) + " "
        if rng.random() < 0.12:
            text += "\n\n"
        out.append(text)
        size += len(text)
    return "".join(out).encode("ascii")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--text-bytes", type=int, default=5 * 1024 * 1024)
    ap.add_argument("--seed", type=int, default=20261120)
    ap.add_argument("--out", default=str(Path(__file__).resolve().parent.parent
                                         / "tests" / "fixtures" / "gzip" / "english.txt.gz"))
    args = ap.parse_args()
    data = build_text(args.text_bytes, args.seed)
    with open(args.out, "wb") as f:
        subprocess.run(["gzip", "-9", "-n", "-c"], input=data, stdout=f, check=True)
    print(f"wrote {args.out}: {Path(args.out).stat().st_size} bytes from {len(data)} text bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
