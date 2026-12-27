// Story 01.3: library defects and header hygiene.
//
// Test classification (all unit tests, boundary: ShannonEncryptionChecker + filesystem):
//  - checker_ctor_leaves_global_locale_unchanged: regression; on failure first check
//    that no std::locale::global call crept back into the checker constructor.
//  - file_* tests: regression/edge; on failure first check read_file_probabilities
//    (EOF handling, stream-local codecvt imbue) and compare with read_stream_probabilities.
//  - Randomised content uses a fixed seed (kSeed), printed in every failure message.
//
// Do NOT include <entropy/uint8_codecvt.h> here: it has non-inline definitions
// and is already linked into `entropy` (ODR hazard, see 01.2 as-built notes).

#include <boost/test/unit_test.hpp>

#include <entropy/shannon_entropy.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <locale>
#include <random>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

/// Fixed seed; printed on failure.
constexpr std::uint32_t kSeed = 20240607u;

std::uint64_t bits_of(double d)
{
    std::uint64_t u;
    static_assert(sizeof(u) == sizeof(d), "unexpected double size");
    std::memcpy(&u, &d, sizeof(u));
    return u;
}

/// Temp file removed on destruction.
class TempFile {
public:
    explicit TempFile(const std::vector<std::uint8_t>& bytes, const std::string& tag)
        : path_(fs::temp_directory_path() / ("entropy_test_" + tag + "_" + std::to_string(bytes.size()) + ".bin"))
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

std::vector<std::uint8_t> seeded_bytes(std::size_t n)
{
    std::mt19937 gen(kSeed);
    std::vector<std::uint8_t> v(n);
    for (auto& b : v) b = static_cast<std::uint8_t>(gen() & 0xFFu);
    return v;
}

std::vector<std::uint8_t> read_bytes(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    std::vector<std::uint8_t> v;
    char c;
    while (in.get(c)) v.push_back(static_cast<std::uint8_t>(c));
    return v;
}

/// Checks file entropy == buffer entropy for the bytes, bit for bit.
void check_file_equals_buffer(const std::vector<std::uint8_t>& bytes, const std::string& tag)
{
    entropy::ShannonEncryptionChecker checker;
    TempFile f(bytes, tag);
    const double from_file = checker.get_file_entropy(f.path());
    const double from_buf = checker.get_sequence_entropy(bytes.data(), bytes.size());
    BOOST_CHECK_MESSAGE(bits_of(from_file) == bits_of(from_buf),
        tag << " size=" << bytes.size() << " seed=" << kSeed
            << " file=" << from_file << " buffer=" << from_buf);
}

} // namespace

BOOST_AUTO_TEST_CASE(checker_ctor_leaves_global_locale_unchanged)
{
    const std::locale before;
    const std::string name_before = before.name();
    {
        entropy::ShannonEncryptionChecker a;
        entropy::ShannonEncryptionChecker b;
        (void)a; (void)b;
    }
    const std::locale after;
    BOOST_CHECK_EQUAL(after.name(), name_before);
    // Locale equality compares the facet set identity, so a installed facet would differ.
    BOOST_CHECK(after == before);
}

BOOST_AUTO_TEST_CASE(file_read_via_uint8_stream_still_works)
{
    // Includes bytes that text-mode/locale handling would mangle.
    std::vector<std::uint8_t> bytes;
    for (int i = 0; i < 256; ++i) bytes.push_back(static_cast<std::uint8_t>(i));
    for (std::uint8_t b : {0x00, 0x0A, 0x0D, 0x1A, 0xFF}) bytes.push_back(b);

    const std::locale before;
    entropy::ShannonEncryptionChecker checker;
    TempFile f(bytes, "stream");
    const double e = checker.get_file_entropy(f.path());
    BOOST_CHECK(std::locale() == before);
    BOOST_CHECK_MESSAGE(e > 7.9 && e <= 8.0 + 1e-12, "entropy=" << e);
    BOOST_CHECK_EQUAL(bits_of(e), bits_of(checker.get_sequence_entropy(bytes.data(), bytes.size())));
}

BOOST_AUTO_TEST_CASE(file_entropy_equals_buffer_entropy_bitwise)
{
    for (const auto& e : fs::directory_iterator(ENTROPY_FIXTURES_DIR)) {
        if (!e.is_regular_file()) continue;
        const auto bytes = read_bytes(e.path());
        entropy::ShannonEncryptionChecker checker;
        const double from_file = checker.get_file_entropy(e.path().string());
        const double from_buf = checker.get_sequence_entropy(bytes.data(), bytes.size());
        BOOST_CHECK_MESSAGE(bits_of(from_file) == bits_of(from_buf),
            e.path() << " file=" << from_file << " buffer=" << from_buf);
    }
}

BOOST_AUTO_TEST_CASE(file_histogram_no_stale_byte_at_eof)
{
    entropy::ShannonEncryptionChecker checker;

    const std::vector<std::uint8_t> one{0x41};
    {
        TempFile f(one, "one");
        const double e = checker.get_file_entropy(f.path());
        BOOST_CHECK_EQUAL(e, 0.0);
        BOOST_CHECK_EQUAL(bits_of(e), bits_of(checker.get_sequence_entropy(one.data(), one.size())));
    }

    const std::vector<std::uint8_t> three{0x01, 0x02, 0x03};
    {
        TempFile f(three, "three");
        const double e = checker.get_file_entropy(f.path());
        BOOST_CHECK_SMALL(e - std::log2(3.0), 1e-12);
        BOOST_CHECK_EQUAL(bits_of(e), bits_of(checker.get_sequence_entropy(three.data(), three.size())));
    }
}

BOOST_AUTO_TEST_CASE(empty_file_entropy_is_zero_and_no_phantom_byte)
{
    entropy::ShannonEncryptionChecker checker;
    const std::vector<std::uint8_t> empty;
    TempFile f(empty, "empty");
    const double file_e = checker.get_file_entropy(f.path());
    const double seq_e = checker.get_sequence_entropy(nullptr, 0);
    BOOST_CHECK_EQUAL(file_e, 0.0);
    BOOST_CHECK_EQUAL(seq_e, 0.0);
    BOOST_CHECK(!std::signbit(file_e));   // never -0.0
    BOOST_CHECK(!std::signbit(seq_e));
}

BOOST_AUTO_TEST_CASE(constant_file_entropy_is_positive_zero)
{
    entropy::ShannonEncryptionChecker checker;
    const std::vector<std::uint8_t> constant(5000, 0x41);
    TempFile f(constant, "constant");
    const double file_e = checker.get_file_entropy(f.path());
    const double seq_e = checker.get_sequence_entropy(constant.data(), constant.size());
    BOOST_CHECK_EQUAL(file_e, 0.0);
    BOOST_CHECK_EQUAL(seq_e, 0.0);
    BOOST_CHECK(!std::signbit(file_e));
    BOOST_CHECK(!std::signbit(seq_e));
}

BOOST_AUTO_TEST_CASE(file_size_not_multiple_of_buffer_matches_buffer)
{
    constexpr std::size_t k64 = 64 * 1024;
    for (std::size_t n : {k64 - 1, k64, k64 + 1}) {
        check_file_equals_buffer(seeded_bytes(n), "boundary");
    }
}
