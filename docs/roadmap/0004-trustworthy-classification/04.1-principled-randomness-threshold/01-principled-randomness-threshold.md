# 04.1.01 — Principled randomness threshold

**Story:** [/docs/roadmap/0004-trustworthy-classification/04.1-principled-randomness-threshold/README.md](/docs/roadmap/0004-trustworthy-classification/04.1-principled-randomness-threshold/README.md)

## Goal

As a maintainer I want the epsilon used to decide "close enough to
8.0" derived from sample size by formula rather than a hand-tuned table.

## Work

- Replace `estimated_epsilon` with the expected finite-sample bias of the
  plug-in entropy estimator for 256 symbols (Miller–Madow correction):
  `bias(N) ≈ 255 / (2 · N · ln 2)` bits, multiplied by a safety factor
  (default 4) to cover the variance.
- Keep the old table reachable via a `LegacyThreshold` policy for comparison
  during one release.

## Success criteria

- For N in {1 KiB, 1 MiB, 64 MiB, 1 GiB} of OS-provided random bytes the
  classifier reports `Encrypted` in at least 99 of 100 trials.
- For the same N of gzip-compressed English text it reports `Encrypted` in
  at most 1 of 100 trials.

## Required tests

Boost.Test, `tests/src/test_threshold.cpp`; fixed seed 20261120 printed via `BOOST_TEST_CONTEXT` on failure. Deterministic tests feed an *entropy value* straight into `ShannonEncryptionChecker::information_entropy_estimation(entropy, size)` so they need no random data. Reference biases `255/(2·N·ln2)`: 1 KiB 0.1796, 1 MiB 1.754e-4, 64 MiB 2.74e-6, 1 GiB 1.71e-7 bits; default threshold = 4 × bias.

Formula and boundaries (deterministic):
- `threshold_matches_miller_madow_formula` — threshold(N) equals `4·255/(2·N·ln2)` within 1e-12 relative for N in {1 KiB, 1 MiB, 64 MiB, 1 GiB}.
- `threshold_safety_factor_scales_linearly` — factor 1, 4, 8 give thresholds in ratio 1:4:8.
- `threshold_strictly_decreasing_in_n` — threshold(N) > threshold(2N) for N = 1 … 2^34 (sampled doubling).
- `threshold_is_continuous_across_old_table_breakpoints` — no jump larger than 2x between N = 1 MiB−1 and 1 MiB, 64 MiB−1 and 64 MiB, 512 MiB−1 and 512 MiB (the old table jumped 10x).
- `encrypted_just_inside_threshold` — N in {1 KiB, 1 MiB, 64 MiB, 1 GiB}: entropy `8 − 0.99·threshold` → `Encrypted`.
- `not_encrypted_just_outside_threshold` — same N, entropy `8 − 1.01·threshold` → not `Encrypted` (`Binary` when > 6.0).
- `exactly_eight_is_encrypted_for_all_sizes` — entropy 8.0 → `Encrypted` for N = 1, 256, 1 KiB, 1 GiB.
- `tiny_sample_threshold_is_clamped` — N = 1, 2, 16: threshold is finite, > 0 and the verdict logic does not mark `Encrypted` unless the entropy criterion holds (N = 1 gives entropy 0.0 → `Plain`, never `Encrypted`). Pins the clamp/"N too small" rule (ruling needed).
- `zero_size_does_not_divide_by_zero` — N = 0 yields no NaN/inf threshold and no crash (`Unknown` or `Plain`, whichever the ruling picks; today's `Plain` for entropy 0.0 is the default).
- `threshold_handles_size_t_max_without_overflow` — N = `SIZE_MAX` gives a finite non-negative threshold.
- `nan_entropy_is_never_encrypted` — NaN or −1.0 (kernel error value) is not classified `Encrypted` and does not assert in Release.

Legacy policy:
- `legacy_threshold_reproduces_old_table` — `LegacyThreshold` yields 0.001 / 0.0001 / 0.00001 / 0.000001 for N = 1 MiB−1, 1 MiB, 64 MiB, 512 MiB (the exact current `estimated_epsilon` values) and the `Encrypted` verdict equals the pre-change verdict for 1000 seeded (entropy, N) pairs.
- `default_policy_is_principled_not_legacy` — default-constructed checker uses the Miller–Madow policy (1 MiB, entropy `8 − 5e-4` is `Encrypted` by default, not by legacy).
- `legacy_policy_selectable_at_runtime_only_via_documented_api` — the policy switch is reachable through the public API and a plain build gives no deprecation warning for it; the old `estimated_epsilon` symbol (private) no longer appears in the public header.
- `legacy_threshold_marked_for_removal` — compile probe: using the legacy policy compiles; the header documents removal after one release (`[[deprecated]]` per ruling).
- `binary_threshold_unchanged_at_six` — entropy 6.0 → `Plain`, 6.0 + 1e-9 → `Binary` (this story does not touch the 6.0 cut).

Statistical trials (scaled; see feasibility):
- `random_1kib_reports_encrypted_99_of_100` — 100 seeded `mt19937` buffers of 1 KiB; entropy → verdict; `Encrypted` in ≥ 99. (The legacy table fails ~100/100 here because plug-in bias is 0.18 bits ≫ 0.001: this is the regression the story fixes.)
- `random_1mib_reports_encrypted_99_of_100` — 100 seeded 1 MiB buffers; ≥ 99 `Encrypted`.
- `random_64mib_reports_encrypted_scaled` — 3 seeded 64 MiB buffers (CTest label `long`, excluded from the default run); 3/3 `Encrypted`.
- `gzip_window_entropy_not_encrypted_1mib_scaled` — 100 windows of 1 MiB cut from the committed gzip fixture body (see below); entropy-only threshold check, ≤ 1 `Encrypted`. Records the measured entropy range in the test context. **Risk:** gzip output at ≥ 1 MiB may sit within 7e-4 of 8.0, so the entropy-only check can fail; if the measurement shows this, the 04.1 gzip criterion is only satisfiable via 04.2/04.3 (magic/statistics) and must be asserted in 04.4/04.5 (ruling needed).
- `gzip_window_entropy_not_encrypted_1kib_scaled` — 100 windows of 1 KiB from the fixture body, ≤ 1 `Encrypted`. Expected to fail by entropy alone (gzip 1 KiB entropy ≈ random 1 KiB); see ambiguity 1 in status.md.

Manual / long documented runs (not in default ctest; commands in `docs/dev/`):
- `manual_random_1gib_100_trials` — 100 × `head -c 1G /dev/urandom`; record the `Encrypted` count (≥ 99). Time ≈ 100 × 1 GiB scans ≈ 1–2 h; also 64 MiB × 100 (≈ 10 min) with `ctest -L long`.
- `manual_gzip_1gib` — `gzip -9` of a ≥ 3 GiB generated English-like text (word-list sampler, seeded), ≥ 10 trials with distinct seeds; record the `Encrypted` count (≤ 1 per 100 pro rata).

Feasibility notes:
- 100 trials × 1 GiB = 100 GiB of I/O and RNG: impractical in ctest. Automated variant: 100 trials at 1 KiB and 1 MiB (~100 MiB total, ~1 s), 3 at 64 MiB (long label), 1 GiB manual only. Seeded `mt19937` replaces OS entropy in ctest (reproducible; statistically equivalent for this check); the manual run uses `/dev/urandom` as the criterion states.
- "gzip-compressed English text of N bytes" means compressed size N, so a 1 GiB gzip needs ≈ 3 GiB of text. Not in ctest.
- gzip fixtures, no new deps, ranked: (1) **committed fixture** — one ≈ 512 KiB `tests/fixtures/english.txt.gz` produced once by `scripts/` documented with `gzip -9 -n` (byte-exact on every platform, no runtime dependency; trials are random-offset windows of the deflate body, header skipped); (2) optional `find_package(ZLIB QUIET)` for extra on-the-fly compression, tests `skip` with a printed reason when absent, never a link dependency of `entropy`; (3) a vendored deflate encoder is *not* recommended for this story — a tiny fixed-Huffman or stored-block encoder gives output whose entropy is unrepresentative of real gzip (stored blocks are not high entropy at all), so it would test the wrong thing.
