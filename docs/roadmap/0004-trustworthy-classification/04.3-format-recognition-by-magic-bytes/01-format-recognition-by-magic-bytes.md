# 04.3.01 — Format recognition by magic bytes

**Story:** [/docs/roadmap/0004-trustworthy-classification/04.3-format-recognition-by-magic-bytes/README.md](/docs/roadmap/0004-trustworthy-classification/04.3-format-recognition-by-magic-bytes/README.md)

## Goal

As an analyst I want known containers named (gzip, zip, xz, bzip2,
zstd, 7z, PNG, JPEG, PDF, ELF, PE, Mach-O, SQLite, …) so that high entropy
with a recognised compression header is reported as "compressed: gzip" and
not "encrypted".

## Work

- `entropy/magic.h`: a small table of (offset, byte pattern, name, category
  ∈ {Compressed, Executable, Image, Document, Database, Archive, Encrypted
  container}) with a `detect(const uint8_t* head, size_t n)` function
  operating on the first 64 bytes.
- Include a few explicitly encrypted-container signatures (e.g. OpenPGP
  packet headers, LUKS, "Salted__" from OpenSSL enc) in the
  `EncryptedContainer` category.
- Table is data-driven so additions are one line each; no external
  `libmagic` dependency.

## Success criteria

- Every signature in the table has a fixture header and is detected.
- A random 64-byte head matches nothing in 10,000 seeded trials.

## Required tests

Boost.Test, `tests/src/test_magic.cpp`; fixed seed 20261122 printed on failure. Fixtures are built in the test from the table's own pattern/offset (and a few committed real headers under `tests/fixtures/magic/`, ≤ 64 bytes each), so adding a table row automatically adds a test.

- `magic_header_compiles_standalone` — build check; `magic.h` alone, no Boost, added to `checker_public_header_has_no_boost_include`; `entropy` gains no link deps.
- `magic_table_not_empty_and_names_unique` — table non-empty; (name) unique; every entry has non-empty pattern, offset + pattern length ≤ 64, valid category.
- `magic_table_covers_required_formats` — gzip, zip, xz, bzip2, zstd, 7z, PNG, JPEG, PDF, ELF, PE, Mach-O (32/64, both endian, fat), SQLite are present.
- `magic_table_covers_encrypted_container_signatures` — OpenPGP packet header, LUKS, `Salted__` present with category `EncryptedContainer`.
- `magic_every_signature_detected_from_fixture` — for each table row, build a 64-byte head (pattern at offset, rest 0x00) → `detect` returns that name and category. (Criterion 1.)
- `magic_every_signature_detected_with_random_tail` — same with a seeded random tail, guards against tail-sensitive matching.
- `magic_detect_reports_name_and_category` — gzip head `1F 8B 08` → name `gzip`, category `Compressed`; PNG → `Image`; ELF → `Executable`; PDF → `Document`; SQLite → `Database`; zip → `Archive`.
- `magic_real_headers_detected` — committed real headers: ELF, PE, PNG, JPEG, PDF, gzip, SQLite detect correctly.
- `magic_nonzero_offset_signature` — a signature at offset > 0 (e.g. tar `ustar` at 257 is outside the 64-byte window and must **not** match; ISO/MP4 `ftyp` at 4 does) matches only at its offset, not at 0 or shifted by 1.
- `magic_random_head_matches_nothing_10000_trials` — 10,000 seeded 64-byte heads → `detect` empty every time. (Short 2-byte signatures like MZ give a 1/65536 per-trial false rate; ≈ 15 % chance of one hit in 10,000 trials, so the seeded trial set is fixed and the test pins the seed; if a hit occurs the *table* must require more bytes — see ambiguity 4 in status.md.)
- `magic_empty_input_matches_nothing` — `n == 0` (and `head == nullptr`) → empty, no crash.
- `magic_short_input_truncated_pattern` — head shorter than a signature (e.g. 2 bytes of the 4-byte PNG pattern, 3 bytes of gzip-needing-4) → empty, no read past `n` (ASan build proves it).
- `magic_input_longer_than_64_ignores_tail` — `n` = 4096 with a signature at offset 100 → empty; a signature at 0 still matches.
- `magic_null_with_nonzero_size_throws` — `detect(nullptr, 1)` throws `std::invalid_argument` (consistent with 0002/0003).
- `magic_first_match_wins_deterministically` — two overlapping signatures (ruling-dependent: e.g. zip vs. docx/jar, both `PK\x03\x04`): result is the documented, stable one on every platform; table order is the tie-break.
- `magic_partial_signature_not_a_match` — gzip `1F 8B` followed by a wrong method byte (e.g. `1F 8B 07`) → empty (if the table encodes 3 bytes), documents the specificity chosen.
- `magic_detect_is_constexpr_table_no_allocation` — counting `operator new` shows zero allocations during 10,000 `detect` calls (data-driven static table).
- `magic_detect_thread_safe_concurrent` — 4 threads × 1000 calls over distinct heads, no data race (TSan if enabled; otherwise results compare equal).
- `magic_encrypted_container_not_reported_as_compressed` — `Salted__`, LUKS and OpenPGP heads have category `EncryptedContainer`, never `Compressed`.
- `magic_name_strings_are_stable` — `to_string(category)` for all categories is non-empty and unique (used in CLI and CSV later).
- `magic_table_additions_are_one_line` — compile check: a test-local table entry via the public row type compiles and works with the same `detect`-by-table overload (if the API exposes it; otherwise this test is dropped and noted).

Manual/long: none. Feasibility: all fixtures are generated in the test; committed real headers are ≤ 64 bytes each (no licensing concern, no large blobs); the 10,000-trial test costs < 50 ms.
