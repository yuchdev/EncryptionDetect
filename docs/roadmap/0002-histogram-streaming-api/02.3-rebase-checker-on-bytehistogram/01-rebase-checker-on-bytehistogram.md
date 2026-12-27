# 02.3.01 — `ShannonEncryptionChecker` re-based on `ByteHistogram`

**Story:** [/docs/roadmap/0002-histogram-streaming-api/02.3-rebase-checker-on-bytehistogram/README.md](/docs/roadmap/0002-histogram-streaming-api/02.3-rebase-checker-on-bytehistogram/README.md)

## Goal

As an existing library user I want the current public methods to
keep working while they become thin wrappers over the new types.

## Work

- `get_file_entropy` and `get_sequence_entropy` build a `ByteHistogram` and
  return `.entropy()`.
- `min_compressed_size` unchanged in behaviour but computed from `uint64_t`.
- Mark the class `[[deprecated]]` in a later milestone only after 0004
  introduces its replacement (`Classifier`); for now it stays the stable
  facade.

## Success criteria

- All 0001 tests still pass unchanged.
- Public header of the class no longer includes any Boost header.

## Required tests

Boost.Test. Randomised tests use a fixed seed printed on failure.

- Acceptance of unchanged 0001 tests = those tests run in the normal suite;
  git-diff comparison deferred until 0001 is committed (no dedicated meta-test).
- `checker_public_header_has_no_boost_include` — compile test: the public
  checker header is compiled in a TU with Boost include directories absent
  (and/or a scan of its transitive includes shows no `boost/` header); fails
  if any Boost header is pulled in. Scope per `status.md` note.
- `header_shannon_entropy_compiles_standalone_still` — the existing 0001
  standalone-header check still passes after the rebase.
- `file_entropy_equals_buffer_entropy` — for every fixture,
  `get_file_entropy` equals `get_sequence_entropy` on the same bytes, bitwise.
- `sequence_entropy_equals_bytehistogram_entropy` — `get_sequence_entropy`
  equals `ByteHistogram::entropy()` on the same buffer, bitwise.
- `file_entropy_equals_bytehistogram_entropy` — `get_file_entropy` equals
  `ByteHistogram::entropy()` built from the same bytes.
- `min_compressed_size_unchanged_values` — `min_compressed_size(entropy, size)`
  returns the same values as before for a fixed table of (entropy, size)
  inputs, including size > 2^32 to cover the `uint64_t` computation.
- `min_compressed_size_uint64_size_no_truncation` — a size above 4 GiB is not
  truncated (pure arithmetic, no allocation).
- `information_entropy_estimation_unchanged` — enum verdicts for a fixed table of
  (entropy, size) pairs match pre-change results (no behaviour drift).
- `checker_not_marked_deprecated` — the class compiles without a deprecation
  warning under `-Werror=deprecated-declarations` (it stays the stable facade).
