// Story 02.2: chunked file reader with cancellation and progress.
//
// Test classification (unit tests unless noted; boundary: entropy::scan_file + temp files):
//  - scan_options_defaults / header standalone (build check in CMake): normal.
//  - scan_file_*: normal/edge/invalid (missing file, directory). On failure first check
//    the chunk loop in entropy/src/file_scanner.cpp (gcount handling at EOF).
//  - progress_*: boundary; bound is ceil(size/chunk)+1 (see status.md ambiguity; the
//    implementation emits at most ceil(size/chunk)). On failure first check that progress is
//    called per chunk and not per byte.
//  - cancel_*: normal/edge; no partial result is exposed on cancel.
//  - deprecated_*: regression of the thin forwards. interrupt() sets a process-wide sticky
//    flag, so that test lives in test_deprecated_api.cpp, registered last, and ctest runs
//    every case in its own process.
//  - sigint_handler_sets_shared_flag_posix: integration with the OS signal facility (POSIX).
//  - Manual (not CI): bench_scan_1gib_under_2s and manual_ctrl_c_exits_130_within_200ms,
//    see docs/roadmap/0002-histogram-streaming-api/status.md.
//  - Randomised content uses a fixed seed (kSeed), printed in every failure message.

#include <boost/test/unit_test.hpp>

#include <entropy/byte_histogram.h>
#include <entropy/file_scanner.h>
#include <entropy_calculator/cancel_handler.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <type_traits>
#include <vector>

#if !defined(_WIN32)
#include <csignal>
#endif

namespace fs = std::filesystem;

namespace {

using entropy::ByteHistogram;
using entropy::ScanOptions;
using entropy::ScanResult;
using entropy::ScanStatus;

/// Fixed seed; printed on failure.
constexpr std::uint32_t kSeed = 20261111u;

std::vector<std::uint8_t> random_bytes(std::size_t n)
{
    std::mt19937 gen(kSeed);
    std::vector<std::uint8_t> v(n);
    for (auto& b : v) b = static_cast<std::uint8_t>(gen() & 0xFFu);
    return v;
}

/// Temp file removed on destruction.
class TempFile {
public:
    TempFile(const std::vector<std::uint8_t>& bytes, const std::string& tag)
        : path_(fs::temp_directory_path() / ("entropy_scan_" + tag + "_" + std::to_string(bytes.size()) + ".bin"))
    {
        std::ofstream out(path_, std::ios::binary | std::ios::trunc);
        if (!bytes.empty()) {
            out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        }
    }
    ~TempFile() { std::error_code ec; fs::remove(path_, ec); }
    TempFile(const TempFile&) = delete;
    TempFile& operator=(const TempFile&) = delete;
    std::string path() const { return path_.string(); }
private:
    fs::path path_;
};

ByteHistogram hist_of(const std::vector<std::uint8_t>& v)
{
    ByteHistogram h;
    h.update(v.data(), v.size());
    return h;
}

bool same(const ByteHistogram& a, const ByteHistogram& b)
{
    if (a.total() != b.total()) return false;
    for (int i = 0; i < 256; ++i) {
        if (a.count(static_cast<std::uint8_t>(i)) != b.count(static_cast<std::uint8_t>(i))) return false;
    }
    return true;
}

ScanOptions small_chunk(std::size_t chunk)
{
    ScanOptions o;
    o.chunk_size = chunk;
    return o;
}

std::uint64_t ceil_div(std::uint64_t a, std::uint64_t b) { return (a + b - 1) / b; }

constexpr std::size_t kChunk = 4096;

} // namespace

BOOST_AUTO_TEST_CASE(scan_options_defaults)
{
    const ScanOptions o;
    BOOST_CHECK(!o.progress);
    BOOST_CHECK(o.cancel == nullptr);
    BOOST_CHECK_EQUAL(o.chunk_size, std::size_t{1} << 20);
}

BOOST_AUTO_TEST_CASE(scan_file_chunk_boundary_sizes_match_buffer)
{
    for (std::size_t n : {std::size_t{0}, std::size_t{1}, kChunk - 1, kChunk, kChunk + 1}) {
        const auto bytes = random_bytes(n);
        TempFile f(bytes, "boundary");
        const ScanResult r = entropy::scan_file(f.path(), small_chunk(kChunk));
        BOOST_CHECK_MESSAGE(r.status == ScanStatus::Ok, "size=" << n << " seed=" << kSeed);
        BOOST_CHECK_MESSAGE(same(r.histogram, hist_of(bytes)), "size=" << n << " seed=" << kSeed);
        BOOST_CHECK_EQUAL(r.bytes_read, n);
    }
}

BOOST_AUTO_TEST_CASE(scan_file_multi_chunk_random_matches_buffer)
{
    const auto bytes = random_bytes(kChunk * 7 + 123);
    TempFile f(bytes, "multi");
    const ScanResult r = entropy::scan_file(f.path(), small_chunk(kChunk));
    BOOST_REQUIRE_MESSAGE(r.status == ScanStatus::Ok, "seed=" << kSeed);
    for (int i = 0; i < 256; ++i) {
        const auto b = static_cast<std::uint8_t>(i);
        BOOST_CHECK_MESSAGE(r.histogram.count(b) == hist_of(bytes).count(b), "byte=" << i << " seed=" << kSeed);
    }
}

BOOST_AUTO_TEST_CASE(scan_file_empty_file_status_ok_and_total_zero)
{
    TempFile f({}, "empty");
    const ScanResult r = entropy::scan_file(f.path());
    BOOST_CHECK(r.status == ScanStatus::Ok);
    BOOST_CHECK_EQUAL(r.histogram.total(), 0u);
}

BOOST_AUTO_TEST_CASE(scan_file_missing_file_reports_error)
{
    const std::string missing = (fs::temp_directory_path() / "entropy_scan_does_not_exist.bin").string();
    const ScanResult r = entropy::scan_file(missing);
    BOOST_CHECK(r.status == ScanStatus::IoError);
    BOOST_CHECK(r.status != ScanStatus::Cancelled);
    BOOST_CHECK_EQUAL(r.histogram.total(), 0u);
}

BOOST_AUTO_TEST_CASE(scan_file_directory_reports_error)
{
    const ScanResult r = entropy::scan_file(fs::temp_directory_path().string());
    BOOST_CHECK(r.status == ScanStatus::IoError);
}

BOOST_AUTO_TEST_CASE(scan_file_without_uint8_codecvt)
{
    // The scanner reads via std::ifstream into std::vector<uint8_t>; this TU never includes
    // uint8_codecvt.h nor imbues any facet, and all 256 byte values (incl. CR/LF/Ctrl-Z) survive.
    std::vector<std::uint8_t> bytes;
    for (int i = 0; i < 256; ++i) bytes.push_back(static_cast<std::uint8_t>(i));
    for (std::uint8_t b : {0x0D, 0x0A, 0x1A, 0x00}) bytes.push_back(b);
    TempFile f(bytes, "nocodecvt");
    const ScanResult r = entropy::scan_file(f.path(), small_chunk(100));
    BOOST_REQUIRE(r.status == ScanStatus::Ok);
    BOOST_CHECK(same(r.histogram, hist_of(bytes)));
}

BOOST_AUTO_TEST_CASE(progress_called_at_most_ceil_size_over_chunk_plus_one)
{
    for (std::size_t n : {std::size_t{0}, std::size_t{1}, kChunk - 1, kChunk, kChunk + 1, kChunk * 9 + 5}) {
        TempFile f(random_bytes(n), "progcount");
        std::uint64_t calls = 0;
        ScanOptions o = small_chunk(kChunk);
        o.progress = [&calls](std::uint64_t, std::uint64_t) { ++calls; };
        const ScanResult r = entropy::scan_file(f.path(), o);
        BOOST_CHECK(r.status == ScanStatus::Ok);
        BOOST_CHECK_MESSAGE(calls <= ceil_div(n, kChunk) + 1, "size=" << n << " calls=" << calls);
    }
}

BOOST_AUTO_TEST_CASE(progress_not_called_per_byte)
{
    const std::size_t n = 256 * 1024;
    TempFile f(random_bytes(n), "perbyte");
    std::uint64_t calls = 0;
    ScanOptions o = small_chunk(kChunk);
    o.progress = [&calls](std::uint64_t, std::uint64_t) { ++calls; };
    BOOST_REQUIRE(entropy::scan_file(f.path(), o).status == ScanStatus::Ok);
    BOOST_CHECK_MESSAGE(calls * 100 < n, "calls=" << calls << " bytes=" << n);
}

BOOST_AUTO_TEST_CASE(progress_reports_monotonic_bytes_done_and_total)
{
    const std::size_t n = kChunk * 5 + 17;
    TempFile f(random_bytes(n), "progmono");
    std::uint64_t last = 0;
    bool ok = true;
    ScanOptions o = small_chunk(kChunk);
    o.progress = [&](std::uint64_t done, std::uint64_t total) {
        if (done < last || done > total || total != n) ok = false;
        last = done;
    };
    BOOST_REQUIRE(entropy::scan_file(f.path(), o).status == ScanStatus::Ok);
    BOOST_CHECK(ok);
    BOOST_CHECK_EQUAL(last, n);
}

BOOST_AUTO_TEST_CASE(scan_without_progress_or_cancel_works)
{
    const auto bytes = random_bytes(kChunk + 3);
    TempFile f(bytes, "nullopts");
    ScanOptions o;   // empty progress, null cancel
    o.chunk_size = kChunk;
    const ScanResult r = entropy::scan_file(f.path(), o);
    BOOST_CHECK(r.status == ScanStatus::Ok);
    BOOST_CHECK(same(r.histogram, hist_of(bytes)));
}

BOOST_AUTO_TEST_CASE(scan_chunk_size_zero_uses_default)
{
    const auto bytes = random_bytes(1000);
    TempFile f(bytes, "chunk0");
    const ScanResult r = entropy::scan_file(f.path(), small_chunk(0));
    BOOST_CHECK(r.status == ScanStatus::Ok);
    BOOST_CHECK(same(r.histogram, hist_of(bytes)));
}

BOOST_AUTO_TEST_CASE(cancel_preset_returns_cancelled_status)
{
    TempFile f(random_bytes(kChunk * 2), "preset");
    ScanOptions o = small_chunk(kChunk);
    o.cancel = std::make_shared<std::atomic<bool>>(true);
    const ScanResult r = entropy::scan_file(f.path(), o);
    BOOST_CHECK(r.status == ScanStatus::Cancelled);
    BOOST_CHECK_EQUAL(r.histogram.total(), 0u);
    BOOST_CHECK_EQUAL(r.bytes_read, 0u);
}

BOOST_AUTO_TEST_CASE(cancel_during_scan_returns_cancelled_no_partial_result)
{
    TempFile f(random_bytes(kChunk * 10), "during");
    ScanOptions o = small_chunk(kChunk);
    o.cancel = std::make_shared<std::atomic<bool>>(false);
    std::uint64_t calls = 0;
    o.progress = [&](std::uint64_t, std::uint64_t) {
        if (++calls == 3) o.cancel->store(true);
    };
    const ScanResult r = entropy::scan_file(f.path(), o);
    BOOST_CHECK(r.status == ScanStatus::Cancelled);
    BOOST_CHECK_EQUAL(calls, 3u);   // stopped before reading the next chunk
    BOOST_CHECK_EQUAL(r.histogram.total(), 0u);
    BOOST_CHECK_EQUAL(r.histogram.entropy(), 0.0);
    BOOST_CHECK_EQUAL(r.bytes_read, 0u);
}

BOOST_AUTO_TEST_CASE(cancelled_status_distinct_from_empty_input)
{
    TempFile empty({}, "distinct");
    const ScanResult ok = entropy::scan_file(empty.path());
    ScanOptions o;
    o.cancel = std::make_shared<std::atomic<bool>>(true);
    const ScanResult cancelled = entropy::scan_file(empty.path(), o);
    BOOST_CHECK(ok.status == ScanStatus::Ok);
    BOOST_CHECK(cancelled.status == ScanStatus::Cancelled);
    BOOST_CHECK(ok.status != cancelled.status);
    BOOST_CHECK_EQUAL(ok.histogram.total(), cancelled.histogram.total());   // status alone distinguishes them
}

BOOST_AUTO_TEST_CASE(cancel_flag_not_shared_between_scans)
{
    const auto bytes = random_bytes(kChunk * 3);
    TempFile f(bytes, "isolated");
    ScanOptions a = small_chunk(kChunk);
    ScanOptions b = small_chunk(kChunk);
    a.cancel = std::make_shared<std::atomic<bool>>(true);
    b.cancel = std::make_shared<std::atomic<bool>>(false);
    BOOST_CHECK(entropy::scan_file(f.path(), a).status == ScanStatus::Cancelled);
    const ScanResult rb = entropy::scan_file(f.path(), b);
    BOOST_CHECK(rb.status == ScanStatus::Ok);
    BOOST_CHECK(same(rb.histogram, hist_of(bytes)));
    // And a fresh scan with no options is unaffected by the earlier cancelled one.
    BOOST_CHECK(entropy::scan_file(f.path()).status == ScanStatus::Ok);
}

#if !defined(_WIN32)
BOOST_AUTO_TEST_CASE(sigint_handler_sets_shared_flag_posix)
{
    std::atomic<bool> flag(false);
    {
        entropy::CancelHandler handler(flag);
        BOOST_CHECK(!flag.load());
        BOOST_REQUIRE_EQUAL(std::raise(SIGINT), 0);
        BOOST_CHECK(flag.load());
    }
    // The handler is removed on destruction: previous disposition restored.
    struct sigaction current;
    BOOST_REQUIRE_EQUAL(sigaction(SIGINT, nullptr, &current), 0);
    BOOST_CHECK(current.sa_handler == SIG_DFL);
}
#endif
