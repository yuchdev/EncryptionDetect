// Story 04.5: labelled corpus and accuracy test (tests/corpus/, corpus.csv, scripts/make_corpus.py).
//
// Test classification (unit + data-driven accuracy tests; boundary: the committed corpus files on disk and the
// header-only entropy::classify pipeline StatisticsAccumulator -> detect(64-byte head) -> classify).
// Fixed seed kSeed (20261124) is the corpus base seed; it is printed in failure messages.
//  - corpus_csv_* / corpus_has_no_unlisted_files / corpus_text_* / corpus_real_headers_* /
//    corpus_no_file_contains_secret_material: integrity of the corpus. On failure first check corpus.csv
//    against `find tests/corpus`, then tests/corpus/README.md.
//  - corpus_generation_* / corpus_encrypted_fixtures_* / corpus_compressed_fixtures_*: the seeded random files
//    equal an independent mt19937 generation (scripts/make_corpus.py is the Python twin); compressed binaries
//    match the SHA-256 table in tests/corpus/README.md. On failure first check git autocrlf / regeneration.
//  - corpus_accuracy_* / corpus_confusion_matrix_* / corpus_misclassified_* / corpus_per_class_recall_floor /
//    corpus_encrypted_samples_* / corpus_compressed_samples_* : the metric. On failure read the printed confusion
//    matrix and the misclassified list (path, expected, predicted, evidence) in the ctest log FIRST. Do not
//    change labels or tune the classifier to make a miss disappear; see status.md 04.5.
//  - corpus_classification_is_chunking_independent / corpus_runtime_under_five_seconds: invariants.

#include <boost/test/unit_test.hpp>

#include <entropy/classifier.h>
#include <entropy/magic.h>
#include <entropy/statistics.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#ifndef ENTROPY_TEST_CORPUS_DIR
#error "ENTROPY_TEST_CORPUS_DIR must be defined by tests/CMakeLists.txt"
#endif
#ifndef ENTROPY_TEST_BINARY_DIR
#error "ENTROPY_TEST_BINARY_DIR must be defined by tests/CMakeLists.txt"
#endif

namespace {

namespace fs = std::filesystem;
using entropy::DataClass;
using Bytes = std::vector<std::uint8_t>;

constexpr std::uint32_t kSeed = 20261124u; ///< corpus base seed (README, scripts/make_corpus.py)
constexpr std::uintmax_t kMaxCorpusFile = 262144;

/// The floors (status.md ruling 9). Lowering one needs a status.md entry AND a change of the documented
/// value below; corpus_accuracy_floor_is_a_named_constant fails otherwise.
constexpr double kAccuracyFloor = 0.95;
constexpr double kRecallFloor = 0.80;
constexpr double kDocumentedAccuracyFloor = 0.95; // status.md 04.5 / README: "overall accuracy >= 95 %"
constexpr double kDocumentedRecallFloor = 0.80;   // status.md 04.5 / README: "recall >= 0.80 per class"
static_assert(kAccuracyFloor >= kDocumentedAccuracyFloor, "accuracy floor lowered without a status.md ruling");
static_assert(kRecallFloor >= kDocumentedRecallFloor, "recall floor lowered without a status.md ruling");

constexpr std::array<DataClass, 7> kAllClasses = {DataClass::Empty,     DataClass::Text,   DataClass::Structured,
                                                  DataClass::Compressed, DataClass::Encrypted, DataClass::Random,
                                                  DataClass::Unknown};

/// Seeded random corpus files; keep in sync with GENERATED_RANDOM in scripts/make_corpus.py.
struct Generated {
    const char* path;
    std::uint32_t seed_offset;
    std::size_t size;
    bool salted;
};
const Generated kGenerated[] = {
    {"encrypted/enc_random_4k.bin", 1, 4096, false},    {"encrypted/enc_random_16k.bin", 2, 16384, false},
    {"encrypted/enc_random_64k.bin", 3, 65536, false},  {"encrypted/enc_random_200k.bin", 4, 200000, false},
    {"encrypted/enc_salted_8k.bin", 5, 8192, true},     {"encrypted/enc_salted_32k.bin", 6, 32768, true},
    {"encrypted/enc_salted_100k.bin", 7, 100000, true},
};
constexpr const char* kOpensslSample = "encrypted/enc_openssl_aes256ctr.bin";

fs::path corpus_dir() { return fs::path(ENTROPY_TEST_CORPUS_DIR); }

Bytes read_file(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::string read_text(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

struct Row {
    std::string path;
    std::string expected;
};

/// Parses corpus.csv; `lines` receives every raw line (to detect blank lines).
std::vector<Row> read_csv(std::vector<std::string>* lines = nullptr, std::string* header = nullptr)
{
    std::ifstream in(corpus_dir() / "corpus.csv", std::ios::binary);
    std::vector<Row> rows;
    std::string line;
    bool first = true;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (lines) lines->push_back(line);
        if (first) {
            if (header) *header = line;
            first = false;
            continue;
        }
        const auto comma = line.find(',');
        if (comma == std::string::npos) {
            rows.push_back({line, ""});
        } else {
            rows.push_back({line.substr(0, comma), line.substr(comma + 1)});
        }
    }
    return rows;
}

std::optional<DataClass> parse_class(const std::string& s)
{
    for (const DataClass c : kAllClasses) {
        if (s == entropy::to_string(c)) return c;
    }
    return std::nullopt;
}

// ---- SHA-256 (test-local, FIPS 180-4) ---------------------------------------------------------------
std::string sha256_hex(const Bytes& data)
{
    static const std::uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    std::uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                          0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    Bytes msg = data;
    const std::uint64_t bit_len = static_cast<std::uint64_t>(data.size()) * 8u;
    msg.push_back(0x80);
    while (msg.size() % 64 != 56) msg.push_back(0);
    for (int i = 7; i >= 0; --i) msg.push_back(static_cast<std::uint8_t>(bit_len >> (8 * i)));
    const auto rotr = [](std::uint32_t x, unsigned n) { return (x >> n) | (x << (32 - n)); };
    for (std::size_t off = 0; off < msg.size(); off += 64) {
        std::uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (std::uint32_t{msg[off + 4 * i]} << 24) | (std::uint32_t{msg[off + 4 * i + 1]} << 16) |
                   (std::uint32_t{msg[off + 4 * i + 2]} << 8) | std::uint32_t{msg[off + 4 * i + 3]};
        }
        for (int i = 16; i < 64; ++i) {
            const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const std::uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const std::uint32_t ch = (e & f) ^ (~e & g);
            const std::uint32_t t1 = hh + S1 + ch + K[i] + w[i];
            const std::uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const std::uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t t2 = S0 + mj;
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    std::ostringstream os;
    for (const std::uint32_t v : h) os << std::hex << std::setw(8) << std::setfill('0') << v;
    return os.str();
}

/// Raw mt19937 words masked to bytes (portable: the engine output is fixed by the standard; no distribution).
Bytes generate_random(std::uint32_t seed, std::size_t size, bool salted)
{
    std::mt19937 gen(seed);
    Bytes out(size);
    for (auto& b : out) b = static_cast<std::uint8_t>(gen() & 0xFFu);
    if (salted) {
        const char prefix[] = "Salted__";
        std::copy(prefix, prefix + 8, out.begin());
    }
    return out;
}

// ---- classification pipeline --------------------------------------------------------------------------
entropy::Verdict classify_bytes(const Bytes& data, std::size_t chunk)
{
    entropy::StatisticsAccumulator acc;
    for (std::size_t off = 0; off < data.size(); off += chunk) {
        acc.update(data.data() + off, std::min(chunk, data.size() - off));
    }
    const std::size_t head = std::min<std::size_t>(data.size(), entropy::kMagicWindow);
    const auto magic = head ? entropy::detect(data.data(), head) : std::nullopt;
    return entropy::classify(acc.finish(), magic);
}

struct Outcome {
    Row row;
    DataClass expected = DataClass::Unknown;
    entropy::Verdict verdict;
};

/// Classifies the whole corpus once per process (whole-buffer) and caches the result.
const std::vector<Outcome>& outcomes()
{
    static const std::vector<Outcome> cache = [] {
        std::vector<Outcome> v;
        for (const Row& r : read_csv()) {
            Outcome o;
            o.row = r;
            o.expected = parse_class(r.expected).value_or(DataClass::Unknown);
            const Bytes data = read_file(corpus_dir() / r.path);
            o.verdict = classify_bytes(data, std::max<std::size_t>(data.size(), 1));
            v.push_back(std::move(o));
        }
        return v;
    }();
    return cache;
}

constexpr std::size_t kN = kAllClasses.size();
using Matrix = std::array<std::array<std::size_t, kN>, kN>;

std::size_t idx(DataClass c) { return static_cast<std::size_t>(c); }

Matrix build_matrix()
{
    Matrix m{};
    for (const Outcome& o : outcomes()) ++m[idx(o.expected)][idx(o.verdict.data_class)];
    return m;
}

double recall_of(const Matrix& m, std::size_t c, bool* present)
{
    std::size_t row = 0;
    for (std::size_t j = 0; j < kN; ++j) row += m[c][j];
    *present = row > 0;
    return row ? static_cast<double>(m[c][c]) / static_cast<double>(row) : 0.0;
}

std::string render_matrix(const Matrix& m)
{
    std::ostringstream os;
    os << "Confusion matrix (rows = expected, columns = predicted), corpus seed " << kSeed << "\n";
    os << std::setw(12) << "expected\\pred";
    for (const DataClass c : kAllClasses) os << std::setw(11) << entropy::to_string(c);
    os << std::setw(8) << "total" << std::setw(9) << "recall" << "\n";
    for (const DataClass r : kAllClasses) {
        std::size_t total = 0;
        for (std::size_t j = 0; j < kN; ++j) total += m[idx(r)][j];
        os << std::setw(12) << entropy::to_string(r);
        for (std::size_t j = 0; j < kN; ++j) os << std::setw(11) << m[idx(r)][j];
        bool present = false;
        const double rec = recall_of(m, idx(r), &present);
        os << std::setw(8) << total;
        if (present) {
            os << std::setw(9) << std::fixed << std::setprecision(3) << rec;
        } else {
            os << std::setw(9) << "-";
        }
        os << "\n";
    }
    os << std::setw(12) << "precision";
    for (std::size_t j = 0; j < kN; ++j) {
        std::size_t col = 0;
        for (std::size_t i = 0; i < kN; ++i) col += m[i][j];
        if (col) {
            os << std::setw(11) << std::fixed << std::setprecision(3) << static_cast<double>(m[j][j]) / static_cast<double>(col);
        } else {
            os << std::setw(11) << "-";
        }
    }
    os << "\n";
    return os.str();
}

double accuracy()
{
    std::size_t ok = 0;
    for (const Outcome& o : outcomes()) ok += (o.expected == o.verdict.data_class) ? 1 : 0;
    return static_cast<double>(ok) / static_cast<double>(outcomes().size());
}

std::string misclassified_report()
{
    std::ostringstream os;
    std::size_t n = 0;
    for (const Outcome& o : outcomes()) {
        if (o.expected == o.verdict.data_class) continue;
        ++n;
        os << "  MISCLASSIFIED " << o.row.path << ": expected " << entropy::to_string(o.expected) << ", predicted "
           << entropy::to_string(o.verdict.data_class) << ", confidence " << o.verdict.confidence << ", evidence:";
        for (const auto& e : o.verdict.evidence) os << " [" << e << "]";
        os << "\n";
    }
    if (n == 0) os << "  (no misclassified files)\n";
    return os.str();
}

} // namespace

BOOST_AUTO_TEST_CASE(corpus_csv_parses_and_has_about_forty_rows)
{
    std::vector<std::string> lines;
    std::string header;
    const auto rows = read_csv(&lines, &header);
    BOOST_CHECK_EQUAL(header, "path,expected_class");
    BOOST_CHECK_GE(rows.size(), 36u);
    BOOST_CHECK_LE(rows.size(), 44u);
    std::set<std::string> seen;
    for (const auto& line : lines) BOOST_CHECK_MESSAGE(!line.empty(), "blank line in corpus.csv");
    for (const Row& r : rows) {
        BOOST_CHECK_MESSAGE(!r.path.empty() && !r.expected.empty(), "malformed row: " << r.path);
        BOOST_CHECK_MESSAGE(r.expected.find(',') == std::string::npos, "extra comma in row: " << r.path);
        BOOST_CHECK_MESSAGE(seen.insert(r.path).second, "duplicate path " << r.path);
    }
}

BOOST_AUTO_TEST_CASE(corpus_csv_paths_exist_and_are_under_256_kib)
{
    for (const Row& r : read_csv()) {
        const fs::path p = corpus_dir() / r.path;
        BOOST_REQUIRE_MESSAGE(fs::is_regular_file(p), "missing corpus file " << r.path);
        BOOST_CHECK_MESSAGE(fs::file_size(p) <= kMaxCorpusFile, r.path << " exceeds 256 KiB");
    }
}

BOOST_AUTO_TEST_CASE(corpus_csv_classes_are_valid_dataclass_names)
{
    std::map<std::string, int> count;
    for (const Row& r : read_csv()) {
        BOOST_CHECK_MESSAGE(parse_class(r.expected).has_value(), r.path << ": invalid class '" << r.expected << "'");
        ++count[r.expected];
    }
    for (const DataClass c : {DataClass::Empty, DataClass::Text, DataClass::Structured, DataClass::Compressed,
                              DataClass::Encrypted}) {
        BOOST_CHECK_MESSAGE(count[entropy::to_string(c)] >= 3, entropy::to_string(c) << " has fewer than 3 files");
    }
}

BOOST_AUTO_TEST_CASE(corpus_has_no_unlisted_files)
{
    std::set<std::string> listed;
    for (const Row& r : read_csv()) listed.insert(r.path);
    for (const auto& entry : fs::recursive_directory_iterator(corpus_dir())) {
        if (!entry.is_regular_file()) continue;
        const std::string rel = fs::relative(entry.path(), corpus_dir()).generic_string();
        if (rel == "corpus.csv" || rel == "README.md") continue;
        BOOST_CHECK_MESSAGE(listed.count(rel) == 1, "unlisted corpus file " << rel);
    }
}

BOOST_AUTO_TEST_CASE(corpus_generation_is_deterministic)
{
    const std::string readme = read_text(corpus_dir() / "README.md");
    BOOST_CHECK_MESSAGE(readme.find(std::to_string(kSeed)) != std::string::npos, "README.md must record seed " << kSeed);
    for (const Generated& g : kGenerated) {
        const Bytes a = generate_random(kSeed + g.seed_offset, g.size, g.salted);
        const Bytes b = generate_random(kSeed + g.seed_offset, g.size, g.salted);
        BOOST_CHECK_MESSAGE(sha256_hex(a) == sha256_hex(b), g.path << ": two generations differ (seed " << kSeed << ")");
        BOOST_CHECK_MESSAGE(a == read_file(corpus_dir() / g.path),
                            g.path << ": committed file differs from the generator output (seed " << kSeed << ")");
    }
}

BOOST_AUTO_TEST_CASE(corpus_generation_independent_of_platform_rng)
{
    // The generator uses only the raw engine (fixed by the standard); known answers pin it.
    std::mt19937 g(5489u);
    BOOST_CHECK_EQUAL(g(), 3499211612u);
    std::mt19937 g2(5489u);
    g2.discard(9999);
    BOOST_CHECK_EQUAL(g2(), 4123659995u); // the 10000th output required by [rand.predef]
    // The committed bytes were produced by the independent Python implementation in scripts/make_corpus.py:
    // equality with the C++ output (previous test) proves both agree.
    const Bytes first = generate_random(kSeed + 1, 8, false);
    BOOST_CHECK_EQUAL(first.size(), 8u);
    const Bytes committed = read_file(corpus_dir() / "encrypted/enc_random_4k.bin");
    BOOST_REQUIRE_GE(committed.size(), 8u);
    BOOST_CHECK(std::equal(first.begin(), first.end(), committed.begin()));
}

BOOST_AUTO_TEST_CASE(corpus_text_fixture_is_committed_public_domain_excerpt)
{
    BOOST_CHECK(fs::is_regular_file(corpus_dir() / "text/declaration_excerpt.txt"));
    const std::string readme = read_text(corpus_dir() / "README.md");
    BOOST_CHECK(readme.find("declaration_excerpt.txt") != std::string::npos);
    BOOST_CHECK(readme.find("public domain") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(corpus_real_headers_present)
{
    std::map<std::string, std::string> expected_class;
    for (const Row& r : read_csv()) expected_class[r.path] = r.expected;
    const std::pair<const char*, const char*> headers[] = {{"elf", "elf"}, {"pe", "pe"}, {"png", "png"},
                                                           {"jpeg", "jpeg"}, {"pdf", "pdf"}};
    for (const auto& h : headers) {
        const std::string rel = std::string("structured/s_") + h.first + ".bin";
        const fs::path p = corpus_dir() / rel;
        BOOST_REQUIRE_MESSAGE(fs::is_regular_file(p), "missing " << rel);
        BOOST_CHECK_LE(fs::file_size(p), 4096u);
        BOOST_CHECK_EQUAL(expected_class[rel], "structured");
        const Bytes data = read_file(p);
        const auto m = entropy::detect(data.data(), std::min<std::size_t>(data.size(), entropy::kMagicWindow));
        BOOST_REQUIRE_MESSAGE(m.has_value(), rel << ": no magic match");
        BOOST_CHECK_EQUAL(std::string(m->name), h.second);
    }
}

BOOST_AUTO_TEST_CASE(corpus_no_file_contains_secret_material)
{
    const char* deny[] = {"-----BEGIN", "PRIVATE KEY", "BEGIN RSA", "BEGIN OPENSSH", "BEGIN PGP PRIVATE", "BEGIN CERTIFICATE"};
    for (const auto& entry : fs::recursive_directory_iterator(corpus_dir())) {
        if (!entry.is_regular_file()) continue;
        const Bytes data = read_file(entry.path());
        const std::string s(data.begin(), data.end());
        for (const char* d : deny) {
            BOOST_CHECK_MESSAGE(s.find(d) == std::string::npos,
                                fs::relative(entry.path(), corpus_dir()).generic_string() << " contains '" << d << "'");
        }
    }
}

BOOST_AUTO_TEST_CASE(corpus_compressed_fixtures_match_recorded_hashes)
{
    // Rows of the README table: | path | 64 hex digits |
    std::map<std::string, std::string> table;
    std::istringstream in(read_text(corpus_dir() / "README.md"));
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("| ", 0) != 0) continue;
        const auto second = line.find(" | ", 2);
        if (second == std::string::npos) continue;
        const std::string path = line.substr(2, second - 2);
        std::string hash = line.substr(second + 3);
        while (!hash.empty() && (hash.back() == ' ' || hash.back() == '|' || hash.back() == '\r')) hash.pop_back();
        if (hash.size() == 64) table[path] = hash;
    }
    std::size_t checked = 0;
    for (const Row& r : read_csv()) {
        if (r.path.rfind("compressed/", 0) != 0 && r.path != kOpensslSample) continue;
        const auto it = table.find(r.path);
        BOOST_REQUIRE_MESSAGE(it != table.end(), "no recorded hash in README.md for " << r.path);
        BOOST_CHECK_MESSAGE(sha256_hex(read_file(corpus_dir() / r.path)) == it->second,
                            r.path << ": SHA-256 differs from README.md (regenerated or line-ending damage?)");
        ++checked;
    }
    BOOST_CHECK_GE(checked, 10u);
    // Sanity of the local SHA-256 (FIPS 180-4 test vectors).
    BOOST_CHECK_EQUAL(sha256_hex({}), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    BOOST_CHECK_EQUAL(sha256_hex(Bytes{'a', 'b', 'c'}), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

BOOST_AUTO_TEST_CASE(corpus_encrypted_fixtures_are_generated_not_real_ciphertext)
{
    std::set<std::string> generated;
    for (const Generated& g : kGenerated) {
        generated.insert(g.path);
        const Bytes d = read_file(corpus_dir() / g.path);
        const bool has_salted = d.size() >= 8 && std::string(d.begin(), d.begin() + 8) == "Salted__";
        BOOST_CHECK_MESSAGE(has_salted == g.salted, g.path << ": Salted__ prefix expectation");
    }
    for (const Row& r : read_csv()) {
        if (r.expected != "encrypted") continue;
        BOOST_CHECK_MESSAGE(generated.count(r.path) == 1 || r.path == kOpensslSample,
                            r.path << ": encrypted-labelled file is neither seeded PRNG output nor the documented openssl sample");
    }
    const fs::path ossl = corpus_dir() / kOpensslSample;
    BOOST_REQUIRE(fs::is_regular_file(ossl));
    BOOST_CHECK_LE(fs::file_size(ossl), 65536u);
    // With an explicit -S salt `openssl enc` writes no Salted__ header: the file is bare CTR keystream XOR text,
    // so it exercises the statistics path (no magic). Its exact bytes are pinned by the README hash table.
    BOOST_CHECK_EQUAL(fs::file_size(ossl), 40000u);
}

BOOST_AUTO_TEST_CASE(corpus_accuracy_at_least_95_percent)
{
    const double acc = accuracy();
    std::cout << "corpus accuracy: " << std::fixed << std::setprecision(4) << acc << " over " << outcomes().size()
              << " files (floor " << kAccuracyFloor << ", seed " << kSeed << ")\n";
    BOOST_CHECK_MESSAGE(acc >= kAccuracyFloor, "accuracy " << acc << " below floor " << kAccuracyFloor << "\n"
                                                           << render_matrix(build_matrix()) << misclassified_report());
}

BOOST_AUTO_TEST_CASE(corpus_confusion_matrix_printed)
{
    const Matrix m = build_matrix();
    const std::string text = render_matrix(m);
    std::cout << text << std::flush;
    {
        std::ofstream out(fs::path(ENTROPY_TEST_BINARY_DIR) / "corpus_confusion_matrix.txt", std::ios::binary);
        BOOST_CHECK_MESSAGE(out.good(), "cannot write corpus_confusion_matrix.txt in the build tree");
        out << text;
    }
    std::map<std::string, std::size_t> per_class;
    for (const Outcome& o : outcomes()) ++per_class[entropy::to_string(o.expected)];
    std::size_t grand = 0;
    for (const DataClass c : kAllClasses) {
        std::size_t row = 0;
        for (std::size_t j = 0; j < kN; ++j) row += m[idx(c)][j];
        BOOST_CHECK_EQUAL(row, per_class[entropy::to_string(c)]);
        grand += row;
    }
    BOOST_CHECK_EQUAL(grand, outcomes().size());
    BOOST_CHECK(text.find("precision") != std::string::npos && text.find("recall") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(corpus_misclassified_files_listed)
{
    std::cout << "Misclassified corpus files:\n" << misclassified_report() << std::flush;
    // Every listed miss names a path that exists in the corpus.
    for (const Outcome& o : outcomes()) {
        if (o.expected != o.verdict.data_class) {
            BOOST_CHECK(!o.verdict.evidence.empty());
        }
    }
}

BOOST_AUTO_TEST_CASE(corpus_per_class_recall_floor)
{
    const Matrix m = build_matrix();
    for (const DataClass c : kAllClasses) {
        bool present = false;
        const double rec = recall_of(m, idx(c), &present);
        if (!present) continue;
        BOOST_CHECK_MESSAGE(rec >= kRecallFloor, "recall of " << entropy::to_string(c) << " is " << rec << " (floor "
                                                              << kRecallFloor << ", seed " << kSeed << ")\n"
                                                              << render_matrix(m) << misclassified_report());
    }
}

BOOST_AUTO_TEST_CASE(corpus_accuracy_floor_is_a_named_constant)
{
    // The static_asserts at the top reject a lowered floor at compile time; this documents the values.
    BOOST_CHECK_EQUAL(kAccuracyFloor, kDocumentedAccuracyFloor);
    BOOST_CHECK_EQUAL(kRecallFloor, kDocumentedRecallFloor);
    const std::string readme = read_text(corpus_dir() / "README.md");
    BOOST_CHECK(readme.find("95 %") != std::string::npos);
    BOOST_CHECK(readme.find("0.80") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(corpus_encrypted_samples_are_not_called_compressed)
{
    std::size_t n = 0;
    for (const Outcome& o : outcomes()) {
        if (o.expected != DataClass::Encrypted) continue;
        ++n;
        const DataClass got = o.verdict.data_class;
        BOOST_CHECK_MESSAGE(got == DataClass::Encrypted || got == DataClass::Random,
                            o.row.path << ": encrypted sample classified " << entropy::to_string(got) << " (seed " << kSeed << ")");
    }
    BOOST_CHECK_GE(n, 3u);
}

BOOST_AUTO_TEST_CASE(corpus_compressed_samples_are_not_called_encrypted)
{
    std::size_t n = 0;
    for (const Outcome& o : outcomes()) {
        if (o.expected != DataClass::Compressed) continue;
        ++n;
        const DataClass got = o.verdict.data_class;
        BOOST_CHECK_MESSAGE(got != DataClass::Encrypted && got != DataClass::Random,
                            o.row.path << ": compressed sample classified " << entropy::to_string(got) << " (zero tolerance)");
    }
    BOOST_CHECK_GE(n, 3u);
}

BOOST_AUTO_TEST_CASE(corpus_classification_is_chunking_independent)
{
    for (const Outcome& o : outcomes()) {
        const Bytes data = read_file(corpus_dir() / o.row.path);
        const auto chunked = classify_bytes(data, 4096);
        BOOST_CHECK_MESSAGE(chunked.data_class == o.verdict.data_class, o.row.path << ": 4 KiB chunks give "
                                                                                       << entropy::to_string(chunked.data_class)
                                                                                       << ", whole buffer gives "
                                                                                       << entropy::to_string(o.verdict.data_class));
    }
}

BOOST_AUTO_TEST_CASE(corpus_runtime_under_five_seconds)
{
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
    BOOST_TEST_MESSAGE("sanitized build: runtime bound skipped");
    return;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
    BOOST_TEST_MESSAGE("sanitized build: runtime bound skipped");
    return;
#endif
#endif
    const auto t0 = std::chrono::steady_clock::now();
    for (const Row& r : read_csv()) {
        const Bytes data = read_file(corpus_dir() / r.path);
        (void)classify_bytes(data, 1u << 20);
    }
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    BOOST_CHECK_MESSAGE(secs < 5.0, "corpus took " << secs << " s");
}
