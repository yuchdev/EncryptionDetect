# 01.3.01 — Fix library defects and header hygiene

**Story:** [/docs/roadmap/0001-stabilise/01.3-fix-library-defects-and-header-hygiene/README.md](/docs/roadmap/0001-stabilise/01.3-fix-library-defects-and-header-hygiene/README.md)

## Goal

As a library consumer I want headers that compile cleanly in
isolation and a callback overload that actually calls back.

## Work

- Add `#include <cassert>` and `#include <cstdint>` to `shannon_entropy.h`.
- Either make the callback overload of `shannon_entropy` invoke `callback`
  per element or delete it. Decision: delete it; progress belongs to the
  histogram-building step (0002), not to the 256-element reduction.
- Remove `std::move` on returned locals (pessimises copy elision).
- Replace `std::locale::global(...)` side effect in the constructor with an
  imbue on the specific stream, so constructing a checker no longer mutates
  process-wide locale state.
- Fix `read_file_probabilities` reading one extra byte after EOF: the loop
  tests `eof()` before `read()`, so the final iteration increments a bin with
  a stale value. Use `while (file.read(...))` or chunked reads (02.2).

## Success criteria

- Each public header compiles in a translation unit that includes nothing
  else (`-Wall -Wextra -Werror` on GCC/Clang, `/W4 /WX` on MSVC).
- Entropy of a file equals entropy of the same bytes passed as a buffer, bit
  for bit, for every fixture.

## Required tests

As-built: `bc1c222` already added `<cassert>` to `shannon_entropy.h`. Still open:
`std::locale::global` in the checker ctor, the `eof()`-before-`read()` loop,
`std::move` on returned locals, deletion of the callback overload,
`<cstdint>` check. Randomised tests use a fixed seed printed on failure.

- `header_shannon_entropy_compiles_standalone` — a TU including only
  `shannon_entropy.h` builds with `-Wall -Wextra -Werror` (`/W4 /WX` on MSVC);
  registered as a build-only ctest/target.
- `header_uint8_codecvt_compiles_standalone` — same for `uint8_codecvt.h`.
- `callback_overload_removed` — a compile-fail check (ctest `WILL_FAIL` on a
  build target) shows `shannon_entropy(first, last, callback)` no longer compiles.
- `checker_ctor_leaves_global_locale_unchanged` — `std::locale()` name/facets
  before and after constructing `ShannonEncryptionChecker` are identical.
- `file_read_via_uint8_stream_still_works` — a file fixture is read correctly
  without global locale installation (stream-local imbue).
- `file_entropy_equals_buffer_entropy_bitwise` — for every fixture, the
  `get_file_entropy` result equals `get_sequence_entropy` on the same bytes,
  compared as exact `double` bit patterns.
- `file_histogram_no_stale_byte_at_eof` — a 1-byte file and a 3-byte file
  (distinct values) give entropies 0.0 and log2(3), exactly matching the buffer
  path; proves no extra bin increment.
- `empty_file_entropy_is_zero_and_no_phantom_byte` — a zero-length fixture
  yields 0.0, not an entropy from one stale byte.
- `file_size_not_multiple_of_buffer_matches_buffer` — fixtures of 64 KiB − 1,
  64 KiB and 64 KiB + 1 bytes (generated with a fixed seed) agree bitwise with
  the buffer path.
