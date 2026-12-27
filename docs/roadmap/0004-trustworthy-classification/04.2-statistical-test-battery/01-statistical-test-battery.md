# 04.2.01 — Statistical test battery

**Story:** [/docs/roadmap/0004-trustworthy-classification/04.2-statistical-test-battery/README.md](/docs/roadmap/0004-trustworthy-classification/04.2-statistical-test-battery/README.md)

## Goal

As an analyst I want the tests popularised by the `ent` utility —
chi-square, arithmetic mean, serial correlation, and optionally Monte Carlo
π — computed in the same pass as the histogram.

## Work

- New header `entropy/statistics.h`:
  ```cpp
  struct Statistics {
      double entropy;              // bits/byte
      double chi_square;           // vs uniform, 255 d.o.f.
      double chi_square_p_value;   // probability a uniform source exceeds it
      double arithmetic_mean;      // 127.5 for uniform
      double serial_correlation;   // ~0 for random
      std::optional<double> monte_carlo_pi; // only if enabled
      uint64_t sample_size;
  };
  class StatisticsAccumulator {  // same update()/merge() shape as ByteHistogram
      void update(const uint8_t*, size_t);
      Statistics finish() const;
  };
  ```
- Chi-square and mean derive from the histogram at `finish()`; serial
  correlation needs the previous byte carried across `update` calls; Monte
  Carlo π needs a 6-byte carry buffer. All are O(1) extra state per
  accumulator.
- Chi-square p-value via the regularised upper incomplete gamma function
  implemented locally (no Boost.Math in the library).
- `merge` is **not** supported for serial correlation across arbitrary
  splits; document that parallel scans (0005) partition by file, not within a
  file.

## Success criteria

- On 1 MiB of OS random bytes: chi-square p-value in (0.01, 0.99) in at least
  95 of 100 trials; |serial correlation| < 0.01; mean within 127.5 ± 0.5.
- On 1 MiB of gzip output: chi-square p-value below 0.001.
- On 1 MiB of ASCII text: serial correlation above 0.1.

## Required tests

Boost.Test, `tests/src/test_statistics.cpp`; fixed seed 20261121 printed on failure. Reference values for known inputs are computed by hand/Python and committed as constants (tolerance 1e-9 unless noted).

Struct and accumulator shape:
- `statistics_header_compiles_standalone` — build check; `statistics.h` included alone, no Boost, added to `checker_public_header_has_no_boost_include`.
- `statistics_default_accumulator_finish_is_empty_safe` — `finish()` with no updates: `sample_size == 0`, no NaN/inf in any field (zeros or documented sentinel), `monte_carlo_pi` empty, no throw.
- `statistics_sample_size_counts_bytes` — after updates of 3, 0 and 1000 bytes, `sample_size == 1003`.
- `statistics_update_null_with_zero_size_is_noop` — `update(nullptr, 0)` accepted; `update(nullptr, 1)` throws `std::invalid_argument` (same rule as `block_entropy`).
- `statistics_entropy_matches_byte_histogram` — `Statistics::entropy` equals `ByteHistogram::entropy()` bit-for-bit for 10 seeded buffers (same pass, same number).
- `statistics_chunking_invariance` — one `update` vs. splits at 1, 2, 7, 4096 byte chunks and at every position for a 64-byte buffer: every field equal (serial correlation exactly, others within 1e-12).

Chi-square, mean, p-value:
- `chi_square_uniform_exact_zero` — 256 copies of every byte value: chi-square 0.0, p-value 1.0 (or ≥ 1 − 1e-12), mean 127.5.
- `chi_square_single_value_is_maximal` — N bytes all `0x41`: chi-square = `255·N`, p-value < 1e-300 or exactly 0.0 (no NaN, no negative).
- `chi_square_known_two_value_buffer` — 100 × 0x00 + 100 × 0xFF: chi-square = `256·Σc²/N − N` = 25,400 exactly; p-value ≈ 0 (< 1e-300, no NaN).
- `chi_square_small_sample_flagged_or_finite` — N = 1: finite chi-square (= `255`), p-value in [0, 1]; whether it is flagged "unreliable below ~5·256 samples" per ruling (default: documented only).
- `arithmetic_mean_known_values` — `{0, 255}` → 127.5; all-zero → 0.0; all-255 → 255.0; 1..N ramp → exact.
- `arithmetic_mean_large_n_no_overflow` — 2^32 + 5 bytes of 0xFF from a repeated-block feed (a fake 256 MiB buffer fed 17 times, sampled) keeps mean 255 within 1e-9 (accumulator is 64-bit / long double).
- `p_value_regularised_gamma_reference_points` — local `Q(a, x)` against reference values: (a = 127.5, x = 255) ≈ 0.4806…, (a = 127.5, x = 150) ≈ 0.07, (a = 127.5, x = 400) ≈ 1e-27 etc. (constants from scipy, 1e-6 relative).
- `p_value_monotone_non_increasing_in_chi_square` — 1000 seeded chi-square values: p never increases.
- `p_value_bounds_and_extremes` — chi-square 0 → 1.0; chi-square 1e6 → ≥ 0 and ≤ 1e-300; never NaN.
- `p_value_uniform_distribution_calibrated` — 2000 seeded 64 KiB random buffers: fraction with p < 0.05 within 0.05 ± 0.02 (checks the formula, not just monotonicity). Scaled variant of the 1 MiB criterion; cost ≈ 130 MiB.

Serial correlation:
- `serial_correlation_constant_data_is_zero_or_defined` — all-equal bytes: denominator is 0; result is the documented value (`0.0`, never NaN). Ruling needed (ent prints "undefined").
- `serial_correlation_alternating_is_minus_one` — `0,255,0,255,…` (even N, 1 MiB) → ≤ −0.999.
- `serial_correlation_ramp_is_near_plus_one` — repeated `0..255` → > 0.99.
- `serial_correlation_ascii_text_above_point_one` — `tests/fixtures/plain_text.txt` tiled to 1 MiB → > 0.1 (criterion; note: the criterion is a property of natural-language text and is asserted on the committed fixture, not on arbitrary text).
- `serial_correlation_random_near_zero` — 100 seeded 1 MiB buffers: `|r| < 0.01` in all (σ ≈ 1/√N ≈ 0.001, so 10σ) and 95 % are < 0.002.
- `serial_correlation_matches_two_pass_reference` — streaming result vs. a naive two-pass implementation in the test on 20 seeded buffers (1e-9).
- `serial_correlation_carries_across_update_boundaries` — a split at every position of a 257-byte buffer gives the same result as one call; a deliberately wrong "reset at chunk" implementation would differ (the test asserts the difference on the unsplit-vs-chunk-1 case, guarding the carry).
- `serial_correlation_wraps_last_to_first_like_ent_or_not` — pins whichever circular-term convention the ruling picks (default: match `ent`, include the wrap term); value on a 4-byte example.
- `serial_correlation_single_byte` — N = 1 → defined value (0.0), no NaN.

Monte Carlo π:
- `monte_carlo_pi_disabled_by_default` — default accumulator: `monte_carlo_pi` has no value.
- `monte_carlo_pi_enabled_returns_value` — opt-in constructor/option: value present, in (0, 4].
- `monte_carlo_pi_random_1mib_close_to_pi` — 1 MiB seeded random: within 0.05 of π (error ≈ 0.004 expected).
- `monte_carlo_pi_all_zero_is_zero_or_four` — constant input gives the deterministic degenerate value (hand computed), no NaN.
- `monte_carlo_pi_fewer_than_six_bytes_is_empty_or_zero_points` — N = 5 → documented: no points, value empty; N = 6 → one point.
- `monte_carlo_pi_six_byte_carry_across_updates` — split at every offset of a 600-byte buffer gives identical result; 5-byte tail is dropped, not padded.
- `monte_carlo_pi_chunk_of_one_byte_matches_single_update` — 1-byte updates of 1 MiB equal one update.

Merge / state:
- `statistics_merge_is_rejected_or_documented` — `merge` is either not declared (compile probe `merge_not_available` checks `!has_merge<...>`) or throws `std::logic_error` for serial correlation / Monte Carlo (ruling needed; default: not declared on `StatisticsAccumulator`, histogram-only merge stays on `ByteHistogram`).
- `statistics_finish_is_const_and_repeatable` — two `finish()` calls return equal values; further `update` after `finish` continues the same stream.
- `statistics_accumulator_state_is_o1` — `sizeof(StatisticsAccumulator)` ≤ 4 KiB (256 × 8 B histogram + a few scalars); no per-byte allocation (checked with a counting `operator new` around 1 MiB of updates).

Criteria tests (scaled):
- `random_1mib_chi_square_p_in_range_95_of_100` — 100 seeded 1 MiB buffers; p in (0.01, 0.99) in ≥ 95 (expected ≈ 98); `|r| < 0.01` and `|mean − 127.5| < 0.5` for all (mean σ ≈ 0.07).
- `gzip_1mib_chi_square_p_below_0_001` — 1 MiB deflate body from the committed gzip fixture (a window per trial, 10 windows): p < 0.001. **Risk:** gzip output on 1 MiB may be close enough to uniform that p is not < 0.001 for every window (Huffman-coded streams are near-uniform at byte level); measure first, and if it fails the criterion is wrong, not the test — raise it as ambiguity 2.
- `ascii_text_1mib_serial_correlation_above_0_1` — see above, 1 MiB tiled fixture.
- `ascii_text_chi_square_p_is_tiny` — text p-value < 1e-300 (sanity that text is not uniform).

Manual: `manual_statistics_throughput_1gib` — 1 GiB random file, accumulator throughput vs. plain histogram scan (record ratio; target within 2x). Not in ctest.

Feasibility notes: 100 trials × 1 MiB random is ~100 MiB (≈ 1 s) — fine as is with seeded `mt19937`. gzip fixtures: use the committed fixture described in 04.1 (windows of its deflate body); no on-the-fly compression in the default run.
