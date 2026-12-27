#include <boost/test/unit_test.hpp>

#include <entropy/shannon_entropy.h>

#include <array>
#include <cstdint>
#include <random>
#include <vector>

namespace {
/// Fixed seed; printed on failure by the assertion messages below.
constexpr std::uint32_t kSeed = 20240607u;
}

BOOST_AUTO_TEST_CASE(shannon_entropy_uniform_is_eight_bits)
{
    std::vector<double> p(256, 1.0 / 256.0);
    BOOST_CHECK_CLOSE(entropy::shannon_entropy(p.begin(), p.end()), 8.0, 1e-9);
}

BOOST_AUTO_TEST_CASE(shannon_entropy_single_symbol_is_zero)
{
    std::vector<double> p(256, 0.0);
    p[65] = 1.0;
    BOOST_CHECK_SMALL(entropy::shannon_entropy(p.begin(), p.end()), 1e-12);
}

BOOST_AUTO_TEST_CASE(shannon_entropy_seeded_random_is_high)
{
    std::mt19937 gen(kSeed);
    std::array<std::size_t, 256> counts{};
    const std::size_t n = 1 << 16;
    for (std::size_t i = 0; i < n; ++i) ++counts[gen() & 0xFFu];

    std::vector<double> p;
    for (auto c : counts) p.push_back(static_cast<double>(c) / n);

    const double e = entropy::shannon_entropy(p.begin(), p.end());
    BOOST_CHECK_MESSAGE(e > 7.99 && e <= 8.0 + 1e-9, "entropy=" << e << " seed=" << kSeed);
}
