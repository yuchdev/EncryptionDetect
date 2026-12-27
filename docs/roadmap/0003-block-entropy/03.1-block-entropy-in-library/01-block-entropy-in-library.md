# 03.1.01 — Block entropy in the library

**Story:** [/docs/roadmap/0003-block-entropy/03.1-block-entropy-in-library/README.md](/docs/roadmap/0003-block-entropy/03.1-block-entropy-in-library/README.md)

## Goal

As a library consumer I want per-block entropy for a file or
buffer, with configurable block size and stride.

## Work

- New header `entropy/block_entropy.h`:
  ```cpp
  struct BlockResult { uint64_t offset; uint64_t length; double entropy; };
  struct BlockOptions { size_t block_size = 4096; size_t stride = 4096; };
  std::vector<BlockResult> block_entropy(const uint8_t* data, size_t size,
                                         BlockOptions);
  std::vector<BlockResult> block_entropy_file(const std::string& path,
                                              BlockOptions, const ScanOptions&);
  ```
- Non-overlapping case (`stride == block_size`): one histogram per block,
  reset between blocks.
- Overlapping case (`stride < block_size`): rolling update — subtract the
  bytes leaving the window, add the bytes entering, recompute entropy. This
  is O(n) rather than O(n·block_size / stride).
- The file variant reads chunks (02.2) and carries window state across chunk
  boundaries; blocks never straddle incorrectly.
- Final partial block is reported with its true `length` and flagged so
  callers can discard it; its entropy is computed from the bytes present.

## Success criteria

- A fixture made of 64 KiB zeros + 64 KiB random + 64 KiB ASCII text yields
  three plateaus (≈0, ≈8, ≈4.5) with transitions located within one block of
  the true boundaries.
- File and buffer variants give identical results for every fixture.
- Overlapping and non-overlapping paths agree when `stride == block_size`.

## Required tests

Boost.Test. Randomised tests use a fixed seed printed on failure. File
fixtures are temporary files created by the test. The "three-plateau fixture"
is 64 KiB zeros + 64 KiB fixed-seed random + 64 KiB ASCII text. Tests that
touch the `partial` flag, cancellation result type or error representation are
pending the rulings in `status.md` and are written against the ratified form.

- `header_block_entropy_compiles_standalone` — `block_entropy.h` builds
  standalone with `-Wall -Wextra -Werror` (`/W4 /WX` on MSVC) and pulls in no
  Boost header.
- `block_options_defaults` — a default `BlockOptions` has `block_size == 4096`
  and `stride == 4096`.
- `block_entropy_empty_input_returns_no_blocks` — `size == 0` yields an empty
  result, no throw (also with a null `data`).
- `block_entropy_size_below_block_size_single_partial_block` — `0 < size <
  block_size` yields exactly one block at offset 0 with `length == size`,
  flagged partial, entropy equal to the whole-buffer entropy.
- `block_entropy_size_equals_block_size_single_full_block` — one block, not
  flagged partial.
- `block_entropy_exact_multiple_has_no_partial_block` — `size == k*block_size`
  with `stride == block_size` gives `k` blocks, none partial.
- `block_entropy_partial_final_block_flagged_with_true_length` — `size ==
  k*block_size + r` gives `k+1` blocks; only the last is partial, `length == r`,
  and its entropy equals the entropy of those `r` bytes alone.
- `block_entropy_offsets_advance_by_stride` — `offset[i] == i*stride` for
  non-overlapping, overlapping and gapped configurations.
- `block_entropy_stride_greater_than_block_size_skips_gaps` — `stride >
  block_size`: blocks are `block_size` long, bytes between blocks are not
  counted, and each block entropy equals the independently computed entropy of
  its own bytes.
- `block_entropy_stride_greater_than_block_size_tail_shorter_than_gap` — a
  tail after the last full block that is shorter than `stride - block_size`
  produces no extra block, and one at least that long produces a partial one
  (per the ruling on tail rules).
- `block_entropy_zero_block_size_rejected` — `block_size == 0` is rejected
  (exception or error status per ruling), in both variants.
- `block_entropy_zero_stride_rejected` — `stride == 0` is rejected the same way
  (guards against an infinite loop).
- `block_entropy_nonoverlapping_matches_per_block_histogram` — for random
  data, each block entropy equals `ByteHistogram` built from that slice, bitwise.
- `block_entropy_rolling_equals_recompute_random` — fixed-seed random buffers
  with `stride < block_size` (e.g. stride 1, 7, `block_size/2`,
  `block_size-1`) match per-window recomputation from scratch within 1e-12 on
  every block.
- `block_entropy_rolling_equals_recompute_skewed_data` — same on low-entropy
  data (long runs, two-symbol alphabet) where bins empty and refill, so zero-bin
  handling during subtract is exercised.
- `block_entropy_overlap_path_agrees_with_nonoverlap_when_stride_equals_block`
  — forcing the rolling code path with `stride == block_size` gives results
  identical to the reset-per-block path (offset, length, entropy).
- `block_entropy_no_entropy_drift_on_long_input` — a multi-MiB random buffer
  with stride 1 stays within 1e-12 of recomputation for the last blocks
  (guards accumulated error; exact if counts are integers).
- `block_entropy_entropy_in_valid_range` — every entropy is in `[0, 8]`, never
  `-0.0`, NaN or `-1.0`.
- `block_entropy_three_plateau_fixture` — plateaus ≈0, ≈8 (> 7.9) and ≈4.5
  (ASCII text, ±0.5), with each transition located within one block of 65536
  and 131072.
- `block_entropy_block_straddling_boundary_is_intermediate` — the block that
  straddles a plateau boundary has entropy strictly between the neighbouring
  plateaus.
- `block_entropy_does_not_modify_input` — the input buffer is unchanged and
  repeated calls give identical results.
- `block_entropy_file_matches_buffer_all_fixtures` — for every fixture (empty,
  1 byte, < block, == block, partial tail, random, three-plateau) and for
  non-overlapping, overlapping and gapped options, the file and buffer variants
  return identical vectors (offset, length, entropy, partial).
- `block_entropy_file_tiny_chunks_match_buffer` — `ScanOptions::chunk_size` of
  1, 2, 3, 7, `block_size-1`, `block_size`, `block_size+1` and a prime that
  divides neither `block_size` nor `stride` give results identical to the buffer
  variant on random data.
- `block_entropy_file_chunk_smaller_than_stride_gap` — `stride > block_size`
  with `chunk_size < stride - block_size`: gap bytes spanning several chunks
  are skipped correctly and block offsets stay exact.
- `block_entropy_file_window_straddles_chunk_boundary` — blocks beginning in
  one chunk and ending in the next (overlapping and non-overlapping) are
  complete and not duplicated or dropped; the count equals the buffer variant.
- `block_entropy_file_empty_file_returns_no_blocks_ok` — a zero-length file is
  success with no blocks, distinct from error and cancelled.
- `block_entropy_file_partial_final_block_across_chunks` — a file whose last
  block ends mid-chunk is flagged partial with the true length.
- `block_entropy_file_missing_file_reports_error` — a nonexistent path is
  reported as an I/O error (not cancelled, not empty-success) in the ratified
  form.
- `block_entropy_file_unreadable_file_reports_error` — a file with mode 000
  (POSIX, skipped when running as root) is reported the same way.
- `block_entropy_file_zero_sizes_rejected` — `block_size == 0` and `stride ==
  0` are rejected before any file is opened.
- `block_entropy_file_cancel_preset_returns_cancelled` — with the flag already
  true, the call reports cancelled and returns no blocks.
- `block_entropy_file_cancel_during_scan_returns_cancelled_no_partial_result` —
  the progress callback sets the flag mid-file; the call reports cancelled and
  exposes no block vector that could be mistaken for a complete one.
- `block_entropy_file_progress_monotonic_and_bounded` — `bytes_done` never
  decreases, never exceeds `bytes_total`, and is called at most
  `ceil(size/chunk_size)` times.
- `block_entropy_file_without_progress_or_cancel_works` — default `ScanOptions`
  is accepted.
- `block_entropy_file_large_random_multi_chunk_matches_buffer` — a fixed-seed
  multi-MiB file with default chunk size matches the buffer variant.
