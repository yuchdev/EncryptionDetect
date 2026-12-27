# 0003 — Block (sliding-window) entropy — Status

## Current status

| Story | Title | Status |
|-------|-------|--------|
| 03.1 | Block entropy in the library | Done (ctest 121/121 incl. 34 new; ASan+UBSan 121/121) |
| 03.2 | Region summarisation | Done (ctest 147/147 incl. 26 new; ASan+UBSan 147/147) |
| 03.3 | CLI: `--blocks` mode | Done (ctest 193/193 incl. 46 new; ASan+UBSan 193/193) |

**Gate status (2026-11-10):** Release `-Wall -Wextra -Werror` ctest 193/193; ASan+UBSan 193/193; doc links 0 problems; no new `entropy` link deps; feature-reviewer LGTM. Manual 1 GiB `--blocks` run recorded below. Not run: Windows/macOS/Clang CI, `/pr-review` security pass.

## Notes & decisions

- Gap (03.1–03.3): every task spec had an empty `## Required tests`; named Boost.Test tests are now listed, derived from Work, Success criteria and edge cases. Manual: 03.3 1 GiB run. Decision carried from 0001/0002: Boost.Test, fixed seeds printed on failure.
- Ambiguity (03.1): `BlockResult` is `{offset, length, entropy}` but Work says the final partial block is "flagged". No flag exists. Tests `*partial*` pending ruling.
- Ambiguity (03.2): `Region` is not defined; "the 0004 class once available" is a forward dependency on an unwritten milestone. Test `region_class_field_pending` is a disabled placeholder; scope not edited.
- Ambiguity (03.1): the error and cancel result type for `block_entropy_file` (return type, `ScanStatus` reuse) and the rejection mechanism for `block_size == 0` / `stride == 0` are not specified.
- Ambiguity (03.1): tail rules for `stride > block_size` and for overlapping strides (is a partial block emitted at every stride position near the end, or only one?) are not specified.
- Ambiguity (03.2): tolerance comparison reference (adjacent block vs. region mean vs. region start), overlap/gap length of a region, mean weighting and partial-block handling are not specified.
- Ambiguity (03.3): size suffix case, extra suffixes, overflow message, `--raw` + `--tolerance`, ASCII fallback for bars, bar scale (0–8 bits) and the partial-row marker are not specified; `--blocks` vs. `-q`/progress is unspecified.
- Note: success criterion "transitions within one block" is checked at 4096-byte blocks; the ASCII-text plateau ≈4.5 depends on the fixture text and is asserted as ±0.5.

### Rulings (user, ratified at run start)

- `BlockResult` gains `bool partial` (last member).
- `Region{offset, length, min, mean, max, partial}` is defined now; the 0004 class field is added in 0004 (non-breaking). `region_class_field_pending` stays disabled.
- `block_entropy_file` returns `BlockScanResult{ScanStatus status; std::vector<BlockResult> blocks;}`; blocks are empty unless `Ok`. Zero `block_size`/`stride` throw `std::invalid_argument` in both variants.
- Tail rule: a block is emitted only if it starts before EOF and is truncated to the bytes present; at most one partial block; empty input gives no blocks (Ok); `0 < size < block_size` gives one partial block.
- Merge tolerance compares each block to the previous block's entropy, strict `<`; tolerance must be finite and `>= 0`; chaining drift is documented.
- Remaining architect defaults accepted: region length is the covered range, mean weighted by block length; partial blocks merge and flag the region; `k`/`m` suffixes (either case, powers of 1024) only, overflow rejected; stray `--stride`/`--raw`/`--tolerance` without `--blocks` are errors, as is `--raw` with `--tolerance`; 20-column bar linear over 0–8 bits; integer rolling counts with entropy recomputed per window; `entropy` target gains no dependencies.

## 03.1 — Block entropy in the library (Done, 2026-11-10)

**Delivered**
- `entropy/include/entropy/block_entropy.h`, `entropy/src/block_entropy.cpp` (in the `entropy` target; no new link deps, no Boost). `block_entropy(data,size,BlockOptions)` and `block_entropy_file(path,BlockOptions,ScanOptions)` -> `BlockScanResult{status, blocks}` (blocks empty unless `Ok`), `BlockResult{offset,length,entropy,partial}`.
- One streaming `BlockEngine` serves both variants (buffer = one feed, file = one feed per chunk), so they agree by construction. Reset path for `stride >= block_size` (gap bytes skipped, histogram reset per block); rolling path for `stride < block_size` (integer counts, lazily grown ring buffer, entropy recomputed from counts via `ByteHistogram::entropy()` per block, so it is bitwise equal to the reset path and never -0.0).
- `ByteHistogram::remove(uint8_t)` added (no-op at count 0).
- Test seam `entropy::detail::block_entropy_rolling` forces the rolling path (for the `stride == block_size` agreement test).

**Tests / gate**
- 33 Boost.Test cases in `tests/src/test_block_entropy.cpp` (every named test in the spec) + build check `header_block_entropy_compiles_standalone`; `block_entropy.h` added to `checker_public_header_has_no_boost_include`. All registered in `tests/CMakeLists.txt`; fixed seed 20261112 in failure contexts.
- Release `-O2 -Wall -Wextra -Werror` (`build/m3`): ctest 121/121. ASan+UBSan (`build/m3asan`): 121/121. Slowest test: the 2 MiB stride-1 drift test (~5 s Release, ~6 s sanitized).

**Decisions / deviations**
- Overlapping tail (ruling leaves open): the single partial block is emitted at the next stride position only if it starts before EOF **and** bytes beyond the last full block exist (otherwise it would only repeat bytes already covered). E.g. `size == block_size`, stride 1 -> one full block, no partial.
- `stride > block_size` tail: partial iff tail after the last full block is strictly longer than `stride - block_size` (block would start at EOF otherwise); the spec test name says "at least that long", the ruling "starts before EOF" wins at equality.
- Null `data` with `size > 0` throws `std::invalid_argument` (not in spec).
- Memory: the rolling path buffers up to `block_size` bytes (ring).
- Boost.Test in the local Boost does not support `<<` after `BOOST_CHECK`; `BOOST_TEST_CONTEXT` used for seeds/parameters.
- Not run: clang-tidy/cppcheck (not configured); security-auditor review not requested (no new untrusted-input parsing beyond file bytes).

## 03.2 — Region summarisation (Done, 2026-11-10)

**Delivered**
- `entropy/include/entropy/region_summary.h`, `entropy/src/region_summary.cpp` (in the `entropy` target; no new link deps, no Boost). `summarise(const std::vector<BlockResult>&, double tolerance = kDefaultRegionTolerance /*0.25*/)` -> `std::vector<Region>`; `Region{offset, length, min, mean, max, partial}` (no class field; added in 0004).
- Rules per Rulings: strict `|e - e_prev_block| < tolerance`; tolerance finite and `>= 0` else `std::invalid_argument` (checked even for empty input); length = first offset to furthest block end (gaps included, overlaps not double counted); mean weighted by block length (long double accumulation, clamped to `[min, max]`; unweighted fallback if all lengths are 0); partial block merges by the same rule and flags the region; empty -> empty; output never contains -0.0.

**Tests / gate**
- 25 Boost.Test cases in `tests/src/test_region_summary.cpp` (every named test except the disabled `region_class_field_pending`, which exists with `boost::unit_test::disabled()` and is not registered in ctest) + build check `header_region_compiles_standalone`; `region_summary.h` added to `checker_public_header_has_no_boost_include`. Fixed seed 20261113.
- Release `-Werror` (`build/m3`): ctest 147/147. ASan+UBSan (`build/m3asan`): 147/147.

**Decisions / deviations**
- A NaN block entropy never merges (comparison false); infinite tolerance is rejected (not finite).
- `summarise_three_plateau_overlapping_blocks` (stride 2048): straddling windows may form extra boundary regions; asserts 3..7 regions, all plateaus represented, full coverage.
- Gapped blocks: a region's length includes the gaps between merged blocks (covered range).
- Offset+length overflow of `uint64_t` is not checked (inputs come from `block_entropy`).
- Not run: clang-tidy/cppcheck (not configured); 1 GiB throughput of `summarise` (manual check, not done).

## 03.3 — CLI: `--blocks` mode (Done, 2026-11-10)

**Delivered**
- `entropy_calculator/include/entropy_calculator/size_parser.h` (`parse_size`, `parse_tolerance`, `BlocksOptionError : std::logic_error`) and `block_table.h` (`render_bar`, `TableRow`, `render_table`): header-only, Boost-free, CLI-side; `entropy` gains no deps.
- `command_line_parser.{h,cpp}`: `--blocks`, `--stride`, `--raw`, `--tolerance`; accessors `is_blocks()`, `block_options()` (stride defaults to block size), `is_raw()`, `tolerance()`; validation in `read_blocks_params()` (runs before the `-r`/`-s` pairing check so `--blocks N -s 10` names `--blocks`/`-f`).
- `main.cpp`: `calculate_blocks_entropy` (cancel handler + `ConsoleProgress` as the file path; exit 130 `cancelled`, exit 1 `Error: cannot read file`); `BlocksOptionError` caught before the generic handler -> `Error: <msg>` on stderr, exit 1.

**Tests / gate**
- 46 new Boost.Test cases in `tests/src/test_blocks_cli.cpp` (every named test; the process-level ones run the built binary with stdout/stderr captured separately, fixed seed 20261114), registered in `tests/CMakeLists.txt` (the SIGINT test POSIX-only, 4 GiB sparse file, SIGINT after 500 ms).
- Release `-Werror` (`build/m3`): ctest 193/193. ASan+UBSan (`build/m3asan`): 193/193.
- Manual 1 GiB run (generated 1 GiB zeros/random/text file under `build/manual`, removed afterwards): `--blocks 4096 -q` printed 3 region rows in 1.29 s; plain `-f` scan of the same file 0.78 s (same order; extra time is per-block entropy + one pass of `block_entropy_file`).

**Decisions / deviations**
- Rulings applied: k/m either case (powers of 1024) only; `--raw` + `--tolerance` is an error; bar UTF-8 always (no ASCII fallback, also when piped), linear 0-8 bits, round-half away from zero, 1/8-cell resolution, clamped (NaN/negative empty, >8 full); partial rows end with `partial`; empty file prints header plus `(no data)`, exit 0.
- Region row shows the length-weighted mean entropy (min/max not shown).
- Banner (`Please patience ...`) is written to stderr in block mode (stdout is table only) and suppressed by `-q`; existing modes keep it on stdout.
- `--blocks` with `-h`/`-v` skips block validation (help/version win); `--blocks` with `-f` and `-r` reports the existing "Incompatible" error.
- Column alignment: numeric columns right-aligned with width = widest value or header; trailing spaces trimmed.
- Tests use `popen`/`fork` (POSIX); Windows is not covered by the new process-level tests (not built/verified here).
- Not run: clang-tidy/cppcheck (not configured); security-auditor review not requested (new parsing is of CLI option strings, bounded and overflow-checked).

Back to: [/docs/roadmap/0003-block-entropy/plan.md](/docs/roadmap/0003-block-entropy/plan.md)
