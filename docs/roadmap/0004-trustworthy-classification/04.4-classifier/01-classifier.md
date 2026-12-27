# 04.4.01 — Classifier

**Story:** [/docs/roadmap/0004-trustworthy-classification/04.4-classifier/README.md](/docs/roadmap/0004-trustworthy-classification/04.4-classifier/README.md)

## Goal

As a user I want a single verdict with a confidence and the
evidence behind it, replacing the three-way `Plain/Binary/Encrypted` enum.

## Work

- `entropy/classifier.h`:
  ```cpp
  enum class DataClass { Empty, Text, Structured, Compressed, Encrypted,
                         Random, Unknown };
  struct Verdict {
      DataClass data_class;
      double confidence;            // 0..1
      std::optional<Magic> format;  // from 04.3
      Statistics stats;             // from 04.2
      std::vector<std::string> evidence;  // human-readable reasons
  };
  Verdict classify(const Statistics&, std::optional<Magic>);
  ```
- Decision rules (documented in the header, in order):
  1. `sample_size == 0` → `Empty`.
  2. Magic says compressed/executable/image/… → that category, confidence
     by whether the statistics agree (e.g. gzip body should be near 8).
  3. Entropy ≥ 8 − threshold(N), chi-square p in (0.001, 0.999),
     |serial corr| < 0.05 → `Encrypted` (or `Random` if the caller marks the
     source as a generator rather than a file).
  4. Entropy ≥ 7.5 but any statistical test fails → `Compressed`.
  5. Entropy ≤ 5.5 and ≥ 90 % of bytes printable ASCII → `Text`.
  6. Otherwise `Structured`.
- `Encrypted` vs `Random` is the caller's hint, not a statistical result;
  document this honestly.
- Keep `ShannonEncryptionChecker::information_entropy_estimation` as a
  deprecated adapter mapping `Verdict` back to the old enum.

## Success criteria

- Corpus test (04.5) reaches at least 95 % accuracy on the labelled fixtures.
- Each verdict carries at least one evidence string.

## Required tests

Boost.Test, `tests/src/test_classifier.cpp`; fixed seed 20261123 printed on failure. Synthetic `Statistics` structs drive the rules deterministically (no data), plus a few end-to-end cases that build `Statistics` from real buffers via `StatisticsAccumulator`. Depends on 04.1–04.3 (threshold, `Statistics`, `Magic`).

Header / shape:
- `classifier_header_compiles_standalone` — build check; no Boost; added to `checker_public_header_has_no_boost_include`; `entropy` gains no link deps.
- `dataclass_enumerators_are_the_documented_set` — `Empty, Text, Structured, Compressed, Encrypted, Random, Unknown` (plus any ruling-approved addition) exist; `to_string` is non-empty and unique for each.
- `verdict_carries_input_stats_and_format` — `Verdict::stats` equals the input `Statistics` bit-for-bit; `format` equals the input magic.
- `verdict_confidence_in_unit_interval` — 10,000 seeded random `Statistics` (including NaN/inf fields): `0 ≤ confidence ≤ 1` and not NaN.
- `every_verdict_has_at_least_one_evidence_string` — all rule paths (1–6, fallthrough, Unknown) and 1000 random inputs: `evidence` non-empty, no empty strings. (Criterion 2.)
- `evidence_contains_no_file_content_or_path` — evidence strings consist only of rule names and numbers (no bytes from the input; PII rule): the test feeds a buffer of ASCII "SECRET" and greps evidence.
- `classify_is_pure_and_deterministic` — same input twice gives equal `Verdict`; no static state (call order permuted).

Rule 1 (Empty):
- `classify_empty_sample_is_empty` — `sample_size == 0` → `Empty`, even if a magic is supplied.
- `classify_empty_confidence_is_one` — confidence 1.0 (a zero-byte file is certainly empty); evidence mentions size 0.

Rule 2 (magic):
- `classify_gzip_magic_with_near_uniform_stats_is_compressed_high_confidence` — magic gzip, entropy 7.9998, chi-square p 0.5 → `Compressed`, confidence ≥ 0.9.
- `classify_gzip_magic_with_text_stats_is_compressed_low_confidence` — magic gzip but entropy 4.0 (stats disagree) → still category per ruling, confidence strictly lower than the agreeing case, evidence names the disagreement.
- `classify_executable_magic_maps_to_structured` — ELF/PE/Mach-O → `Structured` (mapping per ruling) with format retained.
- `classify_image_document_database_archive_map_per_table` — one test per category using the ruling's mapping table (default: Image/Document/Database → `Structured` unless high-entropy → `Compressed`; `Archive` → `Compressed`).
- `classify_encrypted_container_magic_is_encrypted` — LUKS / `Salted__` / OpenPGP with high-entropy stats → `Encrypted`; evidence cites the signature, not only statistics.
- `classify_encrypted_container_magic_with_low_entropy_stats_confidence_drops` — LUKS magic, entropy 3.0 (header only) → documented class, confidence lowered.
- `classify_magic_precedes_statistics` — random-looking statistics with PNG magic → `Compressed`/image category, not `Encrypted`.

Rule 3 (Encrypted / Random):
- `classify_uniform_stats_no_magic_is_encrypted` — entropy `8 − 0.1·threshold`, p = 0.5, r = 0.001 → `Encrypted`.
- `classify_random_hint_returns_random_instead_of_encrypted` — same stats with the caller's `source = Generator` hint (API per ruling) → `Random`; without the hint → `Encrypted`. Hint must not change any other class.
- `classify_encrypted_requires_entropy_threshold` — entropy `8 − 1.01·threshold`, other stats perfect → not `Encrypted`.
- `classify_encrypted_chi_square_bounds_exclusive` — p exactly 0.001 and exactly 0.999 are **not** `Encrypted`; 0.0011 and 0.9989 are.
- `classify_encrypted_serial_correlation_bound_exclusive` — |r| = 0.05 not `Encrypted`; 0.0499 is; sign symmetric (−0.0499).
- `classify_encrypted_one_failing_test_flips_to_compressed` — for each of the 3 conditions failed in turn with entropy ≥ 7.5 → `Compressed` (rule 4).
- `classify_nan_statistics_is_unknown` — any NaN field → `Unknown` (never `Encrypted`), evidence says "invalid statistics".

Rule 4 (Compressed):
- `classify_high_entropy_failing_chi_square_is_compressed` — entropy 7.9, p = 1e-6 → `Compressed`.
- `classify_entropy_boundary_seven_point_five` — 7.5 → `Compressed` candidate, 7.4999 → not rule 4.

Rule 5 / 6 (Text / Structured):
- `classify_ascii_text_is_text` — `plain_text.txt` through the real accumulator → `Text`.
- `classify_text_requires_printable_fraction` — entropy 5.0 with printable fraction 0.89 → `Structured`, 0.90 → `Text` (needs printable-fraction input; the signature `classify(Statistics, optional<Magic>)` carries none — ambiguity 6 in status.md).
- `classify_text_entropy_boundary_five_point_five` — 5.5 passes, 5.5001 fails rule 5.
- `classify_binary_mid_entropy_is_structured` — entropy 6.5, p tiny, no magic → `Structured`.
- `classify_low_entropy_non_printable_is_structured` — all-zero buffer of 1 KiB → `Structured` (or `Unknown`; default `Structured` with low-entropy evidence).
- `classify_entropy_between_5_5_and_7_5_is_structured` — gap region has a deterministic outcome.

Small-sample behaviour:
- `classify_tiny_sample_has_low_confidence` — N = 16 bytes random → confidence ≤ 0.5 and evidence mentions small sample; never a confident `Encrypted`.
- `classify_one_kib_random_is_encrypted` — real 1 KiB seeded random buffer → `Encrypted` (the headline fix from 04.1).

Deprecated adapter:
- `legacy_adapter_maps_verdict_to_old_enum` — `Encrypted`/`Random` → `Encrypted`; `Compressed` → `Binary`; `Structured` → `Binary` if entropy > 6.0 else `Plain`; `Text` → `Plain`; `Empty` → `Plain`; `Unknown` → `Unknown` (default mapping, ruling needed).
- `legacy_adapter_is_deprecated_attribute` — compile probe in `tests/compile/`: calling `information_entropy_estimation` warns/errors under `-Werror=deprecated-declarations` (extend `check_deprecated_probes_fail.cmake`), while `checker_not_deprecated.cpp` still compiles for non-deprecated members.
- `legacy_adapter_agrees_with_old_behaviour_on_old_fixtures` — for the 0001 fixtures (plain text, repeated bytes, random buffer) the adapter returns the same enum as before (existing `test_deprecated_api` cases keep passing unchanged).
- `legacy_adapter_get_information_description_unchanged` — description strings for the 4 enum values unchanged.

Corpus linkage:
- `classifier_accuracy_on_corpus_at_least_95_percent` — lives in 04.5; here only a smoke test: 5 hand-picked fixtures (zeros, text, random, gzip window, ELF header) classify as expected.

Manual: none. Feasibility: rule tests are deterministic and instant; 10,000 random `Statistics` is < 10 ms.
