// Story 02.1: public ByteHistogram type.
//
// Test classification (unit tests, boundary: header-only entropy::ByteHistogram):
//  - histogram_empty_*: edge; ratified behaviour is entropy()==0.0 and all-zero
//    probabilities. On failure first check the n==0 guard in probabilities().
//  - histogram_update_* / chunked / single_byte: normal+regression; on failure first
//    check the 4-table path of update() (buffers >= 4096 bytes) and its tail loop.
//  - histogram_merge_*: normal/edge; on failure first check merge() and self-merge aliasing.
//  - histogram_total_exceeds_4gib_via_merge: boundary; counts built by repeated
//    self-merge (no 4 GiB allocation). On failure first check for 32-bit truncation.
//  - histogram_probabilities_sum_to_one: tolerance 1e-12 (256 doubles, rounding only).
//  - Randomised content uses a fixed seed (kSeed), printed in every failure message.
//  - The 1 GiB/s throughput benchmark is manual and deferred to 02.4.

#include <boost/test/unit_test.hpp>

#include <entropy/byte_histogram.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <random>
#include <type_traits>
#include <vector>

namespace {

using entropy::ByteHistogram;

/// Fixed seed; printed on failure.
constexpr std::uint32_t kSeed = 20261110u;

std::vector<std::uint8_t> random_bytes(std::size_t n, std::uint32_t seed)
{
    std::mt19937 gen(seed);
    std::vector<std::uint8_t> v(n);
    for (auto& b : v) b = static_cast<std::uint8_t>(gen() & 0xFFu);
    return v;
}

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

std::uint64_t bits_of(double d)
{
    std::uint64_t u;
    static_assert(sizeof(u) == sizeof(d), "unexpected double size");
    std::memcpy(&u, &d, sizeof(u));
    return u;
}

} // namespace

BOOST_AUTO_TEST_CASE(histogram_empty_total_zero_and_counts_zero)
{
    ByteHistogram h;
    BOOST_CHECK_EQUAL(h.total(), 0u);
    for (int i = 0; i < 256; ++i) {
        BOOST_CHECK_EQUAL(h.count(static_cast<std::uint8_t>(i)), 0u);
    }
}

BOOST_AUTO_TEST_CASE(histogram_empty_entropy_and_probabilities_defined)
{
    ByteHistogram h;
    BOOST_CHECK_EQUAL(h.entropy(), 0.0);
    BOOST_CHECK(!std::signbit(h.entropy()));   // never -0.0
    for (double p : h.probabilities()) {
        BOOST_CHECK_EQUAL(p, 0.0);
        BOOST_CHECK(!std::isnan(p));
    }
}

BOOST_AUTO_TEST_CASE(histogram_update_buffer_counts_each_byte)
{
    // Known buffer, both below and above the 4-table threshold; value b appears b % 7 + 1 times.
    for (std::size_t reps : {std::size_t{1}, std::size_t{40}}) {
        std::vector<std::uint8_t> buf;
        std::array<std::uint64_t, 256> expected{};
        for (std::size_t r = 0; r < reps; ++r) {
            for (int b = 0; b < 256; ++b) {
                for (int k = 0; k < b % 7 + 1; ++k) {
                    buf.push_back(static_cast<std::uint8_t>(b));
                    ++expected[b];
                }
            }
        }
        const ByteHistogram h = hist_of(buf);
        BOOST_CHECK_EQUAL(h.total(), buf.size());
        for (int b = 0; b < 256; ++b) {
            BOOST_CHECK_EQUAL(h.count(static_cast<std::uint8_t>(b)), expected[b]);
        }
    }
}

BOOST_AUTO_TEST_CASE(histogram_update_zero_size_is_noop)
{
    const auto buf = random_bytes(1000, kSeed);
    ByteHistogram h = hist_of(buf);
    const ByteHistogram before = h;
    h.update(buf.data(), 0);
    h.update(nullptr, 0);
    BOOST_CHECK_MESSAGE(same(h, before), "seed=" << kSeed);
}

BOOST_AUTO_TEST_CASE(histogram_single_byte_update_equals_buffer_update)
{
    const auto buf = random_bytes(10007, kSeed);
    ByteHistogram one_by_one;
    for (std::uint8_t b : buf) one_by_one.update(b);
    BOOST_CHECK_MESSAGE(same(one_by_one, hist_of(buf)), "seed=" << kSeed);
}

BOOST_AUTO_TEST_CASE(histogram_chunked_update_equals_single_update)
{
    const auto buf = random_bytes(100003, kSeed);
    const std::size_t chunks[] = {1, 3, 4095, 4096, 4097, 8192, 65536};
    ByteHistogram h;
    std::size_t pos = 0, i = 0;
    while (pos < buf.size()) {
        const std::size_t n = std::min(chunks[i++ % (sizeof(chunks) / sizeof(chunks[0]))], buf.size() - pos);
        h.update(buf.data() + pos, n);
        pos += n;
    }
    BOOST_CHECK_MESSAGE(same(h, hist_of(buf)), "seed=" << kSeed);
}

BOOST_AUTO_TEST_CASE(histogram_merge_equals_concatenation)
{
    const auto a = random_bytes(50000, kSeed);
    const auto b = random_bytes(30001, kSeed + 1);
    auto ab = a;
    ab.insert(ab.end(), b.begin(), b.end());

    ByteHistogram merged = hist_of(a);
    merged.merge(hist_of(b));
    BOOST_CHECK_MESSAGE(same(merged, hist_of(ab)), "seeds=" << kSeed << "," << kSeed + 1);
}

BOOST_AUTO_TEST_CASE(histogram_merge_with_empty_is_identity)
{
    const auto a = random_bytes(5000, kSeed);
    const ByteHistogram ha = hist_of(a);

    ByteHistogram left = ha;
    left.merge(ByteHistogram{});
    BOOST_CHECK_MESSAGE(same(left, ha), "seed=" << kSeed);

    ByteHistogram right;
    right.merge(ha);
    BOOST_CHECK_MESSAGE(same(right, ha), "seed=" << kSeed);
}

BOOST_AUTO_TEST_CASE(histogram_reset_clears_counts)
{
    const auto a = random_bytes(5000, kSeed);
    ByteHistogram h = hist_of(a);
    h.reset();
    BOOST_CHECK_EQUAL(h.total(), 0u);
    for (int i = 0; i < 256; ++i) {
        BOOST_CHECK_EQUAL(h.count(static_cast<std::uint8_t>(i)), 0u);
    }
    // Reusable.
    h.update(a.data(), a.size());
    BOOST_CHECK_MESSAGE(same(h, hist_of(a)), "seed=" << kSeed);
}

BOOST_AUTO_TEST_CASE(histogram_counts_are_uint64)
{
    static_assert(std::is_same<decltype(std::declval<const ByteHistogram&>().total()), std::uint64_t>::value,
                  "total() must return uint64_t");
    static_assert(std::is_same<decltype(std::declval<const ByteHistogram&>().count(std::uint8_t{})), std::uint64_t>::value,
                  "count() must return uint64_t");
    BOOST_CHECK(true);
}

BOOST_AUTO_TEST_CASE(histogram_total_exceeds_4gib_via_merge)
{
    // 2^20 bytes: byte value 5 once per 4 bytes (262144), value 200 the rest (786432).
    ByteHistogram h;
    std::vector<std::uint8_t> buf(1u << 20, 200);
    for (std::size_t i = 0; i < buf.size(); i += 4) buf[i] = 5;
    h.update(buf.data(), buf.size());

    const std::uint64_t base5 = h.count(5), base200 = h.count(200);
    BOOST_REQUIRE_EQUAL(base5 + base200, std::uint64_t{1} << 20);

    // 13 self-merges multiply every count by 2^13: total = 2^33 (8 GiB).
    for (int i = 0; i < 13; ++i) h.merge(h);

    BOOST_CHECK_EQUAL(h.total(), std::uint64_t{1} << 33);
    BOOST_CHECK_EQUAL(h.count(5), base5 << 13);
    BOOST_CHECK_EQUAL(h.count(200), base200 << 13);
    BOOST_CHECK(h.count(200) > 0xFFFFFFFFull);
    BOOST_CHECK_EQUAL(h.count(0), 0u);

    // Entropy is unchanged by uniform scaling (p = 1/4, 3/4).
    BOOST_CHECK_CLOSE(h.entropy(), hist_of(buf).entropy(), 1e-9);
}

BOOST_AUTO_TEST_CASE(histogram_probabilities_sum_to_one)
{
    for (std::uint32_t seed : {kSeed, kSeed + 1, kSeed + 2}) {
        for (std::size_t n : {std::size_t{1}, std::size_t{17}, std::size_t{100000}}) {
            const auto p = hist_of(random_bytes(n, seed)).probabilities();
            double sum = 0.0;
            for (double x : p) sum += x;
            BOOST_CHECK_MESSAGE(std::fabs(sum - 1.0) < 1e-12, "seed=" << seed << " n=" << n << " sum=" << sum);
        }
    }
}

BOOST_AUTO_TEST_CASE(histogram_entropy_matches_shannon_entropy_on_probabilities)
{
    const ByteHistogram h = hist_of(random_bytes(77777, kSeed));
    const auto p = h.probabilities();
    const double expected = entropy::shannon_entropy(p.begin(), p.end());
    BOOST_CHECK_MESSAGE(bits_of(h.entropy()) == bits_of(expected), "seed=" << kSeed);
}

BOOST_AUTO_TEST_CASE(histogram_entropy_known_values)
{
    ByteHistogram constant;
    const std::vector<std::uint8_t> zeros(10000, 0x41);
    constant.update(zeros.data(), zeros.size());
    BOOST_CHECK_EQUAL(constant.entropy(), 0.0);
    BOOST_CHECK(!std::signbit(constant.entropy()));   // never -0.0

    ByteHistogram uniform;
    std::vector<std::uint8_t> all;
    for (int r = 0; r < 20; ++r)
        for (int b = 0; b < 256; ++b) all.push_back(static_cast<std::uint8_t>(b));
    uniform.update(all.data(), all.size());
    BOOST_CHECK_SMALL(uniform.entropy() - 8.0, 1e-12);
}
