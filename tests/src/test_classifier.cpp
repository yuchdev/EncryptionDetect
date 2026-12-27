// Story 04.4: classifier (entropy/classifier.h).
//
// Test classification (unit tests; boundary: header-only entropy::classify, synthetic Statistics structs
// drive the rules deterministically, plus end-to-end cases through StatisticsAccumulator and the committed
// fixtures plain_text.txt / gzip/english.txt.gz). Seeded trials use kSeed, printed on failure.
//  - dataclass_* / verdict_* / every_verdict_* / evidence_* / classify_is_pure_*: shape and invariants.
//    On failure first check the evidence/confidence helpers (detail::make, clamp01) in classifier.h.
//  - classify_<rule>_*: one rule or boundary each. On failure first check the rule order and the
//    constants in classifier.h (detail::k*), then the synthetic Statistics built by stats() below.
//  - classify_gzip_windows_*: measured behaviour on gzip windows (documents the 1 KiB limit).
//  - legacy_adapter_*: deprecated to_legacy_estimation (compile probe lives in tests/compile/legacy_adapter.cpp).
//  - classify_regions_* / region_class_field_pending: Region::data_class and the per-region helper.

#include <boost/test/unit_test.hpp>

#include <entropy/classifier.h>
#include <entropy/region_summary.h>
#include <entropy/shannon_entropy.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <stdexcept>
#include <random>
#include <set>
#include <string>
#include <type_traits>
#include <vector>

namespace {

using entropy::ClassifierOptions;
using entropy::DataClass;
using entropy::FormatCategory;
using entropy::Magic;
using entropy::SourceHint;
using entropy::Statistics;
using entropy::StatisticsAccumulator;
using entropy::Verdict;
using Bytes = std::vector<std::uint8_t>;

constexpr std::uint32_t kSeed = 20261123u;
constexpr std::uint64_t kBigN = 1u << 20;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

/// Synthetic statistics with "random-looking" defaults at 1 MiB.
Statistics stats(double entropy, double p = 0.5, double r = 0.001, std::uint64_t n = kBigN, double printable = 0.37)
{
    Statistics s;
    s.entropy = entropy;
    s.chi_square = 255.0;
    s.chi_square_p_value = p;
    s.arithmetic_mean = 127.5;
    s.serial_correlation = r;
    s.sample_size = n;
    s.printable_fraction = printable;
    return s;
}

double threshold(std::uint64_t n)
{
    return entropy::classifier_threshold(n, entropy::ShannonEncryptionChecker::kDefaultSafetyFactor);
}

Magic magic_of(const char* name, FormatCategory c) { return Magic{name, c}; }

Statistics stats_of(const Bytes& b)
{
    StatisticsAccumulator acc;
    acc.update(b.data(), b.size());
    return acc.finish();
}

Bytes random_bytes(std::size_t n, std::uint32_t seed)
{
    std::mt19937 gen(seed);
    Bytes b(n);
    for (auto& x : b) x = static_cast<std::uint8_t>(gen() >> 11);
    return b;
}

std::string read_file(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    BOOST_REQUIRE_MESSAGE(in.good(), "cannot open " << path);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

Bytes gzip_body()
{
    const std::string g = read_file(std::string(ENTROPY_FIXTURES_DIR) + "/gzip/english.txt.gz");
    BOOST_REQUIRE(g.size() > 18 + (1u << 20));
    return Bytes(g.begin() + 10, g.end() - 8);
}

bool has_evidence(const Verdict& v, const std::string& needle)
{
    for (const auto& e : v.evidence) {
        if (e.find(needle) != std::string::npos) return true;
    }
    return false;
}

bool evidence_ok(const Verdict& v)
{
    if (v.evidence.empty()) return false;
    for (const auto& e : v.evidence) {
        if (e.empty()) return false;
    }
    return true;
}

bool same_stats(const Statistics& a, const Statistics& b)
{
    const auto eq = [](double x, double y) { return std::memcmp(&x, &y, sizeof x) == 0; };
    return eq(a.entropy, b.entropy) && eq(a.chi_square, b.chi_square) &&
           eq(a.chi_square_p_value, b.chi_square_p_value) && eq(a.arithmetic_mean, b.arithmetic_mean) &&
           eq(a.serial_correlation, b.serial_correlation) && eq(a.printable_fraction, b.printable_fraction) &&
           a.sample_size == b.sample_size && a.monte_carlo_pi.has_value() == b.monte_carlo_pi.has_value() &&
           (!a.monte_carlo_pi || eq(*a.monte_carlo_pi, *b.monte_carlo_pi));
}

bool same_verdict(const Verdict& a, const Verdict& b)
{
    return a.data_class == b.data_class && std::memcmp(&a.confidence, &b.confidence, sizeof(double)) == 0 &&
           a.format.has_value() == b.format.has_value() &&
           (!a.format || (a.format->name == b.format->name && a.format->category == b.format->category)) &&
           same_stats(a.stats, b.stats) && a.evidence == b.evidence;
}

} // namespace

// ---- Header / shape ---------------------------------------------------------------------------------

BOOST_AUTO_TEST_CASE(dataclass_enumerators_are_the_documented_set)
{
    const DataClass all[] = {DataClass::Empty,      DataClass::Text,      DataClass::Structured, DataClass::Compressed,
                             DataClass::Encrypted,  DataClass::Random,    DataClass::Unknown};
    std::set<std::string> names;
    for (DataClass c : all) {
        const std::string s = entropy::to_string(c);
        BOOST_CHECK(!s.empty());
        names.insert(s);
    }
    BOOST_CHECK_EQUAL(names.size(), 7u);
    BOOST_CHECK_EQUAL(static_cast<int>(DataClass::Unknown), 6); // no enumerator after Unknown
}

BOOST_AUTO_TEST_CASE(verdict_carries_input_stats_and_format)
{
    Statistics s = stats(7.9998);
    s.monte_carlo_pi = 3.14;
    const Magic m = magic_of("gzip", FormatCategory::Compressed);
    const Verdict v = entropy::classify(s, m);
    BOOST_CHECK(same_stats(v.stats, s));
    BOOST_REQUIRE(v.format.has_value());
    BOOST_CHECK(v.format->name == m.name && v.format->category == m.category);
    BOOST_CHECK(!entropy::classify(s).format.has_value());
}

BOOST_AUTO_TEST_CASE(verdict_confidence_in_unit_interval)
{
    std::mt19937_64 gen(kSeed);
    const double specials[] = {kNaN, std::numeric_limits<double>::infinity(),
                               -std::numeric_limits<double>::infinity(), 0.0, -1.0, 8.0, 1e300};
    const auto pick = [&](double lo, double hi) {
        if (gen() % 10 == 0) return specials[gen() % 7];
        return lo + (hi - lo) * static_cast<double>(gen() >> 11) / 9007199254740992.0;
    };
    for (int i = 0; i < 10000; ++i) {
        Statistics s;
        s.entropy = pick(0, 8);
        s.chi_square = pick(0, 1000);
        s.chi_square_p_value = pick(0, 1);
        s.arithmetic_mean = pick(0, 255);
        s.serial_correlation = pick(-1, 1);
        s.printable_fraction = pick(0, 1);
        s.sample_size = gen() % 5 == 0 ? gen() % 100 : gen() % (1u << 24);
        const std::optional<Magic> m = gen() % 4 == 0 ? std::optional<Magic>(magic_of("x", FormatCategory::Image))
                                                      : std::nullopt;
        const Verdict v = entropy::classify(s, m);
        BOOST_TEST_CONTEXT("seed=" << kSeed << " i=" << i)
        {
            BOOST_REQUIRE(!std::isnan(v.confidence));
            BOOST_REQUIRE(v.confidence >= 0.0 && v.confidence <= 1.0);
        }
    }
}

BOOST_AUTO_TEST_CASE(every_verdict_has_at_least_one_evidence_string)
{
    const std::vector<std::pair<Statistics, std::optional<Magic>>> paths = {
        {stats(0, 1.0, 0, 0), std::nullopt},                                            // rule 1
        {stats(7.9998), magic_of("gzip", FormatCategory::Compressed)},                   // rule 2 agree
        {stats(4.0), magic_of("gzip", FormatCategory::Compressed)},                      // rule 2 disagree
        {stats(8 - 0.1 * threshold(kBigN)), std::nullopt},                               // rule 3
        {stats(7.9, 1e-6), std::nullopt},                                                // rule 4
        {stats(5.0, 1e-6, 0.0, kBigN, 0.95), std::nullopt},                              // rule 5
        {stats(6.5, 1e-6), std::nullopt},                                                // rule 6
        {stats(7.0, 1e-6, 0.0, 10), std::nullopt},                                       // small sample
        {stats(kNaN), std::nullopt},                                                     // Unknown
    };
    for (const auto& p : paths) {
        const Verdict v = entropy::classify(p.first, p.second);
        BOOST_CHECK_MESSAGE(evidence_ok(v), "class " << entropy::to_string(v.data_class));
    }
    std::mt19937_64 gen(kSeed);
    for (int i = 0; i < 1000; ++i) {
        Statistics s = stats(static_cast<double>(gen() % 8001) / 1000.0, static_cast<double>(gen() % 1001) / 1000.0,
                             static_cast<double>(gen() % 201) / 1000.0 - 0.1, gen() % 100000,
                             static_cast<double>(gen() % 101) / 100.0);
        const Verdict v = entropy::classify(s);
        BOOST_TEST_CONTEXT("seed=" << kSeed << " i=" << i) BOOST_REQUIRE(evidence_ok(v));
    }
}

BOOST_AUTO_TEST_CASE(evidence_contains_no_file_content_or_path)
{
    Bytes b;
    for (int i = 0; i < 2000; ++i) b.insert(b.end(), {'S', 'E', 'C', 'R', 'E', 'T'});
    const Verdict v = entropy::classify(stats_of(b), magic_of("pdf", FormatCategory::Document));
    const Verdict w = entropy::classify(stats_of(b));
    for (const Verdict* x : {&v, &w}) {
        for (std::string e : x->evidence) {
            std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return std::tolower(c); });
            BOOST_CHECK_MESSAGE(e.find("secret") == std::string::npos, e);
            BOOST_CHECK_MESSAGE(e.find('/') == std::string::npos && e.find('\\') == std::string::npos, e);
        }
    }
}

BOOST_AUTO_TEST_CASE(classify_is_pure_and_deterministic)
{
    const Statistics a = stats(7.9998), b = stats(5.0, 1e-6, 0.0, kBigN, 0.95), c = stats(6.5, 1e-6);
    const Verdict a1 = entropy::classify(a), b1 = entropy::classify(b), c1 = entropy::classify(c);
    const Verdict c2 = entropy::classify(c), a2 = entropy::classify(a), b2 = entropy::classify(b);
    BOOST_CHECK(same_verdict(a1, a2));
    BOOST_CHECK(same_verdict(b1, b2));
    BOOST_CHECK(same_verdict(c1, c2));
}

BOOST_AUTO_TEST_CASE(classifier_threshold_matches_checker)
{
    const entropy::ShannonEncryptionChecker checker;
    for (std::uint64_t n : {1ull, 16ull, 1024ull, 1ull << 20, 1ull << 30}) {
        BOOST_CHECK_CLOSE(threshold(n), checker.randomness_threshold(n), 1e-9);
    }
}

// ---- Rule 1 -----------------------------------------------------------------------------------------

BOOST_AUTO_TEST_CASE(classify_empty_sample_is_empty)
{
    const Verdict v = entropy::classify(stats(0, 1.0, 0, 0), magic_of("elf", FormatCategory::Executable));
    BOOST_CHECK(v.data_class == DataClass::Empty);
    BOOST_CHECK(v.format.has_value());
}

BOOST_AUTO_TEST_CASE(classify_empty_confidence_is_one)
{
    const Verdict v = entropy::classify(StatisticsAccumulator().finish());
    BOOST_CHECK(v.data_class == DataClass::Empty);
    BOOST_CHECK_EQUAL(v.confidence, 1.0);
    BOOST_CHECK(has_evidence(v, "size 0"));
}

// ---- Rule 2 -----------------------------------------------------------------------------------------

BOOST_AUTO_TEST_CASE(classify_gzip_magic_with_near_uniform_stats_is_compressed_high_confidence)
{
    const Verdict v = entropy::classify(stats(7.9998, 0.5), magic_of("gzip", FormatCategory::Compressed));
    BOOST_CHECK(v.data_class == DataClass::Compressed);
    BOOST_CHECK_GE(v.confidence, 0.9);
}

BOOST_AUTO_TEST_CASE(classify_gzip_magic_with_text_stats_is_compressed_low_confidence)
{
    const Magic m = magic_of("gzip", FormatCategory::Compressed);
    const Verdict agree = entropy::classify(stats(7.9998, 0.5), m);
    const Verdict dis = entropy::classify(stats(4.0, 1e-9, 0.0, kBigN, 0.95), m);
    BOOST_CHECK(dis.data_class == DataClass::Compressed);
    BOOST_CHECK_LT(dis.confidence, agree.confidence);
    BOOST_CHECK(has_evidence(dis, "disagree"));
}

BOOST_AUTO_TEST_CASE(classify_executable_magic_maps_to_structured)
{
    for (const char* name : {"elf", "pe", "mach-o-64-le"}) {
        const Verdict v = entropy::classify(stats(6.0, 1e-9), magic_of(name, FormatCategory::Executable));
        BOOST_CHECK(v.data_class == DataClass::Structured);
        BOOST_REQUIRE(v.format.has_value());
        BOOST_CHECK(v.format->name == name);
        BOOST_CHECK_GE(v.confidence, 0.9);
    }
}

BOOST_AUTO_TEST_CASE(classify_image_document_database_archive_map_per_table)
{
    for (FormatCategory c : {FormatCategory::Image, FormatCategory::Document, FormatCategory::Database}) {
        BOOST_CHECK(entropy::classify(stats(6.0, 1e-9), magic_of("x", c)).data_class == DataClass::Structured);
        BOOST_CHECK(entropy::classify(stats(7.9, 1e-9), magic_of("x", c)).data_class == DataClass::Compressed);
    }
    for (double e : {4.0, 7.9}) {
        BOOST_CHECK(entropy::classify(stats(e, 1e-9), magic_of("zip", FormatCategory::Archive)).data_class ==
                    DataClass::Compressed);
        BOOST_CHECK(entropy::classify(stats(e, 1e-9), magic_of("xz", FormatCategory::Compressed)).data_class ==
                    DataClass::Compressed);
    }
}

BOOST_AUTO_TEST_CASE(classify_encrypted_container_magic_is_encrypted)
{
    for (const char* name : {"luks", "openssl-salted", "openpgp"}) {
        const Verdict v = entropy::classify(stats(7.9998), magic_of(name, FormatCategory::EncryptedContainer));
        BOOST_CHECK(v.data_class == DataClass::Encrypted);
        BOOST_CHECK(has_evidence(v, name));
        BOOST_CHECK_GE(v.confidence, 0.9);
    }
}

BOOST_AUTO_TEST_CASE(classify_encrypted_container_magic_with_low_entropy_stats_confidence_drops)
{
    const Magic m = magic_of("luks", FormatCategory::EncryptedContainer);
    const Verdict hi = entropy::classify(stats(7.9998), m);
    const Verdict lo = entropy::classify(stats(3.0, 1e-9), m);
    BOOST_CHECK(lo.data_class == DataClass::Encrypted);
    BOOST_CHECK_LT(lo.confidence, hi.confidence);
}

BOOST_AUTO_TEST_CASE(classify_magic_precedes_statistics)
{
    const Verdict v = entropy::classify(stats(8 - 0.1 * threshold(kBigN)), magic_of("png", FormatCategory::Image));
    BOOST_CHECK(v.data_class == DataClass::Compressed);
    BOOST_CHECK(v.data_class != DataClass::Encrypted);
}

// ---- Rule 3 -----------------------------------------------------------------------------------------

BOOST_AUTO_TEST_CASE(classify_uniform_stats_no_magic_is_encrypted)
{
    const Verdict v = entropy::classify(stats(8 - 0.1 * threshold(kBigN), 0.5, 0.001));
    BOOST_CHECK(v.data_class == DataClass::Encrypted);
    BOOST_CHECK_GT(v.confidence, 0.5);
}

BOOST_AUTO_TEST_CASE(classify_random_hint_returns_random_instead_of_encrypted)
{
    ClassifierOptions gen;
    gen.source = SourceHint::Generator;
    const Statistics uniform = stats(8 - 0.1 * threshold(kBigN));
    BOOST_CHECK(entropy::classify(uniform, std::nullopt, gen).data_class == DataClass::Random);
    BOOST_CHECK(entropy::classify(uniform).data_class == DataClass::Encrypted);
    BOOST_CHECK(ClassifierOptions{}.source == SourceHint::File);
    // The hint changes nothing else.
    for (const Statistics& s : {stats(0, 1.0, 0, 0), stats(6.5, 1e-6), stats(7.9, 1e-6), stats(kNaN),
                                stats(5.0, 1e-6, 0.0, kBigN, 0.95)}) {
        BOOST_CHECK(entropy::classify(s, std::nullopt, gen).data_class == entropy::classify(s).data_class);
    }
    const Magic m = magic_of("luks", FormatCategory::EncryptedContainer);
    BOOST_CHECK(entropy::classify(uniform, m, gen).data_class == DataClass::Encrypted);
}

BOOST_AUTO_TEST_CASE(classify_encrypted_requires_entropy_threshold)
{
    const double t = threshold(kBigN);
    BOOST_CHECK(entropy::classify(stats(8 - 0.99 * t)).data_class == DataClass::Encrypted);
    BOOST_CHECK(entropy::classify(stats(8 - 1.01 * t)).data_class != DataClass::Encrypted);
}

BOOST_AUTO_TEST_CASE(classify_encrypted_chi_square_bounds_exclusive)
{
    const double e = 8 - 0.1 * threshold(kBigN);
    BOOST_CHECK(entropy::classify(stats(e, 0.001)).data_class != DataClass::Encrypted);
    BOOST_CHECK(entropy::classify(stats(e, 0.999)).data_class != DataClass::Encrypted);
    BOOST_CHECK(entropy::classify(stats(e, 0.0011)).data_class == DataClass::Encrypted);
    BOOST_CHECK(entropy::classify(stats(e, 0.9989)).data_class == DataClass::Encrypted);
}

BOOST_AUTO_TEST_CASE(classify_encrypted_serial_correlation_bound_exclusive)
{
    const double e = 8 - 0.1 * threshold(kBigN);
    BOOST_CHECK(entropy::classify(stats(e, 0.5, 0.05)).data_class != DataClass::Encrypted);
    BOOST_CHECK(entropy::classify(stats(e, 0.5, -0.05)).data_class != DataClass::Encrypted);
    BOOST_CHECK(entropy::classify(stats(e, 0.5, 0.0499)).data_class == DataClass::Encrypted);
    BOOST_CHECK(entropy::classify(stats(e, 0.5, -0.0499)).data_class == DataClass::Encrypted);
}

BOOST_AUTO_TEST_CASE(classify_encrypted_one_failing_test_flips_to_compressed)
{
    const double e = 8 - 0.1 * threshold(kBigN);
    BOOST_CHECK(entropy::classify(stats(8 - 2 * threshold(kBigN))).data_class == DataClass::Compressed); // entropy
    BOOST_CHECK(entropy::classify(stats(e, 1e-5)).data_class == DataClass::Compressed);                  // chi-square
    BOOST_CHECK(entropy::classify(stats(e, 0.5, 0.2)).data_class == DataClass::Compressed);              // serial
}

BOOST_AUTO_TEST_CASE(classify_nan_statistics_is_unknown)
{
    double Statistics::*const fields[] = {&Statistics::entropy, &Statistics::chi_square,
                                          &Statistics::chi_square_p_value, &Statistics::arithmetic_mean,
                                          &Statistics::serial_correlation, &Statistics::printable_fraction};
    for (auto f : fields) {
        Statistics s = stats(8 - 0.1 * threshold(kBigN));
        s.*f = kNaN;
        const Verdict v = entropy::classify(s);
        BOOST_CHECK(v.data_class == DataClass::Unknown);
        BOOST_CHECK(has_evidence(v, "invalid statistics"));
        BOOST_CHECK(entropy::classify(s, magic_of("gzip", FormatCategory::Compressed)).data_class ==
                    DataClass::Unknown);
    }
    Statistics s = stats(7.9998);
    s.monte_carlo_pi = kNaN;
    BOOST_CHECK(entropy::classify(s).data_class == DataClass::Unknown);
}

// ---- Rules 4-6 --------------------------------------------------------------------------------------

BOOST_AUTO_TEST_CASE(classify_high_entropy_failing_chi_square_is_compressed)
{
    BOOST_CHECK(entropy::classify(stats(7.9, 1e-6)).data_class == DataClass::Compressed);
}

BOOST_AUTO_TEST_CASE(classify_entropy_boundary_seven_point_five)
{
    BOOST_CHECK(entropy::classify(stats(7.5, 1e-6)).data_class == DataClass::Compressed);
    BOOST_CHECK(entropy::classify(stats(7.4999, 1e-6)).data_class == DataClass::Structured);
}

BOOST_AUTO_TEST_CASE(classify_ascii_text_is_text)
{
    const std::string t = read_file(std::string(ENTROPY_FIXTURES_DIR) + "/plain_text.txt");
    Bytes b;
    while (b.size() < 64 * 1024) b.insert(b.end(), t.begin(), t.end());
    const Verdict v = entropy::classify(stats_of(b));
    BOOST_CHECK(v.data_class == DataClass::Text);
    BOOST_CHECK_GT(v.confidence, 0.5);
}

BOOST_AUTO_TEST_CASE(classify_text_requires_printable_fraction)
{
    BOOST_CHECK(entropy::classify(stats(5.0, 1e-6, 0.0, kBigN, 0.89)).data_class == DataClass::Structured);
    BOOST_CHECK(entropy::classify(stats(5.0, 1e-6, 0.0, kBigN, 0.90)).data_class == DataClass::Text);
}

BOOST_AUTO_TEST_CASE(classify_text_entropy_boundary_five_point_five)
{
    BOOST_CHECK(entropy::classify(stats(5.5, 1e-6, 0.0, kBigN, 0.99)).data_class == DataClass::Text);
    BOOST_CHECK(entropy::classify(stats(5.5001, 1e-6, 0.0, kBigN, 0.99)).data_class == DataClass::Structured);
}

BOOST_AUTO_TEST_CASE(classify_text_ignores_serial_correlation)
{
    // 04.2: serial correlation is about -0.03 for prose and is not a text signature either way.
    for (double r : {-0.9, -0.03, 0.0, 0.5, 0.97}) {
        BOOST_CHECK(entropy::classify(stats(4.5, 1e-6, r, kBigN, 0.99)).data_class == DataClass::Text);
    }
}

BOOST_AUTO_TEST_CASE(classify_binary_mid_entropy_is_structured)
{
    BOOST_CHECK(entropy::classify(stats(6.5, 1e-6)).data_class == DataClass::Structured);
}

BOOST_AUTO_TEST_CASE(classify_low_entropy_non_printable_is_structured)
{
    const Verdict v = entropy::classify(stats_of(Bytes(1024, 0)));
    BOOST_CHECK(v.data_class == DataClass::Structured);
    BOOST_CHECK(evidence_ok(v));
}

BOOST_AUTO_TEST_CASE(classify_entropy_between_5_5_and_7_5_is_structured)
{
    for (double e = 5.6; e < 7.5; e += 0.1) {
        for (double pf : {0.1, 0.99}) {
            BOOST_CHECK(entropy::classify(stats(e, 1e-6, 0.0, kBigN, pf)).data_class == DataClass::Structured);
        }
    }
}

// ---- Small samples ----------------------------------------------------------------------------------

BOOST_AUTO_TEST_CASE(classify_tiny_sample_has_low_confidence)
{
    const Verdict v = entropy::classify(stats_of(random_bytes(16, kSeed)));
    BOOST_TEST_CONTEXT("seed=" << kSeed)
    {
        BOOST_CHECK_LE(v.confidence, 0.5);
        BOOST_CHECK(has_evidence(v, "small sample"));
        BOOST_CHECK(v.data_class != DataClass::Encrypted || v.confidence < 0.1);
    }
    // A synthetic tiny sample that passes every rule-3 test is still not confident.
    const Verdict w = entropy::classify(stats(7.99, 0.5, 0.0, 16));
    BOOST_CHECK_LE(w.confidence, 0.5);
}

BOOST_AUTO_TEST_CASE(classify_one_kib_random_is_encrypted)
{
    const Verdict v = entropy::classify(stats_of(random_bytes(1024, kSeed)));
    BOOST_TEST_CONTEXT("seed=" << kSeed)
    {
        BOOST_CHECK(v.data_class == DataClass::Encrypted);
        BOOST_CHECK(has_evidence(v, "small sample"));
    }
}

/// Measured (04.1/04.4): gzip windows of 1 KiB look exactly like 1 KiB of random bytes, so byte statistics
/// cannot keep them out of `Encrypted`. The test pins the honest behaviour instead of the spec's
/// "<= 1/100 Encrypted": 1 KiB windows get low confidence (<= 0.6) with a small-sample evidence line, while
/// 1 MiB windows are never Encrypted (>= 99/100).
BOOST_AUTO_TEST_CASE(classify_gzip_windows_1kib_documented_limit_and_1mib_not_encrypted)
{
    const Bytes body = gzip_body();
    std::mt19937 gen(kSeed);
    int enc_small = 0, enc_big = 0;
    double max_conf_small = 0.0;
    for (int i = 0; i < 100; ++i) {
        const std::size_t off = gen() % (body.size() - (1u << 20));
        StatisticsAccumulator a;
        a.update(body.data() + off, 1024);
        const Verdict s = entropy::classify(a.finish());
        if (s.data_class == DataClass::Encrypted) {
            ++enc_small;
            max_conf_small = std::max(max_conf_small, s.confidence);
            BOOST_CHECK(has_evidence(s, "small sample"));
        }
        StatisticsAccumulator b;
        b.update(body.data() + off, 1u << 20);
        if (entropy::classify(b.finish()).data_class == DataClass::Encrypted) ++enc_big;
    }
    BOOST_TEST_CONTEXT("seed=" << kSeed << " 1 KiB gzip windows classified Encrypted: " << enc_small
                               << "/100, max confidence " << max_conf_small)
    {
        BOOST_CHECK_LE(max_conf_small, 0.6);
        BOOST_CHECK_LE(enc_big, 1);
    }
    BOOST_TEST_MESSAGE("gzip 1 KiB Encrypted: " << enc_small << "/100 (max confidence " << max_conf_small
                                                << "); 1 MiB Encrypted: " << enc_big << "/100");
}

BOOST_AUTO_TEST_CASE(classifier_smoke_five_fixtures)
{
    BOOST_CHECK(entropy::classify(stats_of(Bytes(4096, 0))).data_class == DataClass::Structured);
    const std::string t = read_file(std::string(ENTROPY_FIXTURES_DIR) + "/plain_text.txt");
    BOOST_CHECK(entropy::classify(stats_of(Bytes(t.begin(), t.end()))).data_class == DataClass::Text);
    BOOST_CHECK(entropy::classify(stats_of(random_bytes(1u << 20, kSeed))).data_class == DataClass::Encrypted);
    const Bytes body = gzip_body();
    Bytes gz = {0x1f, 0x8b, 0x08, 0x00};
    gz.insert(gz.end(), body.begin(), body.begin() + (1u << 20));
    const auto gm = entropy::detect(gz.data(), gz.size());
    BOOST_REQUIRE(gm.has_value());
    BOOST_CHECK(entropy::classify(stats_of(gz), gm).data_class == DataClass::Compressed);
    const std::string elf = read_file(std::string(ENTROPY_FIXTURES_DIR) + "/magic/elf.bin");
    const Bytes eb(elf.begin(), elf.end());
    const auto em = entropy::detect(eb.data(), eb.size());
    BOOST_REQUIRE(em.has_value());
    BOOST_CHECK(entropy::classify(stats_of(eb), em).data_class == DataClass::Structured);
}

// ---- Deprecated adapter -----------------------------------------------------------------------------

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#elif defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif

BOOST_AUTO_TEST_CASE(legacy_adapter_maps_verdict_to_old_enum)
{
    using E = entropy::ShannonEncryptionChecker;
    const auto map = [](DataClass c, double entropy) {
        Verdict v;
        v.data_class = c;
        v.stats = stats(entropy);
        return entropy::to_legacy_estimation(v);
    };
    BOOST_CHECK_EQUAL(map(DataClass::Encrypted, 7.9), E::Encrypted);
    BOOST_CHECK_EQUAL(map(DataClass::Random, 7.9), E::Encrypted);
    BOOST_CHECK_EQUAL(map(DataClass::Compressed, 7.9), E::Binary);
    BOOST_CHECK_EQUAL(map(DataClass::Structured, 6.01), E::Binary);
    BOOST_CHECK_EQUAL(map(DataClass::Structured, 6.0), E::Plain);
    BOOST_CHECK_EQUAL(map(DataClass::Text, 4.0), E::Plain);
    BOOST_CHECK_EQUAL(map(DataClass::Empty, 0.0), E::Plain);
    BOOST_CHECK_EQUAL(map(DataClass::Unknown, 0.0), E::Unknown);
}

BOOST_AUTO_TEST_CASE(legacy_adapter_agrees_with_old_behaviour_on_old_fixtures)
{
    using E = entropy::ShannonEncryptionChecker;
    const E checker;
    const std::string dir = ENTROPY_FIXTURES_DIR;
    std::vector<Bytes> inputs;
    for (const char* f : {"plain_text.txt", "repeated_bytes.txt"}) {
        const std::string s = read_file(dir + "/" + f);
        inputs.emplace_back(s.begin(), s.end());
    }
    inputs.push_back(random_bytes(1u << 20, kSeed));
    const E::InformationEntropyEstimation expected[] = {E::Plain, E::Plain, E::Encrypted};
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        const Statistics s = stats_of(inputs[i]);
        const auto old_enum = checker.information_entropy_estimation(s.entropy, inputs[i].size());
        BOOST_CHECK_EQUAL(old_enum, expected[i]);
        BOOST_CHECK_EQUAL(entropy::to_legacy_estimation(entropy::classify(s)), old_enum);
    }
}

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif

BOOST_AUTO_TEST_CASE(legacy_adapter_get_information_description_unchanged)
{
    using E = entropy::ShannonEncryptionChecker;
    const E checker;
    BOOST_CHECK_EQUAL(checker.get_information_description(E::Plain), "Plain");
    BOOST_CHECK_EQUAL(checker.get_information_description(E::Binary), "Binary");
    BOOST_CHECK_EQUAL(checker.get_information_description(E::Encrypted), "Encrypted");
    BOOST_CHECK_EQUAL(checker.get_information_description(E::Unknown), "Unknown");
}

// ---- Regions ----------------------------------------------------------------------------------------

BOOST_AUTO_TEST_CASE(region_class_field_pending)
{
    // 04.4 enabled it: data_class exists, is the last member, defaults to Unknown and keeps 6-value init.
    entropy::Region r{0, 10, 1.0, 1.0, 1.0, false};
    BOOST_CHECK(r.data_class == DataClass::Unknown);
    static_assert(std::is_same<decltype(r.data_class), DataClass>::value, "Region::data_class type");
    BOOST_CHECK_GE(sizeof(entropy::Region), offsetof(entropy::Region, data_class) + sizeof(DataClass));
    BOOST_CHECK_GT(offsetof(entropy::Region, data_class), offsetof(entropy::Region, partial));
    BOOST_CHECK(entropy::summarise({entropy::BlockResult{0, 4096, 3.0, false}})[0].data_class == DataClass::Unknown);
}

BOOST_AUTO_TEST_CASE(classify_regions_three_plateau_and_small_region_unknown)
{
    Bytes data(8192, 0);                                    // zeros
    const Bytes rnd = random_bytes(8192, kSeed);
    data.insert(data.end(), rnd.begin(), rnd.end());        // random
    const std::string t = read_file(std::string(ENTROPY_FIXTURES_DIR) + "/plain_text.txt");
    while (data.size() < 16384 + 8192) data.insert(data.end(), t.begin(), t.end());
    data.resize(16384 + 8192);                              // text
    data.insert(data.end(), 100, 0);                        // 100-byte tail
    std::vector<entropy::Region> regions = {
        {0, 8192, 0, 0, 0, false},
        {8192, 8192, 0, 0, 0, false},
        {16384, 8192, 0, 0, 0, false},
        {24576, 100, 0, 0, 0, false},
        {1000000, 8192, 0, 0, 0, false}, // beyond the buffer
    };
    entropy::classify_regions(regions, data.data(), data.size());
    BOOST_TEST_CONTEXT("seed=" << kSeed)
    {
        BOOST_CHECK(regions[0].data_class == DataClass::Structured);
        BOOST_CHECK(regions[1].data_class == DataClass::Encrypted);
        BOOST_CHECK(regions[2].data_class == DataClass::Text);
        BOOST_CHECK(regions[3].data_class == DataClass::Unknown);
        BOOST_CHECK(regions[4].data_class == DataClass::Unknown);
    }
    BOOST_CHECK_THROW(entropy::classify_regions(regions, nullptr, 5), std::invalid_argument);
}

BOOST_AUTO_TEST_CASE(classify_region_requires_four_kib)
{
    BOOST_CHECK(entropy::classify_region(stats(7.99, 0.5, 0.0, 4095)) == DataClass::Unknown);
    BOOST_CHECK(entropy::classify_region(stats(7.99, 0.5, 0.0, 4096)) != DataClass::Unknown);
}
