// Story 03.1: block (sliding-window) entropy in the library.
//
// Test classification (unit tests; boundary: entropy::block_entropy / block_entropy_file, temp files):
//  - block_options_defaults, block_entropy_empty/size_*/exact_multiple/partial_*/offsets_*/
//    stride_greater_*: normal + edge for the tail rule (status.md "Rulings"). On failure first
//    check the tail logic in BlockEngine::finish() (entropy/src/block_entropy.cpp).
//  - *_zero_*_rejected: invalid input, std::invalid_argument in both variants.
//  - *_rolling_*, *_overlap_path_*, *_no_entropy_drift_*: regression/accuracy of the integer-count
//    rolling window (BlockEngine::feed_rolling). On failure first check ring_ indexing and
//    ByteHistogram::remove.
//  - *_three_plateau_*, *_straddling_*: end-to-end behaviour on a 0 / random / text fixture.
//  - block_entropy_file_*: integration with temp files; chunk boundaries, I/O errors, cancel,
//    progress. On failure first check how feed() carries window state across chunks.
//  - header_block_entropy_compiles_standalone: build check registered in tests/CMakeLists.txt.
//  - All randomised data uses a fixed seed (kSeed), printed in every failure message.

#include <boost/test/unit_test.hpp>

#include <entropy/block_entropy.h>
#include <entropy/byte_histogram.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

using entropy::BlockOptions;
using entropy::BlockResult;
using entropy::BlockScanResult;
using entropy::ByteHistogram;
using entropy::ScanOptions;
using entropy::ScanStatus;
using Bytes = std::vector<std::uint8_t>;

constexpr std::uint32_t kSeed = 20261112u;

#define SEED_MSG "(seed=" << kSeed << ")"

Bytes random_bytes(std::size_t n, std::uint32_t seed = kSeed)
{
    std::mt19937 gen(seed);
    Bytes v(n);
    for (auto& b : v) b = static_cast<std::uint8_t>(gen() & 0xFFu);
    return v;
}

/// ASCII "text": 23 equiprobable symbols => about 4.52 bits/byte.
Bytes text_bytes(std::size_t n)
{
    static const char alphabet[] = "etaoinshrdlucmfwypvbgkq";   // 23 symbols
    std::mt19937 gen(kSeed + 1);
    Bytes v(n);
    for (auto& b : v) b = static_cast<std::uint8_t>(alphabet[gen() % 23]);
    return v;
}

Bytes three_plateau()
{
    Bytes v(65536, 0);
    const Bytes r = random_bytes(65536);
    const Bytes t = text_bytes(65536);
    v.insert(v.end(), r.begin(), r.end());
    v.insert(v.end(), t.begin(), t.end());
    return v;
}

/// Skewed: long runs plus a two-symbol stretch, so bins empty and refill.
Bytes skewed_bytes(std::size_t n)
{
    std::mt19937 gen(kSeed + 2);
    Bytes v;
    v.reserve(n);
    while (v.size() < n) {
        const std::size_t run = 1 + gen() % 700;
        const int mode = static_cast<int>(gen() % 3);
        for (std::size_t i = 0; i < run && v.size() < n; ++i) {
            if (mode == 0) v.push_back(static_cast<std::uint8_t>(gen() % 5 + 7));
            else if (mode == 1) v.push_back(static_cast<std::uint8_t>((gen() & 1u) ? 'a' : 'b'));
            else v.push_back(static_cast<std::uint8_t>(0xEE));
        }
    }
    return v;
}

double ref_entropy(const Bytes& v, std::uint64_t off, std::uint64_t len)
{
    ByteHistogram h;
    h.update(v.data() + off, static_cast<std::size_t>(len));
    return h.entropy();
}

std::vector<BlockResult> run(const Bytes& v, std::size_t block, std::size_t stride)
{
    BlockOptions o;
    o.block_size = block;
    o.stride = stride;
    return entropy::block_entropy(v.data(), v.size(), o);
}

BlockOptions opts(std::size_t block, std::size_t stride)
{
    BlockOptions o;
    o.block_size = block;
    o.stride = stride;
    return o;
}

bool same_blocks(const std::vector<BlockResult>& a, const std::vector<BlockResult>& b)
{
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].offset != b[i].offset || a[i].length != b[i].length ||
            a[i].partial != b[i].partial || !(a[i].entropy == b[i].entropy)) {
            return false;
        }
    }
    return true;
}

/// Temp file removed on destruction; names are unique per object.
class TempFile {
public:
    explicit TempFile(const Bytes& bytes)
    {
        static std::atomic<int> counter{0};
        path_ = fs::temp_directory_path() /
                ("entropy_block_" + std::to_string(counter.fetch_add(1)) + "_" +
                 std::to_string(bytes.size()) + ".bin");
        std::ofstream out(path_, std::ios::binary | std::ios::trunc);
        if (!bytes.empty()) {
            out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        }
    }
    ~TempFile()
    {
        std::error_code ec;
        fs::permissions(path_, fs::perms::owner_all, fs::perm_options::add, ec);
        fs::remove(path_, ec);
    }
    TempFile(const TempFile&) = delete;
    TempFile& operator=(const TempFile&) = delete;
    std::string path() const { return path_.string(); }
private:
    fs::path path_;
};

ScanOptions chunked(std::size_t chunk)
{
    ScanOptions s;
    s.chunk_size = chunk;
    return s;
}

BlockScanResult file_run(const Bytes& v, const BlockOptions& o, const ScanOptions& s = ScanOptions())
{
    TempFile f(v);
    return entropy::block_entropy_file(f.path(), o, s);
}

} // namespace

BOOST_AUTO_TEST_CASE(block_options_defaults)
{
    const BlockOptions o;
    BOOST_CHECK_EQUAL(o.block_size, 4096u);
    BOOST_CHECK_EQUAL(o.stride, 4096u);
}

BOOST_AUTO_TEST_CASE(block_entropy_empty_input_returns_no_blocks)
{
    BOOST_CHECK(entropy::block_entropy(nullptr, 0, BlockOptions()).empty());
    const Bytes empty;
    BOOST_CHECK(entropy::block_entropy(empty.data(), 0, opts(8, 3)).empty());
}

BOOST_AUTO_TEST_CASE(block_entropy_size_below_block_size_single_partial_block)
{
    const Bytes v = random_bytes(1000);
    const auto b = run(v, 4096, 4096);
    BOOST_REQUIRE_EQUAL(b.size(), 1u);
    BOOST_CHECK_EQUAL(b[0].offset, 0u);
    BOOST_CHECK_EQUAL(b[0].length, 1000u);
    BOOST_CHECK(b[0].partial);
    BOOST_CHECK_EQUAL(b[0].entropy, ref_entropy(v, 0, v.size()));
    const auto one = run(Bytes{42}, 4096, 4096);
    BOOST_REQUIRE_EQUAL(one.size(), 1u);
    BOOST_CHECK(one[0].partial);
    BOOST_CHECK_EQUAL(one[0].length, 1u);
}

BOOST_AUTO_TEST_CASE(block_entropy_size_equals_block_size_single_full_block)
{
    const Bytes v = random_bytes(4096);
    for (std::size_t stride : {std::size_t{4096}, std::size_t{1000}, std::size_t{8000}}) {
        const auto b = run(v, 4096, stride);
        BOOST_TEST_CONTEXT("stride " << stride) BOOST_REQUIRE_EQUAL(b.size(), 1u);
        BOOST_CHECK(!b[0].partial);
        BOOST_CHECK_EQUAL(b[0].length, 4096u);
        BOOST_CHECK_EQUAL(b[0].entropy, ref_entropy(v, 0, 4096));
    }
}

BOOST_AUTO_TEST_CASE(block_entropy_exact_multiple_has_no_partial_block)
{
    const Bytes v = random_bytes(5 * 512);
    const auto b = run(v, 512, 512);
    BOOST_REQUIRE_EQUAL(b.size(), 5u);
    for (const auto& r : b) {
        BOOST_CHECK(!r.partial);
        BOOST_CHECK_EQUAL(r.length, 512u);
    }
}

BOOST_AUTO_TEST_CASE(block_entropy_partial_final_block_flagged_with_true_length)
{
    const Bytes v = random_bytes(5 * 512 + 77, kSeed + 9);
    const auto b = run(v, 512, 512);
    BOOST_REQUIRE_EQUAL(b.size(), 6u);
    for (std::size_t i = 0; i < 5; ++i) BOOST_CHECK(!b[i].partial);
    BOOST_CHECK(b[5].partial);
    BOOST_CHECK_EQUAL(b[5].length, 77u);
    BOOST_CHECK_EQUAL(b[5].offset, 5u * 512u);
    BOOST_CHECK_EQUAL(b[5].entropy, ref_entropy(v, 5 * 512, 77));
}

BOOST_AUTO_TEST_CASE(block_entropy_offsets_advance_by_stride)
{
    const Bytes v = random_bytes(3000);
    for (auto bs : {std::pair<std::size_t, std::size_t>{100, 100}, {100, 30}, {100, 1}, {100, 250}}) {
        const auto b = run(v, bs.first, bs.second);
        BOOST_REQUIRE(!b.empty());
        for (std::size_t i = 0; i < b.size(); ++i) {
            BOOST_CHECK_EQUAL(b[i].offset, static_cast<std::uint64_t>(i) * bs.second);
        }
    }
}

BOOST_AUTO_TEST_CASE(block_entropy_stride_greater_than_block_size_skips_gaps)
{
    const Bytes v = random_bytes(10000);
    const auto b = run(v, 100, 350);
    BOOST_REQUIRE(!b.empty());
    for (const auto& r : b) {
        const std::uint64_t len = r.partial ? r.length : 100u;
        BOOST_CHECK_EQUAL(r.length, len);
        BOOST_TEST_CONTEXT(SEED_MSG) BOOST_CHECK_EQUAL(r.entropy, ref_entropy(v, r.offset, r.length));
    }
    // gap bytes must not leak in: a buffer that is 0xFF in gaps and random in blocks
    Bytes w(10000, 0xFF);
    for (std::size_t i = 0; i < w.size(); ++i) {
        if (i % 350 < 100) w[i] = v[i];
    }
    const auto c = run(w, 100, 350);
    BOOST_CHECK(same_blocks(b, c));
}

BOOST_AUTO_TEST_CASE(block_entropy_stride_greater_than_block_size_tail_shorter_than_gap)
{
    // block 100, stride 300, last full block [300,400); gap = 200.
    // Tail length t after it: next block starts at 600 = 400 + 200; it starts before EOF iff t > 200.
    for (std::size_t tail : {std::size_t{1}, std::size_t{199}, std::size_t{200}}) {
        const Bytes v = random_bytes(400 + tail);
        const auto b = run(v, 100, 300);
        BOOST_TEST_CONTEXT("tail " << tail << " (no extra block)") BOOST_CHECK_EQUAL(b.size(), 2u);
        BOOST_CHECK(!b.back().partial);
    }
    for (std::size_t tail : {std::size_t{201}, std::size_t{250}}) {
        const Bytes v = random_bytes(400 + tail);
        const auto b = run(v, 100, 300);
        BOOST_TEST_CONTEXT("tail " << tail) BOOST_REQUIRE_EQUAL(b.size(), 3u);
        BOOST_CHECK(b[2].partial);
        BOOST_CHECK_EQUAL(b[2].offset, 600u);
        BOOST_CHECK_EQUAL(b[2].length, tail - 200u);
    }
}

BOOST_AUTO_TEST_CASE(block_entropy_zero_block_size_rejected)
{
    const Bytes v = random_bytes(100);
    BOOST_CHECK_THROW(entropy::block_entropy(v.data(), v.size(), opts(0, 10)), std::invalid_argument);
    BOOST_CHECK_THROW(entropy::block_entropy(nullptr, 0, opts(0, 10)), std::invalid_argument);
    BOOST_CHECK_THROW(entropy::block_entropy_file("does_not_matter", opts(0, 10)), std::invalid_argument);
}

BOOST_AUTO_TEST_CASE(block_entropy_zero_stride_rejected)
{
    const Bytes v = random_bytes(100);
    BOOST_CHECK_THROW(entropy::block_entropy(v.data(), v.size(), opts(10, 0)), std::invalid_argument);
    BOOST_CHECK_THROW(entropy::block_entropy(nullptr, 0, opts(10, 0)), std::invalid_argument);
    BOOST_CHECK_THROW(entropy::block_entropy_file("does_not_matter", opts(10, 0)), std::invalid_argument);
}

BOOST_AUTO_TEST_CASE(block_entropy_nonoverlapping_matches_per_block_histogram)
{
    const Bytes v = random_bytes(4096 * 7 + 123);
    const auto b = run(v, 4096, 4096);
    BOOST_REQUIRE_EQUAL(b.size(), 8u);
    for (const auto& r : b) {
        BOOST_TEST_CONTEXT(SEED_MSG) BOOST_CHECK_EQUAL(r.entropy, ref_entropy(v, r.offset, r.length));
    }
}

namespace {
void check_rolling_against_recompute(const Bytes& v, std::size_t block, std::size_t stride)
{
    const auto b = run(v, block, stride);
    BOOST_REQUIRE(!b.empty());
    for (const auto& r : b) {
        BOOST_CHECK_SMALL(r.entropy - ref_entropy(v, r.offset, r.length), 1e-12);
        if (!r.partial) BOOST_CHECK_EQUAL(r.length, block);
    }
}
} // namespace

BOOST_AUTO_TEST_CASE(block_entropy_rolling_equals_recompute_random)
{
    const Bytes v = random_bytes(6000);
    for (std::size_t stride : {std::size_t{1}, std::size_t{7}, std::size_t{128}, std::size_t{255}}) {
        BOOST_TEST_CONTEXT("stride " << stride << " " << SEED_MSG) { check_rolling_against_recompute(v, 256, stride); }
    }
}

BOOST_AUTO_TEST_CASE(block_entropy_rolling_equals_recompute_skewed_data)
{
    const Bytes v = skewed_bytes(8000);
    for (std::size_t stride : {std::size_t{1}, std::size_t{7}, std::size_t{128}, std::size_t{255}}) {
        BOOST_TEST_CONTEXT("stride " << stride << " " << SEED_MSG) { check_rolling_against_recompute(v, 256, stride); }
    }
    const Bytes zeros(3000, 0);
    check_rolling_against_recompute(zeros, 100, 3);
    for (const auto& r : run(zeros, 100, 3)) BOOST_CHECK_EQUAL(r.entropy, 0.0);
}

BOOST_AUTO_TEST_CASE(block_entropy_overlap_path_agrees_with_nonoverlap_when_stride_equals_block)
{
    for (std::size_t n : {std::size_t{0}, std::size_t{5}, std::size_t{64}, std::size_t{640}, std::size_t{999}}) {
        const Bytes v = random_bytes(n);
        const auto reset = run(v, 64, 64);
        const auto rolled = entropy::detail::block_entropy_rolling(v.data(), v.size(), opts(64, 64));
        BOOST_TEST_CONTEXT("n=" << n << " " << SEED_MSG) BOOST_CHECK(same_blocks(reset, rolled));
    }
    const Bytes v = random_bytes(3000);
    BOOST_CHECK(same_blocks(run(v, 64, 100),
                            entropy::detail::block_entropy_rolling(v.data(), v.size(), opts(64, 100))));
}

BOOST_AUTO_TEST_CASE(block_entropy_no_entropy_drift_on_long_input)
{
    const std::size_t n = 2u * 1024u * 1024u;
    const Bytes v = random_bytes(n);
    const auto b = run(v, 4096, 1);
    BOOST_REQUIRE_EQUAL(b.size(), n - 4096 + 1);   // every start with a full window; no uncovered tail
    BOOST_CHECK(!b.back().partial);
    auto check = [&](std::size_t i) {
        BOOST_CHECK_SMALL(b[i].entropy - ref_entropy(v, b[i].offset, b[i].length), 1e-12);
    };
    for (std::size_t i = b.size() - 20; i < b.size(); ++i) check(i);
    for (std::size_t i = 0; i < b.size(); i += 50021) check(i);
}

BOOST_AUTO_TEST_CASE(block_entropy_entropy_in_valid_range)
{
    const Bytes inputs[] = {Bytes(5000, 0), random_bytes(5000), skewed_bytes(5000), Bytes{7}, three_plateau()};
    for (const auto& v : inputs) {
        for (auto bs : {std::pair<std::size_t, std::size_t>{512, 512}, {512, 100}, {512, 900}}) {
            for (const auto& r : run(v, bs.first, bs.second)) {
                BOOST_CHECK(r.entropy >= 0.0 && r.entropy <= 8.0);
                BOOST_CHECK(!std::signbit(r.entropy));
                BOOST_CHECK(!std::isnan(r.entropy));
            }
        }
    }
}

BOOST_AUTO_TEST_CASE(block_entropy_three_plateau_fixture)
{
    const Bytes v = three_plateau();
    const auto b = run(v, 4096, 4096);
    BOOST_REQUIRE_EQUAL(b.size(), 48u);
    for (const auto& r : b) {
        BOOST_CHECK(!r.partial);
        if (r.offset + r.length <= 65536) {
            BOOST_CHECK_SMALL(r.entropy, 1e-12);
        }
        else if (r.offset >= 131072) {
            BOOST_CHECK_CLOSE(r.entropy, 4.5, 11.0);   // +-0.5 bits
        }
        else if (r.offset >= 65536 && r.offset + r.length <= 131072) {
            BOOST_CHECK_GT(r.entropy, 7.9);
        }
    }
    // Unaligned geometry: transitions located within one block of the true boundaries.
    const auto u = run(v, 4096, 1000);
    std::uint64_t last_zero_end = 0, first_random = UINT64_MAX, last_random_end = 0, first_text = UINT64_MAX;
    for (const auto& r : u) {
        if (r.partial) continue;
        if (r.entropy < 0.01) last_zero_end = std::max<std::uint64_t>(last_zero_end, r.offset + r.length);
        if (r.entropy > 7.9) {
            first_random = std::min(first_random, r.offset);
            last_random_end = std::max<std::uint64_t>(last_random_end, r.offset + r.length);
        }
        if (r.entropy > 4.0 && r.entropy < 5.0) first_text = std::min(first_text, r.offset);
    }
    auto within = [](std::uint64_t a, std::uint64_t b) { return (a > b ? a - b : b - a) <= 4096; };
    BOOST_CHECK(within(last_zero_end, 65536));
    BOOST_CHECK(within(first_random, 65536));
    BOOST_CHECK(within(last_random_end, 131072));
    BOOST_CHECK(within(first_text, 131072));
}

BOOST_AUTO_TEST_CASE(block_entropy_block_straddling_boundary_is_intermediate)
{
    const Bytes v = three_plateau();
    const auto b = run(v, 4096, 1024);
    bool saw0 = false, saw1 = false;
    for (const auto& r : b) {
        if (r.offset < 65536 && r.offset + r.length > 65536) {            // zeros | random
            BOOST_CHECK_GT(r.entropy, 0.0);
            BOOST_CHECK_LT(r.entropy, 7.9);
            saw0 = true;
        }
        if (r.offset < 131072 && r.offset + r.length > 131072) {          // random | text
            BOOST_CHECK_GT(r.entropy, 4.0);
            BOOST_CHECK_LT(r.entropy, 8.0);
            saw1 = true;
        }
    }
    BOOST_CHECK(saw0 && saw1);
}

BOOST_AUTO_TEST_CASE(block_entropy_does_not_modify_input)
{
    const Bytes v = random_bytes(5000);
    const Bytes copy = v;
    const auto a = run(v, 256, 100);
    const auto b = run(v, 256, 100);
    BOOST_CHECK(v == copy);
    BOOST_CHECK(same_blocks(a, b));
}

BOOST_AUTO_TEST_CASE(block_entropy_file_matches_buffer_all_fixtures)
{
    const std::vector<Bytes> fixtures = {Bytes{}, Bytes{9}, random_bytes(100), random_bytes(256),
                                         random_bytes(256 * 5 + 17), random_bytes(3000), three_plateau()};
    for (const auto& v : fixtures) {
        for (auto bs : {std::pair<std::size_t, std::size_t>{256, 256}, {256, 100}, {256, 700}}) {
            const auto expect = run(v, bs.first, bs.second);
            const auto got = file_run(v, opts(bs.first, bs.second), chunked(1000));
            BOOST_REQUIRE(got.status == ScanStatus::Ok);
            BOOST_TEST_CONTEXT("size " << v.size() << " block " << bs.first << " stride " << bs.second)
                BOOST_CHECK(same_blocks(expect, got.blocks));
        }
    }
}

BOOST_AUTO_TEST_CASE(block_entropy_file_tiny_chunks_match_buffer)
{
    const Bytes v = random_bytes(1500);
    const TempFile f(v);
    for (auto bs : {std::pair<std::size_t, std::size_t>{64, 64}, {64, 20}, {64, 150}}) {
        const auto expect = run(v, bs.first, bs.second);
        for (std::size_t chunk : {std::size_t{1}, std::size_t{2}, std::size_t{3}, std::size_t{7}, std::size_t{63},
                                  std::size_t{64}, std::size_t{65}, std::size_t{101}}) {
            const auto got = entropy::block_entropy_file(f.path(), opts(bs.first, bs.second), chunked(chunk));
            BOOST_REQUIRE(got.status == ScanStatus::Ok);
            BOOST_TEST_CONTEXT("chunk " << chunk << " stride " << bs.second << " " << SEED_MSG)
                BOOST_CHECK(same_blocks(expect, got.blocks));
        }
    }
}

BOOST_AUTO_TEST_CASE(block_entropy_file_chunk_smaller_than_stride_gap)
{
    const Bytes v = random_bytes(5000);
    const auto expect = run(v, 50, 500);       // gap 450 bytes
    const auto got = file_run(v, opts(50, 500), chunked(13));
    BOOST_REQUIRE(got.status == ScanStatus::Ok);
    BOOST_CHECK(same_blocks(expect, got.blocks));
    for (std::size_t i = 0; i < got.blocks.size(); ++i) {
        BOOST_CHECK_EQUAL(got.blocks[i].offset, i * 500u);
    }
}

BOOST_AUTO_TEST_CASE(block_entropy_file_window_straddles_chunk_boundary)
{
    const Bytes v = random_bytes(2000);
    for (auto bs : {std::pair<std::size_t, std::size_t>{100, 100}, {100, 30}}) {
        const auto expect = run(v, bs.first, bs.second);
        const auto got = file_run(v, opts(bs.first, bs.second), chunked(64));   // blocks cross 64-byte chunks
        BOOST_REQUIRE(got.status == ScanStatus::Ok);
        BOOST_CHECK_EQUAL(got.blocks.size(), expect.size());
        BOOST_CHECK(same_blocks(expect, got.blocks));
    }
}

BOOST_AUTO_TEST_CASE(block_entropy_file_empty_file_returns_no_blocks_ok)
{
    const auto got = file_run(Bytes{}, BlockOptions());
    BOOST_CHECK(got.status == ScanStatus::Ok);
    BOOST_CHECK(got.blocks.empty());
}

BOOST_AUTO_TEST_CASE(block_entropy_file_partial_final_block_across_chunks)
{
    const Bytes v = random_bytes(1000 + 37);
    const auto got = file_run(v, opts(100, 100), chunked(256));
    BOOST_REQUIRE(got.status == ScanStatus::Ok);
    BOOST_REQUIRE_EQUAL(got.blocks.size(), 11u);
    BOOST_CHECK(got.blocks.back().partial);
    BOOST_CHECK_EQUAL(got.blocks.back().length, 37u);
    BOOST_CHECK_EQUAL(got.blocks.back().entropy, ref_entropy(v, 1000, 37));
}

BOOST_AUTO_TEST_CASE(block_entropy_file_missing_file_reports_error)
{
    const auto missing = (fs::temp_directory_path() / "entropy_block_definitely_missing.bin").string();
    const auto got = entropy::block_entropy_file(missing, BlockOptions());
    BOOST_CHECK(got.status == ScanStatus::IoError);
    BOOST_CHECK(got.blocks.empty());
}

BOOST_AUTO_TEST_CASE(block_entropy_file_unreadable_file_reports_error)
{
#if defined(_WIN32)
    BOOST_TEST_MESSAGE("skipped: POSIX permissions only");
#else
    if (geteuid() == 0) {
        BOOST_TEST_MESSAGE("skipped: running as root");
        return;
    }
    TempFile f(random_bytes(100));
    fs::permissions(f.path(), fs::perms::none);
    const auto got = entropy::block_entropy_file(f.path(), BlockOptions());
    BOOST_CHECK(got.status == ScanStatus::IoError);
    BOOST_CHECK(got.blocks.empty());
#endif
}

BOOST_AUTO_TEST_CASE(block_entropy_file_zero_sizes_rejected)
{
    const auto missing = (fs::temp_directory_path() / "entropy_block_never_opened.bin").string();
    // Rejected even though the file does not exist: validation precedes any file access.
    BOOST_CHECK_THROW(entropy::block_entropy_file(missing, opts(0, 4096)), std::invalid_argument);
    BOOST_CHECK_THROW(entropy::block_entropy_file(missing, opts(4096, 0)), std::invalid_argument);
}

BOOST_AUTO_TEST_CASE(block_entropy_file_cancel_preset_returns_cancelled)
{
    ScanOptions s;
    s.cancel = std::make_shared<std::atomic<bool>>(true);
    const auto got = file_run(random_bytes(10000), opts(100, 100), s);
    BOOST_CHECK(got.status == ScanStatus::Cancelled);
    BOOST_CHECK(got.blocks.empty());
}

BOOST_AUTO_TEST_CASE(block_entropy_file_cancel_during_scan_returns_cancelled_no_partial_result)
{
    ScanOptions s;
    s.chunk_size = 1000;
    s.cancel = std::make_shared<std::atomic<bool>>(false);
    auto flag = s.cancel;
    s.progress = [flag](std::uint64_t done, std::uint64_t) {
        if (done >= 3000) flag->store(true);
    };
    const auto got = file_run(random_bytes(20000), opts(100, 100), s);
    BOOST_CHECK(got.status == ScanStatus::Cancelled);
    BOOST_CHECK(got.blocks.empty());
}

BOOST_AUTO_TEST_CASE(block_entropy_file_progress_monotonic_and_bounded)
{
    const std::size_t size = 10000, chunk = 1500;
    std::uint64_t last = 0, calls = 0;
    bool ok = true;
    ScanOptions s;
    s.chunk_size = chunk;
    s.progress = [&](std::uint64_t done, std::uint64_t total) {
        ++calls;
        if (done < last || done > total || total != size) ok = false;
        last = done;
    };
    const auto got = file_run(random_bytes(size), opts(256, 100), s);
    BOOST_CHECK(got.status == ScanStatus::Ok);
    BOOST_CHECK(ok);
    BOOST_CHECK_LE(calls, (size + chunk - 1) / chunk);
    BOOST_CHECK_EQUAL(last, size);
}

BOOST_AUTO_TEST_CASE(block_entropy_file_without_progress_or_cancel_works)
{
    const Bytes v = random_bytes(10000);
    const auto got = file_run(v, BlockOptions());
    BOOST_REQUIRE(got.status == ScanStatus::Ok);
    BOOST_CHECK(same_blocks(got.blocks, run(v, 4096, 4096)));
}

BOOST_AUTO_TEST_CASE(block_entropy_file_large_random_multi_chunk_matches_buffer)
{
    const Bytes v = random_bytes(3u * 1024u * 1024u + 12345u);
    const TempFile f(v);
    for (auto bs : {std::pair<std::size_t, std::size_t>{4096, 4096}, {65536, 16384}}) {
        const auto got = entropy::block_entropy_file(f.path(), opts(bs.first, bs.second));   // default 1 MiB chunks
        BOOST_REQUIRE(got.status == ScanStatus::Ok);
        BOOST_TEST_CONTEXT(SEED_MSG) BOOST_CHECK(same_blocks(run(v, bs.first, bs.second), got.blocks));
    }
}
