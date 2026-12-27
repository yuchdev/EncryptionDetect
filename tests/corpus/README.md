# Labelled corpus (story 04.5)

About 40 small files (each <= 256 KiB) with the class a human would give them. `tests/src/test_corpus.cpp`
classifies every file listed in `corpus.csv` (`path,expected_class`), prints a confusion matrix and asserts
the accuracy floors. Everything here is committed; the corpus is *measuring* the classifier, it must never be
tuned to flatter it.

Floors (status.md ruling 9): overall accuracy >= 95 %, recall >= 0.80 per class, zero compressed files
classified `Encrypted`.

## Reproducibility

- Generator: `python3 scripts/make_corpus.py` (manual maintainer step; tests never run it).
- Base seed **20261124**. Random fixtures use `std::mt19937` raw 32-bit words, byte = `word & 0xFF` (no
  `uniform_int_distribution`, so the bytes are the same on GCC/Clang/MSVC). File *k* uses seed 20261124 + k
  (offsets in `scripts/make_corpus.py` `GENERATED_RANDOM` and `kGenerated` in the test; keep them in sync).
  The test re-generates these files in C++ and compares them with the committed bytes.
- `encrypted/enc_random_*` and `enc_salted_*` are **seeded PRNG output, not real ciphertext** (the salted ones
  start with the 8 bytes `Salted__`). The corpus tests the statistical signature, not cryptographic strength.
- `encrypted/enc_openssl_aes256ctr.bin` is one real `openssl enc -aes-256-ctr -pbkdf2 -iter 1000
  -S 0102030405060708 -pass pass:throwaway-published-key-not-a-secret` output (40000 plaintext bytes from the
  excerpt; with an explicit `-S` salt openssl writes no `Salted__` header, so this file has no signature and is
  classified from byte statistics alone). The key is a throwaway published here on purpose; it protects nothing.
- Compressed files are committed binaries: `gzip -9 -n`, `xz -9 -T1`, `bzip2 -9`, `zstd -19 --no-check`,
  and Python `zipfile` (fixed timestamp, deflate level 9). Their SHA-256 is recorded below; the test fails on
  any difference (accidental regeneration or `git autocrlf`/binary damage). Mark them binary in
  `.gitattributes` if your checkout converts line endings.

## Sources and licences

| file | source | licence |
|---|---|---|
| `text/declaration_excerpt.txt` | United States Declaration of Independence (1776), excerpt | public domain |
| other `text/*`, `compressed/*` | derived from the excerpt or from seeded word lists made by the script | CC0 / generated |
| `structured/s_*.bin` (elf, pe, png, jpeg, pdf, sqlite) | the 64-byte real headers in `tests/fixtures/magic/` (headers only, no code or content) padded with zeros to 4 KiB | header bytes are format signatures, no copyrightable content |

No keys, certificates, tokens or personal data are in the corpus (the test scans for PEM markers).

## Known limits (deliberately not in the corpus)

Headerless compressed data (raw deflate, an `.lz4` frame without magic, compressed regions inside a container)
carries no signature and is statistically random at small sizes, so the classifier reports it `Encrypted`.
That is a documented limit of byte statistics, not something the corpus hides: no such file is labelled
`Compressed` here because the label would only encode a known failure. Real-world files are measured by hand
(`manual_corpus_on_real_world_files` in status.md).

## Adding a corpus file

1. Put the file under `tests/corpus/<class>/` (<= 256 KiB; no secrets, no private data; compatible licence).
2. If it should be reproducible, add it to `scripts/make_corpus.py` (and `kGenerated` in the test for seeded
   random files) and re-run the script; for externally produced binaries the hash table below is updated
   by the script.
3. Add a row `path,expected_class` to `corpus.csv` (class = what a human would call the file, one of `empty`,
   `text`, `structured`, `compressed`, `encrypted`, `random`, `unknown`). Keep 36-44 rows or update the
   bounds in `test_corpus.cpp` with a status.md note. Unlisted files fail `corpus_has_no_unlisted_files`.
4. Run the tests and read the confusion matrix. Do not change the label to make a miss go away.

## Recorded hashes

<!-- BEGIN HASHES -->
| path | sha256 |
|---|---|
| compressed/c_excerpt_gzip.gz | 835f19069e153642971058c70d13c0912b21469bae46048a8f81b2f4777744cc |
| compressed/c_excerpt_xz.xz | bd5839b875c379b99b02b991f26c15a3286f9a6f9d29cc4168856b4167659b89 |
| compressed/c_excerpt_zip.zip | b897d57942335dae4609367546a1d3bfc113d523dcdea6e1891526d7a2d50ef1 |
| compressed/c_excerpt_zstd.zst | 2995f05b83140c19eae5873b5caa1861ed2eb9325244a7af52044010bf82ddaf |
| compressed/c_table_gzip.gz | 05c5340227b3ce553330528eeef732ad93ca217fe2aefe83ca7eacf5a23e416f |
| compressed/c_words_bz2.bz2 | e1d183e32c7f02fc3ebfd76617e434338a8b8ad5a49d322d42162f8ce6acd5f3 |
| compressed/c_words_gzip.gz | 5f7d13111f1030f2aa8600717c074504b8a789e2e119f4c7e7019fdd0d28f7df |
| compressed/c_words_xz.xz | 7518d5def621ccfd6563d9605c350bc0774523081b6b29aa29439f457ebfc748 |
| compressed/c_words_zip.zip | 70d65ea6a4db7280792e332dcac4457bc226f663f5f5b5216ba6dd5a08899cdc |
| compressed/c_words_zstd.zst | c345362bf772ed22802ab9e744deffd1fd1220af5e7ad48ea4f7bf5fca32856f |
| encrypted/enc_openssl_aes256ctr.bin | ed0f8f7a09b46de01b99db85cdb6c09f5b445507b204397b0960547d4be41601 |

Tool versions used: gzip: gzip 1.12; xz: xz (XZ Utils) 5.4.5; bzip2: bzip2, a block-sorting file compressor.  Version 1.0.8, 13-Jul-2019.; zstd: *** Zstandard CLI (64-bit) v1.5.5, by Yann Collet ***; openssl: OpenSSL 3.0.13 30 Jan 2024 (Library: OpenSSL 3.0.13 30 Jan 2024); python: 3.12.3
<!-- END HASHES -->
