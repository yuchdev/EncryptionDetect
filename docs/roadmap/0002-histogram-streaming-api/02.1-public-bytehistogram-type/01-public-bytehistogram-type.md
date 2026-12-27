# 02.1.01 — Public `ByteHistogram` type

**Story:** [/docs/roadmap/0002-histogram-streaming-api/02.1-public-bytehistogram-type/README.md](/docs/roadmap/0002-histogram-streaming-api/02.1-public-bytehistogram-type/README.md)

## Goal

As a library consumer I want to accumulate byte counts
incrementally and derive entropy and probabilities from the result.

## Work

- New header `entropy/byte_histogram.h`:
  ```cpp
  class ByteHistogram {
  public:
      void update(const uint8_t* data, size_t size);
      void update(uint8_t byte);
      void merge(const ByteHistogram& other);
      void reset();
      uint64_t total() const;
      uint64_t count(uint8_t byte) const;
      std::array<double, 256> probabilities() const;
      double entropy() const;   // calls shannon_entropy on probabilities()
  };
  ```
- Counts are `uint64_t` so files larger than 4 GiB are safe on all platforms.
- `update(const uint8_t*, size_t)` is the hot path; keep it branch-free and
  allow the compiler to vectorise (plain indexed increments, no callback
  inside the loop).

## Success criteria

- Throughput of `update` on a 1 GiB in-memory buffer is at least 1 GiB/s on
  a 2020-era laptop in Release build (measured by the benchmark in 02.4).
- `merge` of two histograms equals the histogram of the concatenated data.

## Required tests

Boost.Test, as in 0001. Randomised tests use a fixed seed printed on failure.

- `header_byte_histogram_compiles_standalone` — a TU including only
  `entropy/byte_histogram.h` builds with `-Wall -Wextra -Werror` (`/W4 /WX` on
  MSVC); build-only target, same style as 0001.
- `histogram_empty_total_zero_and_counts_zero` — a default-constructed
  histogram has `total() == 0` and `count(b) == 0` for all 256 values.
- `histogram_empty_entropy_and_probabilities_defined` — `entropy()` and
  `probabilities()` on an empty histogram do not crash or divide by zero;
  the asserted result is whatever ambiguity "02.1 empty histogram" in
  `status.md` resolves to (pending decision).
- `histogram_update_buffer_counts_each_byte` — `update(ptr, n)` on a known
  buffer yields the expected `count(b)` per value and `total() == n`.
- `histogram_update_zero_size_is_noop` — `update(ptr, 0)` leaves the
  histogram unchanged.
- `histogram_single_byte_update_equals_buffer_update` — feeding a fixed-seed
  buffer byte by byte via `update(uint8_t)` gives a histogram identical (all 256
  counts and `total()`) to one `update(ptr, n)` call.
- `histogram_chunked_update_equals_single_update` — splitting the same buffer
  into several `update(ptr, n)` calls gives an identical histogram.
- `histogram_merge_equals_concatenation` — for fixed-seed buffers A and B,
  `merge` of hist(A) and hist(B) equals hist(A ++ B) on every count and `total()`.
- `histogram_merge_with_empty_is_identity` — merging an empty histogram in
  either direction leaves counts unchanged.
- `histogram_reset_clears_counts` — after `reset()`, `total()` is 0 and all
  counts are 0; the object is reusable.
- `histogram_counts_are_uint64` — `static_assert`/type check that `total()` and
  `count()` return `uint64_t`.
- `histogram_total_exceeds_4gib_via_merge` — merging histograms whose
  per-bin counts each sum past 2^32 (built without allocating 4 GiB, e.g. by
  repeated self-merge) gives exact `uint64_t` `total()` and `count()`, no
  wraparound. Requires a way to build large counts cheaply; see
  `status.md` note on test seams.
- `histogram_probabilities_sum_to_one` — for non-empty fixed-seed fixtures,
  the sum of `probabilities()` equals 1.0 within a documented tolerance.
- `histogram_entropy_matches_shannon_entropy_on_probabilities` — `entropy()`
  equals `shannon_entropy(first, last)` over `probabilities()`, bitwise.
- `histogram_entropy_known_values` — a constant buffer gives 0.0; a buffer with
  each of the 256 values equally often gives 8.0 (within tolerance).
- `bench_update_throughput_1gib_ge_1gibps` — **manual, not a CI assertion.**
  Measured by the 02.4 benchmark in a Release build on a 2020-era laptop; see
  02.4 for the procedure. Record result in `status.md`. (The spec says 1 GiB
  buffer; 02.4 uses 256 MiB; see `status.md`.)
