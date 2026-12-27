// Story 02.2: the deprecated ShannonEncryptionChecker forwards still work.
//
// Test classification (regression, boundary: ShannonEncryptionChecker + temp files):
//  - deprecated_set_callback_still_receives_progress: on failure first check that
//    read_file_probabilities forwards ScanOptions::progress to callback_.
//  - deprecated_interrupt_still_cancels_scan: interrupt() sets a process-wide, sticky flag, so
//    this TU is registered LAST; ctest also runs every case in its own process. A cancelled
//    checker call throws scan_cancelled (file and sequence) and returns no entropy value.
//    On failure first check ShannonEncryptionChecker::interrupt_flag() wiring.
// Deprecation warnings are suppressed locally: the repo builds with -Werror.

#include <boost/test/unit_test.hpp>

#include <entropy/shannon_entropy.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#if defined(_MSC_VER)
#pragma warning(disable : 4996)
#else
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif

namespace fs = std::filesystem;

namespace {

constexpr std::uint32_t kSeed = 20261112u;

std::vector<std::uint8_t> random_bytes(std::size_t n)
{
    std::mt19937 gen(kSeed);
    std::vector<std::uint8_t> v(n);
    for (auto& b : v) b = static_cast<std::uint8_t>(gen() & 0xFFu);
    return v;
}

struct TempFile {
    explicit TempFile(const std::vector<std::uint8_t>& bytes, const char* tag)
        : path(fs::temp_directory_path() / (std::string("entropy_dep_") + tag + ".bin"))
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    ~TempFile() { std::error_code ec; fs::remove(path, ec); }
    fs::path path;
};

std::vector<std::uintmax_t> g_seen;
void record_progress(std::uintmax_t done) { g_seen.push_back(done); }

} // namespace

BOOST_AUTO_TEST_CASE(deprecated_set_callback_still_receives_progress)
{
    // Default chunk is 1 MiB: 2.5 MiB => 3 chunks => 3 callbacks, not 2.5M.
    const std::size_t n = (std::size_t{5} << 19);
    TempFile f(random_bytes(n), "callback");
    g_seen.clear();
    entropy::ShannonEncryptionChecker checker;
    checker.set_callback(&record_progress);
    const double e = checker.get_file_entropy(f.path.string());
    BOOST_CHECK_MESSAGE(e > 7.9, "entropy=" << e << " seed=" << kSeed);
    BOOST_REQUIRE_EQUAL(g_seen.size(), 3u);
    BOOST_CHECK_EQUAL(g_seen.back(), n);
}

BOOST_AUTO_TEST_CASE(deprecated_interrupt_still_cancels_scan)
{
    TempFile f(random_bytes(100000), "interrupt");
    g_seen.clear();
    entropy::ShannonEncryptionChecker checker;
    checker.set_callback(&record_progress);
    entropy::ShannonEncryptionChecker::interrupt();
    // cancelled: no entropy value at all (0.0 would classify as Plain)
    BOOST_CHECK_THROW(checker.get_file_entropy(f.path.string()), entropy::scan_cancelled);
    BOOST_CHECK(g_seen.empty());        // stopped before reading any chunk
}

BOOST_AUTO_TEST_CASE(deprecated_interrupt_sticky_sequence_throws_scan_cancelled)
{
    // interrupt() is sticky: later scans of any kind throw instead of returning 0.0.
    const auto bytes = random_bytes(100000);
    entropy::ShannonEncryptionChecker checker;
    entropy::ShannonEncryptionChecker::interrupt();
    double value = -1.0;
    BOOST_CHECK_THROW(value = checker.get_sequence_entropy(bytes.data(), bytes.size()), entropy::scan_cancelled);
    BOOST_CHECK_EQUAL(value, -1.0);     // nothing was returned/assigned
    checker.set_callback(&record_progress);
    g_seen.clear();
    BOOST_CHECK_THROW(checker.get_sequence_entropy(bytes.data(), bytes.size()), entropy::scan_cancelled);
    BOOST_CHECK(g_seen.empty());
    BOOST_CHECK_THROW(checker.get_sequence_entropy(nullptr, 0), entropy::scan_cancelled);
    // a cancelled scan is distinct from an I/O error
    BOOST_CHECK_THROW(checker.get_file_entropy("no_such_file_for_cancel_test"), entropy::scan_cancelled);
}
