# 04.5.01 — Labelled corpus and accuracy test

**Story:** [/docs/roadmap/0004-trustworthy-classification/04.5-labelled-corpus-and-accuracy-test/README.md](/docs/roadmap/0004-trustworthy-classification/04.5-labelled-corpus-and-accuracy-test/README.md)

## Goal

As a maintainer I want a small labelled corpus so classification
changes are measured, not guessed.

## Work

- `tests/corpus/` with ~40 files under 256 KiB each, generated at configure
  time where possible (text from a committed public-domain excerpt;
  compressed variants produced by the test itself using a vendored tiny
  deflate implementation or by shelling out only when available; random from
  a seeded PRNG; a few committed real headers for ELF/PE/PNG/JPEG/PDF).
- `corpus.csv` with `path,expected_class`.
- Test iterates the corpus, prints a confusion matrix, and asserts the
  accuracy floor.

## Success criteria

- Accuracy ≥ 95 %; confusion matrix printed in CI logs.

## Required tests

Boost.Test, `tests/src/test_corpus.cpp`; corpus root passed as a compile definition (`ENTROPY_TEST_CORPUS_DIR`) and generated into the build tree at configure time; fixed seed 20261124 printed on failure. Depends on 04.4.

Corpus integrity:
- `corpus_csv_parses_and_has_about_forty_rows` — `corpus.csv` has header `path,expected_class`, 36–44 rows, no blank lines, no duplicate paths.
- `corpus_csv_paths_exist_and_are_under_256_kib` — every listed file exists and is ≤ 262,144 bytes.
- `corpus_csv_classes_are_valid_dataclass_names` — each `expected_class` parses to a `DataClass`; `Empty`, `Text`, `Structured`, `Compressed`, `Encrypted` are each represented ≥ 3 times (`Random`, `Unknown` not asserted).
- `corpus_has_no_unlisted_files` — every file in `tests/corpus/` is listed (no orphans that silently dodge the metric).
- `corpus_generation_is_deterministic` — generating twice with the same seed gives byte-identical files (hash compared); seeds recorded in `corpus.csv` comments or a sidecar file.
- `corpus_generation_independent_of_platform_rng` — random fixtures use a self-contained PRNG (`std::mt19937` with `std::uniform_int_distribution` is **not** portable across standard libraries; use raw `mt19937` words masked to bytes), so a given seed produces the same bytes on GCC/Clang/MSVC.
- `corpus_text_fixture_is_committed_public_domain_excerpt` — text source file exists and is listed with its licence in `tests/corpus/README.md` (existence check only).
- `corpus_real_headers_present` — committed ELF, PE, PNG, JPEG, PDF headers (≤ 4 KiB each; header + zero or low-entropy padding) exist and are labelled `Structured`.
- `corpus_no_file_contains_secret_material` — a scan for a short deny-list of PEM/`BEGIN PRIVATE KEY` strings finds nothing (PII/secrets rule).

Accuracy:
- `corpus_accuracy_at_least_95_percent` — classify each file (read via `file_scanner` + `StatisticsAccumulator` + 64-byte head → `Magic`) and assert `correct / total ≥ 0.95`.
- `corpus_confusion_matrix_printed` — the matrix (rows expected, columns predicted, per-class precision/recall) is written to `std::cout` in a stable format and to a file in the build tree; test asserts the row sums equal the per-class counts.
- `corpus_misclassified_files_listed` — each misclassified path, expected, predicted and evidence string is printed (so CI log diagnoses a failure without a rebuild).
- `corpus_per_class_recall_floor` — no class has recall < 0.80 (a single 100 %-wrong class cannot hide behind the aggregate); floor value per ruling.
- `corpus_accuracy_floor_is_a_named_constant` — the 0.95 constant lives in one place, and the test fails if it is lowered without a status.md entry (comment-level guard; implemented as a `static_assert`-like constant compared with a documented value).
- `corpus_encrypted_samples_are_not_called_compressed` — all `Encrypted`-labelled files classify as `Encrypted` or `Random` specifically (the product's key claim), reported separately from the aggregate.
- `corpus_compressed_samples_are_not_called_encrypted` — all gzip/zip/xz-labelled files are never `Encrypted` (the false-positive the milestone exists to remove); zero tolerance.
- `corpus_classification_is_chunking_independent` — classifying the same file via whole-buffer and via 4 KiB chunks gives the same `Verdict::data_class` for all files.
- `corpus_runtime_under_five_seconds` — whole corpus (≤ 40 × 256 KiB ≈ 10 MiB) classifies in < 5 s Release (generous bound; sanitized builds skip).

Fixtures that need compressors (feasibility):
- Options, no new dependencies in `entropy`: (a) **committed pre-built fixtures** — gzip/zip/xz/bz2/zstd files each ≤ 256 KiB, produced once by a documented script under `scripts/` using the system tools, committed as binary; deterministic, works on every CI, ~1.2 MiB repo growth, regeneration is a manual maintainer step; (b) a vendored tiny deflate encoder — only yields deflate/fixed-Huffman or stored output and not xz/bzip2/zstd, entropy not representative (see 04.1); (c) optional zlib via `find_package(ZLIB QUIET)` — covers gzip/zip only, skipped when absent, so CI results would differ by machine.
- Recommendation: (a) for all compressed classes, with `scripts/make_corpus_compressed.sh` documenting exact commands (`gzip -9 -n`, `xz -9 -T1`, `zstd -19 --no-check`...) and tool versions in `tests/corpus/README.md`; (b)/(c) rejected for the corpus.
- `corpus_compressed_fixtures_match_recorded_hashes` — SHA-256 of each committed binary compared with the table in `corpus/README.md` (detects accidental regeneration/`git autocrlf` damage; the hash is computed with a small test-local SHA-256, no new dependency; if too heavy, use size + FNV-1a).
- `corpus_encrypted_fixtures_are_generated_not_real_ciphertext` — encrypted-labelled files are *seeded PRNG output with a `Salted__` or no header*, not real ciphertext (documented limitation: the corpus tests the statistical signature, not cryptographic strength). One committed AES-256-CTR sample produced by `openssl enc` with a **throwaway published key in the README** is allowed, ≤ 64 KiB.

Manual: `manual_corpus_on_real_world_files` — run the CLI over `/usr/bin`, `/usr/share`, a photo directory; record the confusion list informally in status.md. Not asserted.
