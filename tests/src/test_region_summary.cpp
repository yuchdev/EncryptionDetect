// Story 03.2: region summarisation (entropy::summarise).
//
// Test classification (unit tests; boundary: entropy::summarise on hand-built BlockResult vectors,
// plus the three-plateau fixture through entropy::block_entropy):
//  - summarise_default_*/difference_*/tolerance_zero_*/huge_*: normal + edge cases of the merge rule
//    (strict "<" against the PREVIOUS block, status.md "Rulings"). On failure first check the
//    comparison in summarise() (entropy/src/region_summary.cpp).
//  - summarise_negative_or_nan_tolerance_rejected: invalid input, std::invalid_argument.
//  - summarise_does_not_drift_on_slow_ramp: pins the comparison reference (previous block) and
//    the documented chaining drift.
//  - summarise_*offset*/overlapping*/gapped*/cover*: region geometry (covered range, no double counting).
//  - summarise_min_mean_max_*/mean_weighting_*/partial_*: statistics and partial flag.
//  - summarise_random_sequence_invariants: property test, fixed seed (kSeed) printed on failure.
//  - summarise_three_plateau_*: end-to-end on a 0 / random / text fixture. On failure first check
//    block_entropy() output (story 03.1) before the merge logic.
//  - region_class_field_pending: enabled by 04.4 (Region::data_class), lives in test_classifier.cpp.
//  - header_region_compiles_standalone: build check registered in tests/CMakeLists.txt.

#include <boost/test/unit_test.hpp>

#include <entropy/block_entropy.h>
#include <entropy/region_summary.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <random>
#include <stdexcept>
#include <vector>

namespace {

using entropy::BlockOptions;
using entropy::BlockResult;
using entropy::Region;
using entropy::summarise;
using Blocks = std::vector<BlockResult>;
using Bytes = std::vector<std::uint8_t>;

constexpr std::uint32_t kSeed = 20261113u;

/// Contiguous blocks of `len` bytes with the given entropies.
Blocks make_blocks(const std::vector<double>& e, std::uint64_t len = 4096)
{
    Blocks v;
    for (std::size_t i = 0; i < e.size(); ++i) v.push_back(BlockResult{i * len, len, e[i], false});
    return v;
}

Bytes random_bytes(std::size_t n, std::uint32_t seed)
{
    std::mt19937 gen(seed);
    Bytes v(n);
    for (auto& b : v) b = static_cast<std::uint8_t>(gen() & 0xFFu);
    return v;
}

Bytes text_bytes(std::size_t n)
{
    static const char alphabet[] = "etaoinshrdlucmfwypvbgkq";   // 23 symbols, ~4.52 bits
    std::mt19937 gen(kSeed + 1);
    Bytes v(n);
    for (auto& b : v) b = static_cast<std::uint8_t>(alphabet[gen() % 23]);
    return v;
}

Bytes three_plateau()
{
    Bytes v(65536, 0);
    const Bytes r = random_bytes(65536, kSeed);
    const Bytes t = text_bytes(65536);
    v.insert(v.end(), r.begin(), r.end());
    v.insert(v.end(), t.begin(), t.end());
    return v;
}

std::vector<Region> plateau_regions(std::size_t block, std::size_t stride)
{
    const Bytes v = three_plateau();
    BlockOptions o;
    o.block_size = block;
    o.stride = stride;
    return summarise(entropy::block_entropy(v.data(), v.size(), o));
}

} // namespace

BOOST_AUTO_TEST_CASE(summarise_default_tolerance_is_quarter_bit)
{
    BOOST_CHECK_EQUAL(entropy::kDefaultRegionTolerance, 0.25);
    BOOST_CHECK_EQUAL(summarise(make_blocks({4.0, 4.24})).size(), 1u);
    BOOST_CHECK_EQUAL(summarise(make_blocks({4.0, 4.26})).size(), 2u);
}

BOOST_AUTO_TEST_CASE(summarise_empty_input_returns_no_regions)
{
    BOOST_CHECK(summarise(Blocks{}).empty());
    BOOST_CHECK(summarise(Blocks{}, 0.0).empty());
}

BOOST_AUTO_TEST_CASE(summarise_single_block_one_region)
{
    const auto r = summarise(Blocks{BlockResult{8192, 4096, 3.5, false}});
    BOOST_REQUIRE_EQUAL(r.size(), 1u);
    BOOST_CHECK_EQUAL(r[0].offset, 8192u);
    BOOST_CHECK_EQUAL(r[0].length, 4096u);
    BOOST_CHECK_EQUAL(r[0].min, 3.5);
    BOOST_CHECK_EQUAL(r[0].mean, 3.5);
    BOOST_CHECK_EQUAL(r[0].max, 3.5);
    BOOST_CHECK(!r[0].partial);
}

BOOST_AUTO_TEST_CASE(summarise_identical_entropy_merges_to_one_region)
{
    const auto r = summarise(make_blocks(std::vector<double>(10, 6.1)));
    BOOST_REQUIRE_EQUAL(r.size(), 1u);
    BOOST_CHECK_EQUAL(r[0].offset, 0u);
    BOOST_CHECK_EQUAL(r[0].length, 10u * 4096u);
    BOOST_CHECK_EQUAL(r[0].min, 6.1);
    BOOST_CHECK_EQUAL(r[0].mean, 6.1);   // clamped: no rounding drift for identical values
    BOOST_CHECK_EQUAL(r[0].max, 6.1);
}

BOOST_AUTO_TEST_CASE(summarise_difference_below_tolerance_merges)
{
    BOOST_CHECK_EQUAL(summarise(make_blocks({4.0, 4.125}), 0.25).size(), 1u);
    BOOST_CHECK_EQUAL(summarise(make_blocks({4.125, 4.0}), 0.25).size(), 1u);   // symmetric
}

BOOST_AUTO_TEST_CASE(summarise_difference_equal_to_tolerance_does_not_merge)
{
    // 4.0 and 4.25 are exact in binary: |diff| == 0.25 exactly, strict "<" splits.
    const auto r = summarise(make_blocks({4.0, 4.25}), 0.25);
    BOOST_REQUIRE_EQUAL(r.size(), 2u);
    BOOST_CHECK_EQUAL(r[1].offset, 4096u);
    BOOST_CHECK_EQUAL(summarise(make_blocks({4.25, 4.0}), 0.25).size(), 2u);
}

BOOST_AUTO_TEST_CASE(summarise_difference_above_tolerance_splits)
{
    const auto r = summarise(make_blocks({1.0, 1.0, 5.0, 5.0}));
    BOOST_REQUIRE_EQUAL(r.size(), 2u);
    BOOST_CHECK_EQUAL(r[0].length, 8192u);
    BOOST_CHECK_EQUAL(r[1].offset, 8192u);
    BOOST_CHECK_EQUAL(r[1].mean, 5.0);
}

BOOST_AUTO_TEST_CASE(summarise_tolerance_zero_splits_on_any_difference)
{
    BOOST_CHECK_EQUAL(summarise(make_blocks({4.0, 4.0, 4.0}), 0.0).size(), 3u);   // nothing is < 0
    BOOST_CHECK_EQUAL(summarise(make_blocks({4.0, 4.0 + 1e-12}), 0.0).size(), 2u);
}

BOOST_AUTO_TEST_CASE(summarise_negative_or_nan_tolerance_rejected)
{
    const Blocks b = make_blocks({1.0, 2.0});
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    BOOST_CHECK_THROW(summarise(b, -0.01), std::invalid_argument);
    BOOST_CHECK_THROW(summarise(b, -inf), std::invalid_argument);
    BOOST_CHECK_THROW(summarise(b, nan), std::invalid_argument);
    BOOST_CHECK_THROW(summarise(b, inf), std::invalid_argument);
    BOOST_CHECK_THROW(summarise(Blocks{}, -1.0), std::invalid_argument);   // validated even when empty
    BOOST_CHECK_NO_THROW(summarise(b, 0.0));
    BOOST_CHECK_NO_THROW(summarise(b, -0.0));   // -0.0 is >= 0
}

BOOST_AUTO_TEST_CASE(summarise_huge_tolerance_merges_everything)
{
    const auto r = summarise(make_blocks({0.0, 8.0, 0.0, 8.0, 3.0}), 8.5);
    BOOST_REQUIRE_EQUAL(r.size(), 1u);
    BOOST_CHECK_EQUAL(r[0].length, 5u * 4096u);
    BOOST_CHECK_EQUAL(r[0].min, 0.0);
    BOOST_CHECK_EQUAL(r[0].max, 8.0);
    BOOST_CHECK_EQUAL(summarise(make_blocks({0.0, 8.0}), 1e300).size(), 1u);
}

BOOST_AUTO_TEST_CASE(summarise_does_not_drift_on_slow_ramp)
{
    // Ruling: compare with the previous BLOCK. Steps of 0.1 < 0.25 chain into ONE region even
    // though the region spans 1.0 .. 2.0 (documented chaining drift). A region-start or
    // region-mean reference would split this ramp.
    std::vector<double> e;
    for (int i = 0; i <= 10; ++i) e.push_back(1.0 + 0.1 * i);
    const auto r = summarise(make_blocks(e));
    BOOST_REQUIRE_EQUAL(r.size(), 1u);
    BOOST_CHECK_CLOSE(r[0].min, 1.0, 1e-9);
    BOOST_CHECK_CLOSE(r[0].max, 2.0, 1e-9);
    BOOST_CHECK_GT(r[0].max - r[0].min, 0.25);
    // Steps of 0.3 > 0.25 split every block.
    std::vector<double> big;
    for (int i = 0; i < 5; ++i) big.push_back(1.0 + 0.3 * i);
    BOOST_CHECK_EQUAL(summarise(make_blocks(big)).size(), 5u);
}

BOOST_AUTO_TEST_CASE(summarise_regions_cover_input_in_order)
{
    const Blocks b = make_blocks({1, 1, 4, 4, 4, 7, 2, 2});
    const auto r = summarise(b);
    BOOST_REQUIRE_EQUAL(r.size(), 4u);
    std::uint64_t sum = 0, expected_next = 0;
    for (const auto& x : r) {
        BOOST_CHECK_EQUAL(x.offset, expected_next);   // sorted, contiguous, non-overlapping
        expected_next = x.offset + x.length;
        sum += x.length;
    }
    std::uint64_t block_sum = 0;
    for (const auto& x : b) block_sum += x.length;
    BOOST_CHECK_EQUAL(sum, block_sum);
}

BOOST_AUTO_TEST_CASE(summarise_region_offset_and_length_from_blocks)
{
    const Blocks b{{1000, 100, 2.0, false}, {1100, 100, 2.0, false}, {1200, 50, 2.0, false}};
    const auto r = summarise(b);
    BOOST_REQUIRE_EQUAL(r.size(), 1u);
    BOOST_CHECK_EQUAL(r[0].offset, 1000u);
    BOOST_CHECK_EQUAL(r[0].length, 250u);   // to the end of the last block
}

BOOST_AUTO_TEST_CASE(summarise_overlapping_blocks_region_length_not_double_counted)
{
    // block 4096, stride 1024: offsets 0, 1024, 2048, 3072; covered range 0 .. 7168.
    Blocks b;
    for (std::uint64_t i = 0; i < 4; ++i) b.push_back(BlockResult{i * 1024, 4096, 5.0, false});
    const auto r = summarise(b);
    BOOST_REQUIRE_EQUAL(r.size(), 1u);
    BOOST_CHECK_EQUAL(r[0].offset, 0u);
    BOOST_CHECK_EQUAL(r[0].length, 7168u);
    BOOST_CHECK_NE(r[0].length, 4u * 4096u);
}

BOOST_AUTO_TEST_CASE(summarise_gapped_blocks_stride_greater_than_block)
{
    // block 100, stride 300: gaps are bridged by the covered range, and similar blocks still merge.
    Blocks b{{0, 100, 2.0, false}, {300, 100, 2.1, false}, {600, 100, 7.0, false}, {900, 100, 7.0, false}};
    const auto r = summarise(b);
    BOOST_REQUIRE_EQUAL(r.size(), 2u);
    BOOST_CHECK_EQUAL(r[0].offset, 0u);
    BOOST_CHECK_EQUAL(r[0].length, 400u);   // gap included: 0 .. 400
    BOOST_CHECK_EQUAL(r[1].offset, 600u);
    BOOST_CHECK_EQUAL(r[1].length, 400u);
}

BOOST_AUTO_TEST_CASE(summarise_min_mean_max_correct)
{
    const auto r = summarise(make_blocks({2.0, 2.25, 2.125, 2.5}), 0.5);
    BOOST_REQUIRE_EQUAL(r.size(), 1u);
    BOOST_CHECK_EQUAL(r[0].min, 2.0);
    BOOST_CHECK_EQUAL(r[0].max, 2.5);
    BOOST_CHECK_CLOSE(r[0].mean, (2.0 + 2.25 + 2.125 + 2.5) / 4.0, 1e-12);
    BOOST_CHECK(r[0].min <= r[0].mean && r[0].mean <= r[0].max);
}

BOOST_AUTO_TEST_CASE(summarise_mean_weighting_per_ruling)
{
    // Ruling: weighted by block length. 4096 bytes @ 4.0 and a 1024-byte partial @ 4.125.
    const Blocks b{{0, 4096, 4.0, false}, {4096, 1024, 4.125, true}};
    const auto r = summarise(b);
    BOOST_REQUIRE_EQUAL(r.size(), 1u);
    BOOST_CHECK_CLOSE(r[0].mean, (4.0 * 4096 + 4.125 * 1024) / 5120.0, 1e-12);
    BOOST_CHECK_GT(std::fabs(r[0].mean - 4.0625), 1e-4);   // not the unweighted mean
}

BOOST_AUTO_TEST_CASE(summarise_partial_final_block_handling)
{
    // Ruling: a partial block merges by the same rule and flags its region.
    const Blocks merged{{0, 4096, 4.0, false}, {4096, 100, 4.1, true}};
    auto r = summarise(merged);
    BOOST_REQUIRE_EQUAL(r.size(), 1u);
    BOOST_CHECK(r[0].partial);
    BOOST_CHECK_EQUAL(r[0].length, 4196u);

    const Blocks split{{0, 4096, 4.0, false}, {4096, 100, 7.0, true}};
    r = summarise(split);
    BOOST_REQUIRE_EQUAL(r.size(), 2u);
    BOOST_CHECK(!r[0].partial);
    BOOST_CHECK(r[1].partial);
    BOOST_CHECK_EQUAL(r[1].length, 100u);
}

BOOST_AUTO_TEST_CASE(summarise_input_not_modified)
{
    const Blocks b = make_blocks({1.0, 1.1, 5.0, 5.0, 2.0});
    const Blocks copy = b;
    (void)summarise(b);
    (void)summarise(b, 10.0);
    BOOST_REQUIRE_EQUAL(b.size(), copy.size());
    for (std::size_t i = 0; i < b.size(); ++i) {
        BOOST_CHECK_EQUAL(b[i].offset, copy[i].offset);
        BOOST_CHECK_EQUAL(b[i].length, copy[i].length);
        BOOST_CHECK_EQUAL(b[i].entropy, copy[i].entropy);
        BOOST_CHECK_EQUAL(b[i].partial, copy[i].partial);
    }
}

BOOST_AUTO_TEST_CASE(summarise_deterministic)
{
    std::mt19937 gen(kSeed);
    Blocks b;
    for (std::uint64_t i = 0; i < 500; ++i)
        b.push_back(BlockResult{i * 4096, 4096, static_cast<double>(gen() % 8001) / 1000.0, false});
    const auto a = summarise(b, 0.3);
    const auto c = summarise(b, 0.3);
    BOOST_REQUIRE_EQUAL(a.size(), c.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
        BOOST_CHECK_EQUAL(a[i].offset, c[i].offset);
        BOOST_CHECK_EQUAL(a[i].length, c[i].length);
        BOOST_CHECK_EQUAL(a[i].partial, c[i].partial);
        BOOST_CHECK(std::memcmp(&a[i].min, &c[i].min, sizeof(double)) == 0);
        BOOST_CHECK(std::memcmp(&a[i].mean, &c[i].mean, sizeof(double)) == 0);
        BOOST_CHECK(std::memcmp(&a[i].max, &c[i].max, sizeof(double)) == 0);
    }
}

BOOST_AUTO_TEST_CASE(summarise_random_sequence_invariants)
{
    BOOST_TEST_CONTEXT("seed=" << kSeed)
    {
        std::mt19937 gen(kSeed);
        for (int round = 0; round < 20; ++round) {
            Blocks b;
            double lo = 8.0, hi = 0.0;
            const std::size_t n = 1 + gen() % 300;
            for (std::uint64_t i = 0; i < n; ++i) {
                const double e = static_cast<double>(gen() % 8001) / 1000.0;
                lo = std::min(lo, e);
                hi = std::max(hi, e);
                b.push_back(BlockResult{i * 512, 512, e, false});
            }
            std::size_t prev_count = b.size() + 1;
            for (double tol : {0.0, 0.05, 0.25, 0.5, 1.0, 2.0, 8.5}) {
                const auto r = summarise(b, tol);
                BOOST_CHECK_LE(r.size(), prev_count);   // non-increasing as tolerance grows
                prev_count = r.size();
                std::uint64_t total = 0;
                for (const auto& x : r) {
                    BOOST_CHECK(x.min >= lo && x.max <= hi);
                    BOOST_CHECK(x.min <= x.mean && x.mean <= x.max);
                    total += x.length;
                }
                BOOST_CHECK_EQUAL(total, n * 512u);
            }
        }
    }
}

BOOST_AUTO_TEST_CASE(summarise_three_plateau_fixture_exactly_three_regions)
{
    const auto r = plateau_regions(4096, 4096);
    BOOST_CHECK_EQUAL(r.size(), 3u);
}

BOOST_AUTO_TEST_CASE(summarise_three_plateau_boundaries_within_one_block)
{
    const auto r = plateau_regions(4096, 4096);
    BOOST_REQUIRE_EQUAL(r.size(), 3u);
    const std::uint64_t expect[] = {0, 65536, 131072};
    for (int i = 0; i < 3; ++i) {
        const std::uint64_t d = r[i].offset > expect[i] ? r[i].offset - expect[i] : expect[i] - r[i].offset;
        BOOST_CHECK_LE(d, 4096u);
    }
    BOOST_CHECK_EQUAL(r[2].offset + r[2].length, 196608u);
}

BOOST_AUTO_TEST_CASE(summarise_three_plateau_region_stats)
{
    const auto r = plateau_regions(4096, 4096);
    BOOST_REQUIRE_EQUAL(r.size(), 3u);
    BOOST_CHECK_SMALL(r[0].mean, 0.5);
    BOOST_CHECK_CLOSE(r[1].mean, 8.0, 100.0 * 0.5 / 8.0);
    BOOST_CHECK_CLOSE(r[2].mean, 4.5, 100.0 * 0.5 / 4.5);
    for (const auto& x : r) BOOST_CHECK(!x.partial && !std::signbit(x.min));
}

BOOST_AUTO_TEST_CASE(summarise_three_plateau_overlapping_blocks)
{
    // stride == block/2: windows straddling a boundary have intermediate entropy and may form
    // extra boundary regions, so accept 3 plateau regions plus a few boundary regions; each
    // plateau must still be represented and the whole range covered.
    const auto r = plateau_regions(4096, 2048);
    BOOST_REQUIRE_GE(r.size(), 3u);
    BOOST_CHECK_LE(r.size(), 7u);
    BOOST_CHECK_EQUAL(r.front().offset, 0u);
    BOOST_CHECK_SMALL(r.front().mean, 0.5);
    BOOST_CHECK_CLOSE(r.back().mean, 4.5, 100.0 * 0.5 / 4.5);
    BOOST_CHECK_EQUAL(r.back().offset + r.back().length, 196608u);
    bool has_random = false;
    for (const auto& x : r) has_random = has_random || x.mean > 7.5;
    BOOST_CHECK(has_random);
}

// region_class_field_pending: enabled by story 04.4; it lives in test_classifier.cpp.
