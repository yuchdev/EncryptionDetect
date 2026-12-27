#pragma once

/// @file classifier.h
/// @brief Single verdict (class + confidence + evidence) from byte statistics and an optional magic match.
///
/// Header-only, no Boost, no new link dependency of `entropy`. Pure functions: no static state.
///
/// ### Decision rules (evaluated in this order; the first that applies wins)
///  0. Invalid statistics (any non-finite field, entropy outside [0, 8], p-value or printable fraction
///     outside [0, 1]) -> `Unknown`, confidence 0. Checked after rule 1 so an empty sample stays `Empty`.
///  1. `sample_size == 0` -> `Empty`, confidence 1.0 (even if a magic was supplied).
///  2. A magic match decides the class (magic wins over statistics):
///       Archive, Compressed            -> `Compressed`
///       EncryptedContainer             -> `Encrypted`
///       Executable                     -> `Structured`
///       Image, Document, Database      -> `Structured`, or `Compressed` when near-uniform
///                                         (entropy >= 7.5, i.e. the rule-4 boundary)
///     Confidence is high (0.97) when the statistics agree with the class (expected "high entropy"
///     classes: entropy >= min(7.5, 0.9*log2 N); expected "structured": entropy < 7.5) and 0.5 when they
///     disagree; the evidence then names the disagreement. The class is never changed by the statistics.
///  3. entropy >= 8 - threshold(N), chi-square p in (0.001, 0.999) (exclusive), |serial correlation| < 0.05
///     (exclusive) and entropy > 6.0 -> `Encrypted`, or `Random` when `ClassifierOptions::source ==
///     SourceHint::Generator`.
///  4. entropy >= 7.5 (any condition of rule 3 failed) -> `Compressed`.
///  5. entropy <= 5.5 and printable_fraction >= 0.9 -> `Text`. (Serial correlation is NOT a text signature:
///     it is about -0.03 for ordinary prose.)
///  6. Otherwise -> `Structured` (also low-entropy non-printable data such as zero fill, and the
///     5.5 .. 7.5 gap).
///
/// threshold(N) = safety_factor * 255 / (2 * max(N,1) * ln 2) bits; identical to
/// ShannonEncryptionChecker::randomness_threshold (same default factor), recomputed inline to keep this
/// header free of the checker's translation unit.
///
/// ### Encrypted vs Random
/// A statistical test cannot tell encrypted data from the output of a random generator. `Random` is
/// returned only because the *caller* says the source is a generator; the hint changes no other class.
///
/// ### Honest limits
/// Good compressors (deflate, zstd, ...) produce output that is statistically indistinguishable from
/// random at small N. Without a magic match, such a sample is reported `Encrypted`; the confidence is then
/// scaled down by the sample factor (below) and a small-sample evidence line is added. Measured on gzip
/// windows of English-like text, byte statistics alone cannot separate 1 KiB gzip from 1 KiB random.
///
/// ### Confidence (always in [0, 1], never NaN)
/// confidence = clamp(base * sample_factor), sample_factor = N / (N + 1024) (0.5 at 1 KiB, 0.8 at 4 KiB,
/// -> 1 for large N). Bases:
///   Empty 1.0 (no scaling); Unknown 0.0; magic agrees 0.97 / disagrees 0.5 (no scaling: the signature is
///   evidence independent of N);
///   Encrypted/Random 0.6 + 0.35 * closeness, closeness = 1 - deficit/threshold in [0,1], capped at 0.95
///   (statistics alone are never certain);
///   Compressed (rule 4) 0.6 + 0.3 * min(1, (entropy - 7.5) / 0.5);
///   Text 0.7 + 0.25 * (printable_fraction - 0.9) / 0.1;
///   Structured 0.6.
///
/// ### Evidence
/// Every verdict has >= 1 non-empty evidence string made only of rule names and numbers (and the magic's
/// table name); never bytes of the input or a path.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

#include <entropy/magic.h>
#include <entropy/shannon_entropy.h>
#include <entropy/statistics.h>

namespace entropy {

/// @brief Final classification of a byte sample. No further enumerators without an ADR.
enum class DataClass { Empty, Text, Structured, Compressed, Encrypted, Random, Unknown };

/// @brief Stable lowercase label of a DataClass ("empty", "text", ...; "invalid" for out-of-range values).
inline const char* to_string(DataClass c)
{
    switch (c) {
    case DataClass::Empty: return "empty";
    case DataClass::Text: return "text";
    case DataClass::Structured: return "structured";
    case DataClass::Compressed: return "compressed";
    case DataClass::Encrypted: return "encrypted";
    case DataClass::Random: return "random";
    case DataClass::Unknown: return "unknown";
    }
    return "invalid";
}

/// @brief Where the bytes come from; decides Encrypted (file) vs Random (generator) only.
enum class SourceHint { File, Generator };

/// @brief Tunables of classify().
struct ClassifierOptions {
    SourceHint source = SourceHint::File; ///< caller's claim about the origin (not a statistical result)
    double safety_factor = ShannonEncryptionChecker::kDefaultSafetyFactor; ///< multiplier on the plug-in bias
};

/// @brief Result of classify().
struct Verdict {
    DataClass data_class = DataClass::Unknown;
    double confidence = 0.0;            ///< 0..1
    std::optional<Magic> format;        ///< the magic match that was passed in (not modified)
    Statistics stats;                   ///< the input statistics (copied bit-for-bit)
    std::vector<std::string> evidence;  ///< human-readable reasons, >= 1 entry, numbers and rule names only
};

/// @brief Minimum region length (bytes) for which a per-region class is attempted.
constexpr std::uint64_t kMinRegionClassBytes = 4096;

namespace detail {

/// Entropy at which rule 4 (and "near-uniform" in rule 2) starts.
constexpr double kCompressedEntropy = 7.5;
/// Rule 5 limits.
constexpr double kTextMaxEntropy = 5.5;
constexpr double kTextMinPrintable = 0.9;
/// Rule 3 limits (exclusive bounds).
constexpr double kChiLow = 0.001;
constexpr double kChiHigh = 0.999;
constexpr double kSerialMax = 0.05;
constexpr double kEncryptedMinEntropy = 6.0;

inline std::string fmt(const char* format, double a)
{
    char buf[96];
    std::snprintf(buf, sizeof buf, format, a);
    return buf;
}
inline std::string fmt2(const char* format, double a, double b)
{
    char buf[128];
    std::snprintf(buf, sizeof buf, format, a, b);
    return buf;
}

inline double clamp01(double v)
{
    if (!(v >= 0.0)) return 0.0; // also NaN
    return v > 1.0 ? 1.0 : v;
}

inline double sample_factor(std::uint64_t n)
{
    const double d = static_cast<double>(n);
    return d / (d + 1024.0);
}

inline bool statistics_valid(const Statistics& s)
{
    const auto fin = [](double v) { return std::isfinite(v); };
    if (!fin(s.entropy) || !fin(s.chi_square) || !fin(s.chi_square_p_value) || !fin(s.arithmetic_mean) ||
        !fin(s.serial_correlation) || !fin(s.printable_fraction)) {
        return false;
    }
    if (s.monte_carlo_pi && !fin(*s.monte_carlo_pi)) return false;
    if (s.entropy < 0.0 || s.entropy > 8.0 + 1e-9) return false;
    if (s.chi_square_p_value < 0.0 || s.chi_square_p_value > 1.0) return false;
    if (s.printable_fraction < 0.0 || s.printable_fraction > 1.0) return false;
    return true;
}

inline Verdict make(DataClass c, double conf, const std::optional<Magic>& m, const Statistics& s)
{
    Verdict v;
    v.data_class = c;
    v.confidence = clamp01(conf);
    v.format = m;
    v.stats = s;
    return v;
}

} // namespace detail

/// @brief Randomness threshold in bits for N bytes: `safety_factor * 255 / (2 * max(N,1) * ln 2)`.
inline double classifier_threshold(std::uint64_t sample_size, double safety_factor)
{
    const double n = static_cast<double>(sample_size == 0 ? 1 : sample_size);
    return safety_factor * 255.0 / (2.0 * n * 0.69314718055994530942);
}

/// @brief Classify a sample. Pure and deterministic; see the file comment for the rules and confidence.
/// @param stats statistics of the sample (from StatisticsAccumulator)
/// @param magic result of detect() on the head of the sample, if any
/// @param options source hint and safety factor
inline Verdict classify(const Statistics& stats, std::optional<Magic> magic = std::nullopt,
                        const ClassifierOptions& options = {})
{
    using detail::fmt;
    using detail::fmt2;

    // Rule 1
    if (stats.sample_size == 0) {
        Verdict v = detail::make(DataClass::Empty, 1.0, magic, stats);
        v.evidence.push_back("sample size 0 bytes: empty input");
        return v;
    }
    // Rule 0
    if (!detail::statistics_valid(stats)) {
        Verdict v = detail::make(DataClass::Unknown, 0.0, magic, stats);
        v.evidence.push_back("invalid statistics (non-finite or out-of-range field): no classification");
        return v;
    }

    const double n = static_cast<double>(stats.sample_size);
    const double sf = detail::sample_factor(stats.sample_size);
    const double thr = classifier_threshold(stats.sample_size, options.safety_factor);
    const double deficit = 8.0 - stats.entropy;
    const bool small_sample = stats.sample_size < 4096;

    // Rule 2
    if (magic) {
        DataClass cls = DataClass::Structured;
        bool expect_high = false;
        switch (magic->category) {
        case FormatCategory::Compressed:
        case FormatCategory::Archive:
            cls = DataClass::Compressed;
            expect_high = true;
            break;
        case FormatCategory::EncryptedContainer:
            cls = DataClass::Encrypted;
            expect_high = true;
            break;
        case FormatCategory::Executable:
            break;
        case FormatCategory::Image:
        case FormatCategory::Document:
        case FormatCategory::Database:
            if (stats.entropy >= detail::kCompressedEntropy) {
                cls = DataClass::Compressed;
                expect_high = true;
            }
            break;
        }
        const double floor_h = std::min(detail::kCompressedEntropy, 0.9 * std::log2(std::max(n, 1.0)));
        const bool agrees = expect_high ? stats.entropy >= floor_h : stats.entropy < detail::kCompressedEntropy;
        Verdict v = detail::make(cls, agrees ? 0.97 : 0.5, magic, stats);
        v.evidence.push_back(std::string("magic signature ") + std::string(magic->name) + " (category " +
                             to_string(magic->category) + ") decides the class");
        if (agrees) {
            v.evidence.push_back(fmt("statistics agree: entropy %.4f bits per byte", stats.entropy));
        } else {
            v.evidence.push_back(std::string("statistics disagree with signature: entropy ") +
                                 fmt("%.4f", stats.entropy) + " bits per byte is " +
                                 (expect_high ? "below the high-entropy floor " + fmt("%.4f", floor_h)
                                              : std::string("not below ") + fmt("%.1f", detail::kCompressedEntropy)) +
                                 "; confidence lowered");
        }
        return v;
    }

    const bool chi_ok = stats.chi_square_p_value > detail::kChiLow && stats.chi_square_p_value < detail::kChiHigh;
    const bool serial_ok = std::fabs(stats.serial_correlation) < detail::kSerialMax;
    const bool entropy_ok = deficit <= thr && stats.entropy > detail::kEncryptedMinEntropy;

    // Rule 3
    if (entropy_ok && chi_ok && serial_ok) {
        const bool gen = options.source == SourceHint::Generator;
        const double closeness = detail::clamp01(1.0 - deficit / thr);
        const double base = std::min(0.95, 0.6 + 0.35 * closeness);
        Verdict v = detail::make(gen ? DataClass::Random : DataClass::Encrypted, base * sf, magic, stats);
        v.evidence.push_back(fmt2("entropy %.4f bits per byte within threshold %.6g of 8", stats.entropy, thr));
        v.evidence.push_back(fmt2("chi-square p-value %.4f in (0.001, 0.999), serial correlation %.4f below 0.05",
                                  stats.chi_square_p_value, stats.serial_correlation));
        v.evidence.push_back(gen ? "source hint: generator (Random instead of Encrypted)"
                                 : "statistics alone cannot separate encrypted from well-compressed data");
        if (small_sample) {
            v.evidence.push_back(fmt("small sample (N=%.0f bytes): compressed data is indistinguishable from random", n));
        }
        return v;
    }
    // Rule 4
    if (stats.entropy >= detail::kCompressedEntropy) {
        const double base = 0.6 + 0.3 * std::min(1.0, (stats.entropy - detail::kCompressedEntropy) / 0.5);
        Verdict v = detail::make(DataClass::Compressed, base * sf, magic, stats);
        v.evidence.push_back(fmt("entropy %.4f bits per byte >= 7.5 but not all randomness tests pass", stats.entropy));
        if (!entropy_ok) v.evidence.push_back(fmt2("entropy deficit %.6g exceeds threshold %.6g", deficit, thr));
        if (!chi_ok) v.evidence.push_back(fmt("chi-square p-value %.6g outside (0.001, 0.999)", stats.chi_square_p_value));
        if (!serial_ok) v.evidence.push_back(fmt("serial correlation %.4f not below 0.05 in magnitude", stats.serial_correlation));
        if (small_sample) v.evidence.push_back(fmt("small sample (N=%.0f bytes): low reliability", n));
        return v;
    }
    // Rule 5
    if (stats.entropy <= detail::kTextMaxEntropy && stats.printable_fraction >= detail::kTextMinPrintable) {
        const double base = 0.7 + 0.25 * detail::clamp01((stats.printable_fraction - detail::kTextMinPrintable) / 0.1);
        Verdict v = detail::make(DataClass::Text, base * sf, magic, stats);
        v.evidence.push_back(fmt2("entropy %.4f <= 5.5 and printable fraction %.4f >= 0.9", stats.entropy,
                                  stats.printable_fraction));
        if (small_sample) v.evidence.push_back(fmt("small sample (N=%.0f bytes): low reliability", n));
        return v;
    }
    // Rule 6
    Verdict v = detail::make(DataClass::Structured, 0.6 * sf, magic, stats);
    v.evidence.push_back(fmt2("no other rule applies: entropy %.4f bits per byte, printable fraction %.4f",
                              stats.entropy, stats.printable_fraction));
    if (small_sample) v.evidence.push_back(fmt("small sample (N=%.0f bytes): low reliability", n));
    return v;
}

/// @brief Class of one region from its statistics (no magic, default options); `Unknown` when the region
/// has fewer than kMinRegionClassBytes bytes (the statistics are not meaningful below that).
inline DataClass classify_region(const Statistics& stats)
{
    if (stats.sample_size < kMinRegionClassBytes) return DataClass::Unknown;
    return classify(stats).data_class;
}

/// @brief Map a Verdict to the old three-way enum.
/// Encrypted/Random -> Encrypted; Compressed -> Binary; Structured -> Binary if entropy > 6.0 else Plain;
/// Text/Empty -> Plain; Unknown -> Unknown.
/// @deprecated Migration aid, removed one release after 04.4. Use Verdict::data_class directly.
/// `ShannonEncryptionChecker::information_entropy_estimation` is NOT deprecated (it is the entropy-only
/// predicate the CLI and the 04.1 tests use); only this adapter is.
[[deprecated("use Verdict::data_class; this adapter is removed one release after 04.4")]]
inline ShannonEncryptionChecker::InformationEntropyEstimation to_legacy_estimation(const Verdict& v)
{
    using E = ShannonEncryptionChecker;
    switch (v.data_class) {
    case DataClass::Encrypted:
    case DataClass::Random: return E::Encrypted;
    case DataClass::Compressed: return E::Binary;
    case DataClass::Structured: return v.stats.entropy > 6.0 ? E::Binary : E::Plain;
    case DataClass::Text:
    case DataClass::Empty: return E::Plain;
    case DataClass::Unknown: return E::Unknown;
    }
    return E::Unknown;
}

} // namespace entropy
