#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

#include <entropy/shannon_entropy.h>

namespace entropy {

/// @brief Incrementally accumulated histogram of byte values (256 bins, 64-bit counts).
///
/// Counts are `uint64_t`, so inputs larger than 4 GiB are safe on all platforms.
/// Header-only and free of Boost. Not thread-safe: use one instance per thread
/// and combine with merge().
class ByteHistogram {
public:
    /// @brief Number of distinct byte values.
    static constexpr std::size_t kBins = 256;

    /// @brief Add every byte of a buffer. Hot path: plain indexed increments.
    /// @param data pointer to @p size bytes; may be null only when @p size is 0
    /// @param size number of bytes; 0 is a no-op
    void update(const uint8_t* data, std::size_t size)
    {
        uint64_t* const c = counts_.data();
        std::size_t i = 0;
        if (size >= kSubHistogramThreshold) {
            // 8 independent tables (16 KiB, fits L1) break the store-to-load
            // dependency on repeated bytes (constant/skewed data); results are exact.
            uint64_t sub[8][kBins] = {};
            for (; i + 8 <= size; i += 8) {
                ++sub[0][data[i]];
                ++sub[1][data[i + 1]];
                ++sub[2][data[i + 2]];
                ++sub[3][data[i + 3]];
                ++sub[4][data[i + 4]];
                ++sub[5][data[i + 5]];
                ++sub[6][data[i + 6]];
                ++sub[7][data[i + 7]];
            }
            for (std::size_t b = 0; b < kBins; ++b) {
                c[b] += (sub[0][b] + sub[1][b]) + (sub[2][b] + sub[3][b]) +
                        (sub[4][b] + sub[5][b]) + (sub[6][b] + sub[7][b]);
            }
        }
        for (; i < size; ++i) {
            ++c[data[i]];
        }
    }

    /// @brief Add a single byte.
    void update(uint8_t byte) { ++counts_[byte]; }

    /// @brief Remove one occurrence of @p byte (inverse of update(uint8_t)); used for
    /// sliding windows. A no-op when the count of @p byte is already 0 (counts never wrap).
    void remove(uint8_t byte)
    {
        if (counts_[byte] != 0) {
            --counts_[byte];
        }
    }

    /// @brief Add all counts of @p other (equivalent to updating with its data).
    /// Self-merge (`h.merge(h)`) is allowed and doubles every count.
    /// Counts wrap modulo 2^64 on overflow (unreachable for real inputs).
    void merge(const ByteHistogram& other)
    {
        for (std::size_t i = 0; i < kBins; ++i) {
            counts_[i] += other.counts_[i];
        }
    }

    /// @brief Clear all counts; the object is reusable.
    void reset() { counts_.fill(0); }

    /// @brief Sum of all counts.
    uint64_t total() const
    {
        uint64_t sum = 0;
        for (uint64_t c : counts_) {
            sum += c;
        }
        return sum;
    }

    /// @brief Count of occurrences of @p byte.
    uint64_t count(uint8_t byte) const { return counts_[byte]; }

    /// @brief Per-byte probabilities (count / total). All zeros when empty (no NaN).
    std::array<double, kBins> probabilities() const
    {
        std::array<double, kBins> p{};
        const uint64_t n = total();
        if (n == 0) {
            return p;
        }
        const double denom = static_cast<double>(n);
        for (std::size_t i = 0; i < kBins; ++i) {
            p[i] = static_cast<double>(counts_[i]) / denom;
        }
        return p;
    }

    /// @brief Shannon entropy in bits/byte (0.0 .. 8.0); 0.0 when empty.
    /// Computed by shannon_entropy() over probabilities().
    double entropy() const
    {
        const auto p = probabilities();
        // "+ 0.0" turns the -0.0 produced by negating an empty/constant sum into +0.0
        return shannon_entropy(p.begin(), p.end()) + 0.0;
    }

private:
    /// Buffers at least this long use the 8-table path (amortises the table setup).
    static constexpr std::size_t kSubHistogramThreshold = 4096;

    std::array<uint64_t, kBins> counts_{};
};

} // namespace entropy
