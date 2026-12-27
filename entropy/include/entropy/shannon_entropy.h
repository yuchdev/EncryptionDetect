#pragma once
#include <algorithm>
#include <atomic>
#include <memory>
#include <vector>
#include <string>
#include <map>
#include <cmath>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <stdexcept>


namespace entropy {

class ByteHistogram; // byte_histogram.h (it includes this header, hence the forward declaration)

/// @brief Accept range of probabilities per byte
/// Zero-probability in the sequence could be skipped
/// @return entropy if everything ok, -1.0 if probabilities range overflows one byte
/// Formula is here: https://en.wiktionary.org/wiki/Shannon_entropy
template <typename T>
double shannon_entropy(T first, T last)
{
    size_t frequencies_count{};
    double entropy{};

    std::for_each(first, last, [&entropy, &frequencies_count](auto item) mutable {

        if (0. == item) return;
        double fp_item = static_cast<double>(item);
        entropy += fp_item * log2(fp_item);
        ++frequencies_count;
    });

    if (frequencies_count > 256) {
        return -1.0;
    }

    return -entropy;
}

/// @brief Thrown by ShannonEncryptionChecker when a scan is cancelled.
/// A cancelled scan has no meaningful entropy, so no value (in particular no 0.0, which would
/// classify as Plain) is ever returned for it.
class scan_cancelled : public std::runtime_error {
public:
    scan_cancelled() : std::runtime_error("scan cancelled") {}
};

/// @brief How the "close enough to 8.0" threshold is derived from the sample size.
enum class ThresholdPolicy {
    /// Default. threshold(N) = safety_factor * 255 / (2 * N * ln 2) bits: the expected finite-sample
    /// bias of the plug-in entropy estimator over 256 symbols (Miller-Madow), times a safety factor.
    MillerMadow,
    /// The hand-tuned step table of earlier releases (1e-3 below 1 MiB, 1e-4 below 64 MiB, 1e-5 below
    /// 512 MiB, else 1e-6). Kept for comparison only.
    /// @deprecated Scheduled for removal one release after 0004 (04.1). Migration: use the default
    /// ThresholdPolicy::MillerMadow; the table cannot report Encrypted for random data below ~100 KiB.
    LegacyThreshold [[deprecated("LegacyThreshold is removed one release after 04.1; use ThresholdPolicy::MillerMadow")]]
};

/// @brief Detect whether some sequence (byte, block, memory, disk) is encrypted or highly compressed
class ShannonEncryptionChecker {
public:

    enum InformationEntropyEstimation {
        Plain,
        Binary,
        Encrypted,
        Unknown,
        EntropyLevelSize
    };

    /// @brief Callback type for calling on all iterations
    using callback_t = void(*)(uintmax_t);

    /// @brief Construct a checker; does not modify process-wide state (the uint8_t facet is imbued per stream)
    ShannonEncryptionChecker();

    /// @brief Construct a checker with an explicit threshold policy
    /// @param policy: how the randomness threshold is derived (see ThresholdPolicy)
    /// @param safety_factor: multiplier on the Miller-Madow bias (ignored by LegacyThreshold); must be > 0
    /// @throws std::invalid_argument if safety_factor is not a finite positive number
    explicit ShannonEncryptionChecker(ThresholdPolicy policy, double safety_factor = kDefaultSafetyFactor);

    /// Default multiplier on the expected plug-in bias; covers the estimator variance.
    static constexpr double kDefaultSafetyFactor = 4.0;

    /// @brief Active threshold policy
    ThresholdPolicy threshold_policy() const { return policy_; }

    /// @brief Safety factor applied to the Miller-Madow bias
    double safety_factor() const { return safety_factor_; }

    /// @brief Maximum accepted gap `8.0 - entropy` (bits) for a sample of the given size to count as random.
    /// MillerMadow: `safety_factor * 255 / (2 * N * ln 2)`; N = 0 is treated as N = 1; finite and positive
    /// for every N including SIZE_MAX. Strictly decreasing in N.
    double randomness_threshold(size_t sample_size) const;

    /// @brief Detect whether file encrypted or very highly compressed with high enough probability
    /// @param file_path: full file path
    /// @throws scan_cancelled if the scan is cancelled (deprecated interrupt() flag); no value is returned
    /// @throws std::runtime_error if the file cannot be read
    double get_file_entropy(const std::string& file_path) const;

    /// @brief Detect whether the bytes sequence (e.g. memory) is encrypted
    /// @throws scan_cancelled if the scan is cancelled (deprecated interrupt() flag); no value is returned
    double get_sequence_entropy(const uint8_t* sequence_start, size_t sequence_size) const;
    
    /// @brief Set callback function, accepting value of the bytes counter
    /// @deprecated Thin forward kept for one release: use scan_file() with ScanOptions::progress.
    /// For files the callback now fires once per chunk with the bytes read so far.
    [[deprecated("use entropy::scan_file with ScanOptions::progress")]]
    void set_callback(callback_t callback);

    /// @brief Get information encryption level using provided entropy and sequence size
    /// Encrypted iff `8.0 - entropy < randomness_threshold(size)` and entropy > 6.0 (the second condition
    /// only matters for tiny samples, where the threshold is large; it is implied for N >= ~1 KiB).
    /// Otherwise Binary if entropy > 6.0, Plain if 0 <= entropy <= 6.0, Unknown for NaN or negative
    /// entropy (e.g. the -1.0 error value); never asserts.
    InformationEntropyEstimation information_entropy_estimation(double entropy, size_t sequence_size) const;

    /// @brief Min possible file size assuming max theoretical compression efficiency in bytes
    /// The product is computed from a `uint64_t` size; the `size_t` signature is kept for
    /// source compatibility (identical on 64-bit; on 32-bit the result still fits `size_t`
    /// only while it is below 4 GiB).
    size_t min_compressed_size(double entropy, size_t sequence_size) const;

    /// @brief Provide readable properties of the information sequence
    std::string get_information_description(InformationEntropyEstimation ent) const;

    /// @brief Interrupt all calculating threads
    /// @deprecated Thin forward kept for one release: sets a process-wide cancel flag that
    /// is shared with every checker scan. Use ScanOptions::cancel with scan_file() instead.
    /// The flag is sticky (never reset): after interrupt(), every later checker scan throws
    /// scan_cancelled instead of returning a value.
    [[deprecated("use entropy::scan_file with ScanOptions::cancel")]]
    static void interrupt();


private:

    /// Process-wide flag behind the deprecated interrupt(); shared with scan_file() scans.
    static std::shared_ptr<std::atomic<bool>> interrupt_flag();

    /// Callback function called on every iteration
    callback_t callback_{};

    /// Build the byte histogram of a file (throws scan_cancelled if cancelled, runtime_error on I/O error)
    ByteHistogram read_file_histogram(const std::string& file_path) const;

    /// Build the byte histogram of a memory sequence (throws scan_cancelled if cancelled)
    ByteHistogram read_stream_histogram(const uint8_t* sequence_start, size_t sequence_size) const;

    /// Step table of earlier releases, used only by ThresholdPolicy::LegacyThreshold
    static double legacy_table_threshold(size_t sample_size);

    ThresholdPolicy policy_{ThresholdPolicy::MillerMadow};
    double safety_factor_{kDefaultSafetyFactor};

    /// Map information properties to string description
    static std::map<InformationEntropyEstimation, std::string> entropy_string_description_;

    /// Buffer size, should not be close to 1 MB as created on a thread stack
    static constexpr size_t MAX_BUFFER_SIZE = 1024 * 64;
};

} // namespace entropy
