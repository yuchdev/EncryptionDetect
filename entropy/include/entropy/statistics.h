#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>

#include <entropy/byte_histogram.h>

namespace entropy {

/// @brief Local regularised upper incomplete gamma function Q(a, x) = Gamma(a, x) / Gamma(a).
///
/// Series expansion for x < a + 1, Lentz continued fraction otherwise (the classic split);
/// log-gamma is a local Lanczos approximation (no libm `lgamma`, which writes a global
/// sign variable, and no Boost.Math). Relative accuracy is about 1e-12 over the range used
/// by the chi-square p-value; results are clamped to [0, 1], never NaN for finite a > 0, x >= 0,
/// and underflow gracefully to exactly +0.0.
/// @param a shape, must be > 0 (otherwise NaN is returned)
/// @param x argument, must be >= 0 (otherwise NaN is returned)
inline double regularized_gamma_q(double a, double x)
{
    constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
    if (!(a > 0.0) || !(x >= 0.0) || std::isinf(a)) {
        return kNaN;
    }
    if (x == 0.0) {
        return 1.0;
    }
    if (std::isinf(x)) {
        return 0.0;
    }

    // ln Gamma(z), Lanczos g = 7, n = 9; recurrence lifts z < 0.5 into the valid range.
    auto lgamma_local = [](double z) {
        static constexpr double kCoef[9] = {0.99999999999980993,  676.5203681218851,   -1259.1392167224028,
                                            771.32342877765313,   -176.61502916214059, 12.507343278686905,
                                            -0.13857109526572012, 9.9843695780195716e-6, 1.5056327351493116e-7};
        double shift = 0.0;
        while (z < 0.5) {
            shift -= std::log(z);
            z += 1.0;
        }
        z -= 1.0;
        double s = kCoef[0];
        for (int i = 1; i < 9; ++i) {
            s += kCoef[i] / (z + static_cast<double>(i));
        }
        const double t = z + 7.5;
        return 0.91893853320467274178 + (z + 0.5) * std::log(t) - t + std::log(s) + shift;
    };

    const double log_prefix = -x + a * std::log(x) - lgamma_local(a);
    constexpr int kMaxIter = 100000;
    constexpr double kEps = 1e-16;
    double q;
    if (x < a + 1.0) {
        // P(a, x) by series, then Q = 1 - P.
        double ap = a;
        double del = 1.0 / a;
        double sum = del;
        for (int n = 0; n < kMaxIter; ++n) {
            ap += 1.0;
            del *= x / ap;
            sum += del;
            if (std::fabs(del) < std::fabs(sum) * kEps) {
                break;
            }
        }
        q = 1.0 - sum * std::exp(log_prefix);
    } else {
        // Q(a, x) by modified Lentz continued fraction.
        constexpr double kTiny = 1e-300;
        double b = x + 1.0 - a;
        double c = 1.0 / kTiny;
        double d = 1.0 / b;
        double h = d;
        for (int i = 1; i < kMaxIter; ++i) {
            const double an = -static_cast<double>(i) * (static_cast<double>(i) - a);
            b += 2.0;
            d = an * d + b;
            if (std::fabs(d) < kTiny) d = kTiny;
            c = b + an / c;
            if (std::fabs(c) < kTiny) c = kTiny;
            d = 1.0 / d;
            const double del = d * c;
            h *= del;
            if (std::fabs(del - 1.0) < kEps) {
                break;
            }
        }
        q = std::exp(log_prefix) * h;
    }
    if (!(q > 0.0)) return 0.0; // also maps -0.0 and tiny negative rounding to +0.0
    return q > 1.0 ? 1.0 : q;
}

/// @brief Probability that a chi-square variable with @p dof degrees of freedom exceeds @p chi_square
/// (i.e. Q(dof / 2, chi_square / 2)). A uniform byte source has dof = 255.
/// Returns 1.0 for chi_square <= 0, and NaN only for NaN input or dof <= 0.
inline double chi_square_p_value(double chi_square, double dof = 255.0)
{
    if (std::isnan(chi_square) || !(dof > 0.0)) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    if (chi_square <= 0.0) {
        return 1.0;
    }
    return regularized_gamma_q(0.5 * dof, 0.5 * chi_square);
}

/// @brief Result of the `ent`-style statistical battery over one byte stream. Plain value type.
///
/// Empty stream (`sample_size == 0`): every field is 0 except `chi_square_p_value`, which is 1.0
/// (no evidence against uniformity), and `monte_carlo_pi`, which is empty.
/// No field is ever NaN, infinite or -0.0.
struct Statistics {
    double entropy = 0.0;            ///< Shannon entropy, bits/byte (bit-identical to ByteHistogram::entropy()).
    double chi_square = 0.0;         ///< Pearson chi-square vs the uniform byte distribution, 255 d.o.f.
                                     ///< Unreliable below about 5 * 256 samples (expected count per bin < 5);
                                     ///< not flagged, documented only.
    double chi_square_p_value = 1.0; ///< Probability a uniform source exceeds `chi_square` (0.0 on underflow).
    double arithmetic_mean = 0.0;    ///< Mean byte value; 127.5 for uniform data.
    double serial_correlation = 0.0; ///< Lag-1 serial correlation coefficient in [-1, 1], ~0 for random data.
                                     ///< Circular like `ent` (last byte pairs with the first). Constant data
                                     ///< and N <= 1 (zero variance) give 0.0, where `ent` prints "undefined".
    std::optional<double> monte_carlo_pi; ///< Only when enabled; empty with fewer than 6 bytes.
    uint64_t sample_size = 0;        ///< Number of bytes accumulated.
    double printable_fraction = 0.0; ///< Fraction of bytes in 0x20..0x7E plus TAB, LF, CR; 0.0 when empty.
};

/// @brief Options of StatisticsAccumulator.
struct StatisticsOptions {
    bool monte_carlo_pi = false; ///< Also compute the Monte Carlo pi estimate (6-byte points like `ent`).
};

/// @brief Streaming accumulator of the Statistics battery. Header-only, no Boost, O(1) state
/// (a 256-bin histogram plus a few scalars and a 5-byte carry), no allocation.
///
/// Single pass over the data: entropy, chi-square, mean and printable fraction derive from the
/// histogram at finish(); serial correlation keeps the previous byte, the first byte and the
/// running sum of adjacent products; Monte Carlo pi keeps up to 5 pending bytes across update()
/// calls. Results do not depend on how the stream is split into update() calls.
///
/// There is intentionally **no merge()**: serial correlation and the Monte Carlo point stream
/// are not decomposable across arbitrary splits. Parallel scans (0005) partition by file, never
/// within a file; histogram-only merging stays on ByteHistogram. Not thread-safe.
class StatisticsAccumulator {
public:
    /// @brief Construct with options (default: no Monte Carlo pi).
    explicit StatisticsAccumulator(StatisticsOptions options = {}) : options_(options) {}

    /// @brief Add bytes to the stream.
    /// @param data pointer to @p size bytes; may be null only when @p size is 0
    /// @param size number of bytes; 0 is a no-op
    /// @throws std::invalid_argument if @p data is null and @p size is non-zero
    void update(const uint8_t* data, std::size_t size)
    {
        if (size == 0) {
            return;
        }
        if (data == nullptr) {
            throw std::invalid_argument("StatisticsAccumulator::update: null data with non-zero size");
        }
        histogram_.update(data, size);

        // Serial correlation: sum of adjacent products, previous byte carried across calls.
        std::size_t i = 0;
        if (!have_first_) {
            first_ = data[0];
            last_ = data[0];
            have_first_ = true;
            i = 1;
        }
        uint64_t sum = 0;
        uint64_t prev = last_;
        for (; i < size; ++i) {
            const uint64_t cur = data[i];
            sum += prev * cur;
            prev = cur;
        }
        sum_adjacent_ += sum;
        last_ = static_cast<uint8_t>(prev);

        if (options_.monte_carlo_pi) {
            feed_monte_carlo(data, size);
        }
    }

    /// @brief Compute the statistics of everything seen so far. Const and repeatable; the stream
    /// can continue with further update() calls afterwards.
    Statistics finish() const
    {
        Statistics s;
        const uint64_t n = histogram_.total();
        s.sample_size = n;
        if (options_.monte_carlo_pi && mc_points_ > 0) {
            s.monte_carlo_pi = 4.0 * static_cast<double>(mc_inside_) / static_cast<double>(mc_points_) + 0.0;
        }
        if (n == 0) {
            return s;
        }
        s.entropy = histogram_.entropy();

        long double sum_x = 0.0L;      // sum of x
        long double sum_x2 = 0.0L;     // sum of x^2
        long double sum_c2 = 0.0L;     // sum of count^2
        uint64_t printable = 0;
        for (std::size_t b = 0; b < ByteHistogram::kBins; ++b) {
            const uint64_t c = histogram_.count(static_cast<uint8_t>(b));
            const long double cl = static_cast<long double>(c);
            sum_x += cl * static_cast<long double>(b);
            sum_x2 += cl * static_cast<long double>(b * b);
            sum_c2 += cl * cl;
            if ((b >= 0x20 && b <= 0x7E) || b == 0x09 || b == 0x0A || b == 0x0D) {
                printable += c;
            }
        }
        const long double nl = static_cast<long double>(n);

        // chi = sum (c - n/256)^2 / (n/256) = 256 * sum c^2 / n - n
        long double chi = (256.0L * sum_c2 - nl * nl) / nl;
        if (!(chi > 0.0L)) chi = 0.0L;
        s.chi_square = static_cast<double>(chi);
        s.chi_square_p_value = chi_square_p_value(s.chi_square, 255.0);
        s.arithmetic_mean = static_cast<double>(sum_x / nl) + 0.0;
        s.printable_fraction = static_cast<double>(static_cast<long double>(printable) / nl);

        // ent's circular formula: (N*S_xy - S_x^2) / (N*S_xx - S_x^2), with x_last * x_first closing the ring.
        const long double sxy = static_cast<long double>(sum_adjacent_) +
                                static_cast<long double>(last_) * static_cast<long double>(first_);
        const long double num = nl * sxy - sum_x * sum_x;
        const long double den = nl * sum_x2 - sum_x * sum_x;
        double r = 0.0;
        if (den > 0.0L) {
            r = static_cast<double>(num / den);
            if (r > 1.0) r = 1.0;
            if (r < -1.0) r = -1.0;
        }
        s.serial_correlation = r + 0.0;
        return s;
    }

    /// @brief Forget everything; options are kept.
    void reset()
    {
        histogram_.reset();
        have_first_ = false;
        first_ = last_ = 0;
        sum_adjacent_ = 0;
        mc_len_ = 0;
        mc_points_ = mc_inside_ = 0;
    }

private:
    /// Monte Carlo pi: each point is 6 bytes (two big-endian 24-bit coordinates), inside the circle
    /// when x^2 + y^2 <= (2^24 - 1)^2, exactly as in `ent`. The tail of fewer than 6 bytes is dropped.
    void feed_monte_carlo(const uint8_t* data, std::size_t size)
    {
        std::size_t i = 0;
        while (mc_len_ != 0 && i < size && mc_len_ < 6) {
            mc_buf_[mc_len_++] = data[i++];
        }
        if (mc_len_ == 6) {
            add_point(mc_buf_);
            mc_len_ = 0;
        }
        for (; i + 6 <= size; i += 6) {
            add_point(data + i);
        }
        for (; i < size; ++i) {
            mc_buf_[mc_len_++] = data[i];
        }
    }

    void add_point(const uint8_t* p)
    {
        constexpr uint64_t kMax = (uint64_t{1} << 24) - 1;
        const uint64_t x = (uint64_t{p[0]} << 16) | (uint64_t{p[1]} << 8) | p[2];
        const uint64_t y = (uint64_t{p[3]} << 16) | (uint64_t{p[4]} << 8) | p[5];
        ++mc_points_;
        if (x * x + y * y <= kMax * kMax) {
            ++mc_inside_;
        }
    }

    StatisticsOptions options_;
    ByteHistogram histogram_;
    bool have_first_ = false;
    uint8_t first_ = 0;
    uint8_t last_ = 0;
    uint64_t sum_adjacent_ = 0; ///< sum of x[i] * x[i+1] over the stream (no wrap term)
    uint8_t mc_buf_[6] = {};
    std::size_t mc_len_ = 0;
    uint64_t mc_points_ = 0;
    uint64_t mc_inside_ = 0;
};

} // namespace entropy
