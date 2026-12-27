// Story 02.3: ShannonEncryptionChecker re-based on ByteHistogram.
//
// Test classification (unit, boundary: ShannonEncryptionChecker + ByteHistogram + temp files):
//  - *_equals_* entropy tests: regression/equivalence; on failure first check
//    ShannonEncryptionChecker::read_file_histogram / read_stream_histogram (shannon_entropy.cpp)
//    and ByteHistogram::entropy().
//  - min_compressed_size_*: pure arithmetic, no allocation; on failure first check the uint64_t
//    computation in min_compressed_size.
//  - information_entropy_estimation_unchanged: table of pre-change verdicts; on failure first
//    check the legacy table (legacy_table_threshold()) and information_entropy_estimation().
//  Randomised content uses a fixed seed (kSeed), printed in every failure message.
// Build-level 02.3 checks (no Boost in public headers, not deprecated, 0001 unchanged) are
// ctest entries in tests/CMakeLists.txt.

#include <boost/test/unit_test.hpp>

#include <entropy/byte_histogram.h>
#include <entropy/shannon_entropy.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using entropy::ShannonEncryptionChecker;

namespace {

constexpr std::uint32_t kSeed = 20261110u;

std::uint64_t bits_of(double d)
{
    std::uint64_t u;
    static_assert(sizeof(u) == sizeof(d), "unexpected double size");
    std::memcpy(&u, &d, sizeof(u));
    return u;
}

std::vector<std::uint8_t> random_bytes(std::size_t n, std::uint32_t seed)
{
    std::mt19937 gen(seed);
    std::vector<std::uint8_t> v(n);
    for (auto& b : v) b = static_cast<std::uint8_t>(gen() & 0xFFu);
    return v;
}

std::vector<std::uint8_t> read_bytes(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

class TempFile {
public:
    TempFile(const std::vector<std::uint8_t>& bytes, const std::string& tag)
        : path_(fs::temp_directory_path() / ("entropy_rebase_" + tag + ".bin"))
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

/// Named contents used by the three equivalence tests: seeded random sizes around the
/// histogram sub-table threshold (4096), the 64 KiB block and the 1 MiB chunk, plus patterns.
struct Content {
    std::string name;
    std::vector<std::uint8_t> bytes;
};

std::vector<Content> contents()
{
    std::vector<Content> all;
    all.push_back({"empty", {}});
    all.push_back({"one_byte", {0x41}});
    all.push_back({"constant_70000", std::vector<std::uint8_t>(70000, 0x5A)});
    for (std::size_t n : {std::size_t{3}, std::size_t{4095}, std::size_t{4096}, std::size_t{65535},
                          std::size_t{65537}, (std::size_t{1} << 20) - 1, (std::size_t{1} << 20) + 1,
                          (std::size_t{5} << 19)}) {
        all.push_back({"random_" + std::to_string(n), random_bytes(n, kSeed + static_cast<std::uint32_t>(n))});
    }
    for (const auto& e : fs::directory_iterator(ENTROPY_FIXTURES_DIR)) {
        if (e.is_regular_file()) {
            all.push_back({"fixture_" + e.path().filename().string(), read_bytes(e.path())});
        }
    }
    return all;
}

} // namespace

BOOST_AUTO_TEST_CASE(file_entropy_equals_buffer_entropy)
{
    const ShannonEncryptionChecker checker;
    for (const auto& c : contents()) {
        TempFile f(c.bytes, c.name);
        const double from_file = checker.get_file_entropy(f.path());
        const double from_buf = checker.get_sequence_entropy(c.bytes.data(), c.bytes.size());
        BOOST_CHECK_MESSAGE(bits_of(from_file) == bits_of(from_buf),
            c.name << " file=" << from_file << " buffer=" << from_buf << " seed=" << kSeed);
    }
}

BOOST_AUTO_TEST_CASE(sequence_entropy_equals_bytehistogram_entropy)
{
    const ShannonEncryptionChecker checker;
    for (const auto& c : contents()) {
        entropy::ByteHistogram h;
        h.update(c.bytes.data(), c.bytes.size());
        const double from_buf = checker.get_sequence_entropy(c.bytes.data(), c.bytes.size());
        BOOST_CHECK_MESSAGE(bits_of(from_buf) == bits_of(h.entropy()),
            c.name << " buffer=" << from_buf << " histogram=" << h.entropy() << " seed=" << kSeed);
    }
}

BOOST_AUTO_TEST_CASE(file_entropy_equals_bytehistogram_entropy)
{
    const ShannonEncryptionChecker checker;
    for (const auto& c : contents()) {
        TempFile f(c.bytes, "h_" + c.name);
        entropy::ByteHistogram h;
        h.update(c.bytes.data(), c.bytes.size());
        const double from_file = checker.get_file_entropy(f.path());
        BOOST_CHECK_MESSAGE(bits_of(from_file) == bits_of(h.entropy()),
            c.name << " file=" << from_file << " histogram=" << h.entropy() << " seed=" << kSeed);
    }
}

BOOST_AUTO_TEST_CASE(min_compressed_size_unchanged_values)
{
    const ShannonEncryptionChecker checker;
    struct Row { double entropy; std::uint64_t size; std::uint64_t expected; };
    // expected = (uint64_t)((entropy * size) / 8), the pre-change formula's values
    const Row rows[] = {
        {8.0, 1000, 1000},
        {7.5, 4096, 3840},
        {0.0, 123456, 0},
        {4.0, 10, 5},
        {7.999, 1000, 999},
        {2.0, 0, 0},
        {8.0, 6442450944ull, 6442450944ull},        // 6 GiB
        {4.5, 8589934592ull, 4831838208ull},        // 8 GiB
        {1.0, 1099511627784ull, 137438953473ull},   // 2^40 + 8
    };
    for (const Row& r : rows) {
        if (r.size > SIZE_MAX) continue; // 32-bit: size_t parameter cannot carry it
        BOOST_CHECK_MESSAGE(checker.min_compressed_size(r.entropy, static_cast<std::size_t>(r.size)) == r.expected,
            "entropy=" << r.entropy << " size=" << r.size);
    }
}

BOOST_AUTO_TEST_CASE(min_compressed_size_uint64_size_no_truncation)
{
    if (sizeof(std::size_t) < 8) {
        BOOST_TEST_MESSAGE("size_t is 32-bit: sizes above 4 GiB are not representable, skipped");
        return;
    }
    const ShannonEncryptionChecker checker;
    const std::uint64_t size = (std::uint64_t{1} << 32) + 4096; // just above 4 GiB
    // a 32-bit truncation would give 4096 * 8 / 8 = 4096
    BOOST_CHECK_EQUAL(checker.min_compressed_size(8.0, static_cast<std::size_t>(size)), size);
    BOOST_CHECK_EQUAL(checker.min_compressed_size(4.0, static_cast<std::size_t>(size)), size / 2);
}

BOOST_AUTO_TEST_CASE(information_entropy_estimation_unchanged)
{
    // 04.1: the default policy is now Miller-Madow; the pre-change table is pinned via the
    // (deprecated, one-release) LegacyThreshold policy. Rows and expectations are unchanged.
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#else
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
    const ShannonEncryptionChecker checker(entropy::ThresholdPolicy::LegacyThreshold);
#if defined(_MSC_VER)
#pragma warning(pop)
#else
#pragma GCC diagnostic pop
#endif
    using E = ShannonEncryptionChecker;
    struct Row { double entropy; std::size_t size; E::InformationEntropyEstimation expected; };
    const std::size_t MiB = std::size_t{1} << 20;
    // epsilon: <1 MiB 1e-3, <64 MiB 1e-4, <512 MiB 1e-5, else 1e-6; Binary above 6.0, else Plain
    std::vector<Row> rows = {
        {8.0, 100, E::Encrypted},
        {7.9995, 100, E::Encrypted},
        {7.9985, 100, E::Binary},
        {7.9995, MiB, E::Binary},
        {7.99995, MiB, E::Encrypted},
        {7.99995, 64 * MiB, E::Binary},
        {7.999995, 64 * MiB, E::Encrypted},
        {6.0001, 100, E::Binary},
        {6.0, 100, E::Plain},
        {0.0, 100, E::Plain},
        {3.2, 1000, E::Plain},
    };
    if (sizeof(std::size_t) >= 8) {
        rows.push_back({7.999995, 512 * MiB, E::Binary});
        rows.push_back({7.9999995, 512 * MiB, E::Encrypted});
        rows.push_back({3.2, std::size_t{1} << 40, E::Plain});
    }
    for (const Row& r : rows) {
        BOOST_CHECK_MESSAGE(checker.information_entropy_estimation(r.entropy, r.size) == r.expected,
            "entropy=" << r.entropy << " size=" << r.size);
    }
}
