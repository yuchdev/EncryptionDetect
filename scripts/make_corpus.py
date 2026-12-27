#!/usr/bin/env python3
"""Regenerate the labelled corpus under tests/corpus/ (story 04.5).

All corpus files are committed; tests never run this script. It is a manual maintainer step
(needed only to add or change corpus files). Run from anywhere:

    python3 scripts/make_corpus.py

What it writes (see tests/corpus/README.md and tests/corpus/corpus.csv):
  * empty/        zero-byte files
  * text/         slices/variants of the committed public-domain excerpt
                  text/declaration_excerpt.txt (NOT generated: it is the committed source) plus seeded text
  * structured/   real 64-byte headers (copied from tests/fixtures/magic) padded with zeros to 4 KiB,
                  zero fill, and two synthetic binary tables
  * compressed/   output of the system tools gzip -9 -n, xz -9 -T1, bzip2 -9, zstd -19 (and Python zipfile
                  with a fixed timestamp for zip) over seeded text and a binary table
  * encrypted/    seeded random output (raw mt19937 words masked to bytes, optionally with a `Salted__`
                  prefix) plus ONE real `openssl enc` sample with a throwaway published key

Random bytes: std::mt19937 (init_genrand seeding) reimplemented here; a byte is `word & 0xFF`. The C++ test
(tests/src/test_corpus.cpp) re-implements the same generator and compares it with the committed files, so
the bytes are portable across standard libraries (no uniform_int_distribution).

It also rewrites the hash table and tool versions in tests/corpus/README.md between the markers
`<!-- BEGIN HASHES -->` / `<!-- END HASHES -->`. corpus.csv is maintained by hand.
Keep GENERATED_RANDOM below in sync with kGenerated in tests/src/test_corpus.cpp.
"""
import hashlib
import random
import subprocess
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CORPUS = ROOT / "tests" / "corpus"
MAGIC = ROOT / "tests" / "fixtures" / "magic"
BASE_SEED = 20261124

# (relative path, seed offset from BASE_SEED, size, salted_prefix)
GENERATED_RANDOM = [
    ("encrypted/enc_random_4k.bin", 1, 4096, False),
    ("encrypted/enc_random_16k.bin", 2, 16384, False),
    ("encrypted/enc_random_64k.bin", 3, 65536, False),
    ("encrypted/enc_random_200k.bin", 4, 200000, False),
    ("encrypted/enc_salted_8k.bin", 5, 8192, True),
    ("encrypted/enc_salted_32k.bin", 6, 32768, True),
    ("encrypted/enc_salted_100k.bin", 7, 100000, True),
]

OPENSSL_PASS = "throwaway-published-key-not-a-secret"
OPENSSL_SALT = "0102030405060708"
OPENSSL_PATH = "encrypted/enc_openssl_aes256ctr.bin"


def mt19937_words(seed, count):
    """std::mt19937 with the standard single-seed initialisation."""
    mt = [0] * 624
    mt[0] = seed & 0xFFFFFFFF
    for i in range(1, 624):
        mt[i] = (1812433253 * (mt[i - 1] ^ (mt[i - 1] >> 30)) + i) & 0xFFFFFFFF
    idx = 624
    out = []
    for _ in range(count):
        if idx >= 624:
            for k in range(624):
                y = (mt[k] & 0x80000000) | (mt[(k + 1) % 624] & 0x7FFFFFFF)
                mt[k] = mt[(k + 397) % 624] ^ (y >> 1) ^ (0x9908B0DF if y & 1 else 0)
            idx = 0
        y = mt[idx]
        idx += 1
        y ^= y >> 11
        y ^= (y << 7) & 0x9D2C5680
        y ^= (y << 15) & 0xEFC60000
        y ^= y >> 18
        out.append(y & 0xFFFFFFFF)
    return out


def random_bytes(seed, size, salted):
    data = bytes(w & 0xFF for w in mt19937_words(seed, size))
    if salted:
        data = b"Salted__" + data[8:]
    return data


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
science history music nature energy memory season weather kitchen travel orange yellow
silver golden quiet gentle ancient modern simple complex careful curious distant hidden
narrow shallow steady sudden bright heavy empty open close begin build carry change choose
climb create decide describe discover follow gather imagine listen measure notice remember
repeat return search settle share wander watch write""".split()


def words_text(nbytes, seed):
    rng = random.Random(seed)
    weights = [1.0 / (i + 1) ** 0.9 for i in range(len(WORDS))]
    out, size = [], 0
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
    return "".join(out).encode("ascii")[:nbytes]


def counters_table(nbytes):
    out = bytearray()
    i = 0
    while len(out) < nbytes:
        out += (i * 3).to_bytes(4, "little")
        i += 1
    return bytes(out[:nbytes])


def records_table(nbytes):
    out = bytearray()
    i = 0
    while len(out) < nbytes:
        rec = i.to_bytes(4, "little") + (i % 7).to_bytes(2, "little") + b"\x01\x00"
        rec += (b"rec%d" % i).ljust(24, b"\x00")
        out += rec
        i += 1
    return bytes(out[:nbytes])


def tool(cmd, data):
    return subprocess.run(cmd, input=data, stdout=subprocess.PIPE, check=True).stdout


def zip_bytes(name, data):
    import io
    buf = io.BytesIO()
    info = zipfile.ZipInfo(name, date_time=(2026, 1, 1, 0, 0, 0))
    info.compress_type = zipfile.ZIP_DEFLATED
    info.external_attr = 0o644 << 16
    with zipfile.ZipFile(buf, "w") as z:
        z.writestr(info, data, compress_type=zipfile.ZIP_DEFLATED, compresslevel=9)
    return buf.getvalue()


def version(cmd):
    out = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True).stdout
    return out.strip().splitlines()[0]


def main():
    files = {}
    excerpt = (CORPUS / "text" / "declaration_excerpt.txt").read_bytes()
    assert excerpt, "missing committed excerpt"

    # empty
    for n in ("empty/empty.bin", "empty/empty.txt", "empty/empty.dat"):
        files[n] = b""

    # text
    files["text/excerpt_head_1k.txt"] = excerpt[:1024]
    files["text/excerpt_mid_2k.txt"] = excerpt[1000:3048]
    files["text/excerpt_upper.txt"] = excerpt.upper()
    files["text/excerpt_crlf.txt"] = excerpt.replace(b"\n", b"\r\n")
    files["text/excerpt_tiled_64k.txt"] = (excerpt * 17)[:65536]
    files["text/words_100k.txt"] = words_text(100000, BASE_SEED + 20)
    rng = random.Random(BASE_SEED + 21)
    files["text/numbers.csv"] = ("id,value,label\n" + "".join(
        "%d,%d.%02d,item%d\n" % (i, rng.randint(0, 999), rng.randint(0, 99), rng.randint(0, 50))
        for i in range(1500))).encode("ascii")
    files["text/sample_code.c"] = "".join(
        "static int f%d(int x)\n{\n    if (x > %d) {\n        return x * %d + %d;\n    }\n    return x - %d;\n}\n\n"
        % (i, i * 3, i + 2, i, i % 5) for i in range(150)).encode("ascii")
    files["text/excerpt_lowercase.txt"] = excerpt.lower()

    # structured
    for name in ("elf", "pe", "png", "jpeg", "pdf", "sqlite"):
        head = (MAGIC / (name + ".bin")).read_bytes()
        assert len(head) == 64
        files["structured/s_%s.bin" % name] = head + bytes(4096 - 64)
    files["structured/s_zeros_16k.bin"] = bytes(16384)
    files["structured/s_counters_16k.bin"] = counters_table(16384)
    files["structured/s_records_64k.bin"] = records_table(65536)

    # compressed
    src_words = words_text(300000, BASE_SEED + 30)
    src_bin = counters_table(250000)
    files["compressed/c_words_gzip.gz"] = tool(["gzip", "-9", "-n", "-c"], src_words)
    files["compressed/c_words_xz.xz"] = tool(["xz", "-9", "-T1", "-c"], src_words)
    files["compressed/c_words_bz2.bz2"] = tool(["bzip2", "-9", "-c"], src_words)
    files["compressed/c_words_zstd.zst"] = tool(["zstd", "-19", "--no-check", "-q", "-c"], src_words)
    files["compressed/c_words_zip.zip"] = zip_bytes("words.txt", src_words)
    files["compressed/c_excerpt_gzip.gz"] = tool(["gzip", "-9", "-n", "-c"], excerpt)
    files["compressed/c_excerpt_xz.xz"] = tool(["xz", "-9", "-T1", "-c"], excerpt)
    files["compressed/c_excerpt_zstd.zst"] = tool(["zstd", "-19", "--no-check", "-q", "-c"], excerpt)
    files["compressed/c_table_gzip.gz"] = tool(["gzip", "-9", "-n", "-c"], src_bin)
    files["compressed/c_excerpt_zip.zip"] = zip_bytes("excerpt.txt", excerpt)

    # encrypted (seeded random output, NOT real ciphertext)
    for path, off, size, salted in GENERATED_RANDOM:
        files[path] = random_bytes(BASE_SEED + off, size, salted)
    # one real openssl sample (<= 64 KiB), throwaway published key, fixed salt => deterministic
    plain = (excerpt * 12)[:40000]
    files[OPENSSL_PATH] = tool(["openssl", "enc", "-aes-256-ctr", "-pbkdf2", "-iter", "1000", "-S", OPENSSL_SALT,
                                "-pass", "pass:" + OPENSSL_PASS], plain)

    for rel, data in files.items():
        assert len(data) <= 262144, rel
        p = CORPUS / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)

    # README hash table (binary fixtures that are produced by external tools)
    hashed = sorted(k for k in files if k.startswith("compressed/") or k == OPENSSL_PATH)
    rows = ["| path | sha256 |", "|---|---|"]
    rows += ["| %s | %s |" % (k, hashlib.sha256(files[k]).hexdigest()) for k in hashed]
    tools = ["gzip: " + version(["gzip", "--version"]), "xz: " + version(["xz", "--version"]),
             "bzip2: " + version(["bzip2", "--version"]), "zstd: " + version(["zstd", "--version"]),
             "openssl: " + version(["openssl", "version"]), "python: " + sys.version.split()[0]]
    block = "\n".join(rows) + "\n\nTool versions used: " + "; ".join(tools) + "\n"
    readme = CORPUS / "README.md"
    text = readme.read_text()
    b, e = "<!-- BEGIN HASHES -->", "<!-- END HASHES -->"
    i, j = text.index(b) + len(b), text.index(e)
    readme.write_text(text[:i] + "\n" + block + text[j:])
    print("wrote %d files" % len(files))
    return 0


if __name__ == "__main__":
    sys.exit(main())
