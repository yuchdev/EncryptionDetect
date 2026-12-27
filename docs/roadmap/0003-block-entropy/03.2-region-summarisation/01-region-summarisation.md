# 03.2.01 — Region summarisation

**Story:** [/docs/roadmap/0003-block-entropy/03.2-region-summarisation/README.md](/docs/roadmap/0003-block-entropy/03.2-region-summarisation/README.md)

## Goal

As an analyst I want contiguous blocks of similar entropy merged
into regions, so output for a 1 GiB file is a handful of lines, not 262,144.

## Work

- `std::vector<Region> summarise(const std::vector<BlockResult>&, double
  tolerance)`: merges adjacent blocks whose entropy differs by less than
  `tolerance`; each region carries offset, length, min/mean/max entropy and
  the 0004 class once available.
- Default tolerance 0.25 bits.

## Success criteria

- The three-plateau fixture summarises to exactly three regions at default
  tolerance.

## Required tests

Boost.Test. Randomised tests use a fixed seed printed on failure. Blocks are
built by hand as `BlockResult` vectors unless a test says it uses the fixture.
Tests on the `Region` class field and tolerance semantics are pending the
rulings in `status.md`.

- `header_region_compiles_standalone` — the header declaring `Region` and
  `summarise` builds standalone with `-Wall -Wextra -Werror` (`/W4 /WX` on
  MSVC) and pulls in no Boost header.
- `summarise_default_tolerance_is_quarter_bit` — the default tolerance is
  0.25 (an overload or default argument; a pair differing by 0.24 merges and
  one differing by 0.26 does not).
- `summarise_empty_input_returns_no_regions` — an empty block vector gives an
  empty result.
- `summarise_single_block_one_region` — one block gives one region with
  identical offset/length and min == mean == max == the block entropy.
- `summarise_identical_entropy_merges_to_one_region` — N equal-entropy blocks
  give one region covering all of them.
- `summarise_difference_below_tolerance_merges` — adjacent blocks differing by
  less than `tolerance` are merged.
- `summarise_difference_equal_to_tolerance_does_not_merge` — a difference of
  exactly `tolerance` splits ("less than"), using values exact in binary
  (e.g. 4.0 vs 4.25).
- `summarise_difference_above_tolerance_splits` — a larger jump starts a new
  region.
- `summarise_tolerance_zero_splits_on_any_difference` — `tolerance == 0` merges
  only bit-identical entropies (nothing is "less than 0").
- `summarise_negative_or_nan_tolerance_rejected` — a negative or NaN tolerance
  is rejected per ruling.
- `summarise_huge_tolerance_merges_everything` — a tolerance above 8 merges all
  blocks into one region.
- `summarise_does_not_drift_on_slow_ramp` — blocks rising by 0.1 each: pins the
  comparison reference (previous block vs. region mean vs. region start) per
  ruling, so the chosen behaviour is tested rather than implicit.
- `summarise_regions_cover_input_in_order` — regions are sorted by offset, are
  contiguous (for contiguous input), non-overlapping, and the sum of lengths
  equals the sum of block lengths.
- `summarise_region_offset_and_length_from_blocks` — region offset is the first
  block's offset and the length reaches the end of the last block's range (for
  overlapping blocks, per ruling on overlap).
- `summarise_overlapping_blocks_region_length_not_double_counted` — blocks from
  `stride < block_size` give a region length equal to the covered range, not
  the sum of block lengths.
- `summarise_gapped_blocks_stride_greater_than_block` — blocks with gaps merge
  or split per ruling, and the region length behaviour is pinned.
- `summarise_min_mean_max_correct` — min, mean and max match hand-computed
  values, `min <= mean <= max`.
- `summarise_mean_weighting_per_ruling` — with a partial final block of a
  different length, the mean is weighted or unweighted as ruled.
- `summarise_partial_final_block_handling` — the partial block is merged,
  excluded, or flagged per ruling; the test pins it.
- `summarise_input_not_modified` — the input vector is unchanged (taken by const
  reference).
- `summarise_deterministic` — repeated calls on the same input give identical
  output (bitwise).
- `summarise_random_sequence_invariants` — for fixed-seed random block
  sequences and several tolerances: region count is non-increasing as tolerance
  grows, and every region's min/max lies in the input range.
- `summarise_three_plateau_fixture_exactly_three_regions` — fixture through
  `block_entropy` (block 4096, stride 4096) then `summarise` at default
  tolerance gives exactly 3 regions.
- `summarise_three_plateau_boundaries_within_one_block` — region offsets are
  within one block of 0, 65536 and 131072; the transition blocks are not
  merged into a neighbour in a way that moves a boundary by more than one block.
- `summarise_three_plateau_region_stats` — region means ≈0, ≈8 and ≈4.5 (±0.5).
- `summarise_three_plateau_overlapping_blocks` — the same fixture with `stride
  == block_size/2` also yields three regions (± boundary regions per ruling).
- `region_class_field_pending` — the `Region` class/DataClass member required
  by "the 0004 class once available" is covered by a placeholder, disabled until
  the ruling; no 0004 dependency is built in this milestone.

Throughput of `summarise` on 262,144 blocks (1 GiB file) is a manual check,
not a CI test.
