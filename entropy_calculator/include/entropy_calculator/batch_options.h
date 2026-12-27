#pragma once
/// @file batch_options.h
/// @brief Usage-error type and value parsers for the batch-scanning options (story 05.1). Header-only,
///        no Boost, no dependency on the `entropy` library.

#include <cstddef>
#include <cstdint>
#include <limits>
#include <algorithm>
#include <stdexcept>
#include <string>
#include <thread>

namespace entropy {

/// Raised for an invalid use of `--recursive/--include/--exclude/--max-size/--follow-symlinks/--files-from`
/// (and for an invalid glob). The CLI prints `Error: <what>` on stderr and exits 1 (usage error).
class BatchOptionError : public std::logic_error {
public:
    using std::logic_error::logic_error;
};

/**
 * @brief Parse a `--max-size` value: decimal digits with an optional single `k`/`m`/`g` suffix.
 *
 * Suffixes (either case) are powers of 1024, as for `--blocks` (the `g` suffix is accepted here because
 * file sizes, unlike block sizes, routinely exceed a few MiB). Zero is valid (only empty files are
 * scanned). Signs, decimals, spaces, other suffixes, empty text and any value that does not fit in
 * `uint64_t` (also after the multiplication) are rejected; never wraps.
 *
 * @throws BatchOptionError on any rejected input
 */
inline std::uint64_t parse_max_size(const std::string& text)
{
    const std::string bad = "invalid --max-size value '" + text + "': ";
    if (text.empty()) throw BatchOptionError(bad + "expected a non-negative integer with optional k/m/g suffix");
    std::size_t end = text.size();
    std::uint64_t multiplier = 1;
    switch (text.back()) {
    case 'k': case 'K': multiplier = 1024ull; --end; break;
    case 'm': case 'M': multiplier = 1024ull * 1024ull; --end; break;
    case 'g': case 'G': multiplier = 1024ull * 1024ull * 1024ull; --end; break;
    default: break;
    }
    if (end == 0) throw BatchOptionError(bad + "missing number before the suffix");
    constexpr std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < end; ++i) {
        const char c = text[i];
        if (c < '0' || c > '9') throw BatchOptionError(bad + "expected digits with an optional k, m or g suffix (powers of 1024)");
        const auto digit = static_cast<std::uint64_t>(c - '0');
        if (value > (kMax - digit) / 10) throw BatchOptionError(bad + "value is too large");
        value = value * 10 + digit;
    }
    if (value > kMax / multiplier) throw BatchOptionError(bad + "value is too large");
    return value * multiplier;
}

/// Upper bound of the worker pool (`--jobs`); larger requests are clamped, never rejected (ruling A11).
inline constexpr std::size_t kMaxJobs = 256;

/// Worker count used when `--jobs` is absent or 0: `std::thread::hardware_concurrency()`, or 1 when the
/// platform cannot tell (it returns 0). `hardware_concurrency` is a parameter so tests can inject 0.
inline std::size_t default_jobs(unsigned hardware_concurrency = std::thread::hardware_concurrency()) noexcept
{
    return hardware_concurrency == 0 ? std::size_t{1} : static_cast<std::size_t>(hardware_concurrency);
}

/**
 * @brief Parse a `--jobs` value: plain decimal digits; `0` means "automatic" (`default_jobs()`).
 *
 * Signs, spaces, decimals, suffixes, empty text and values that do not fit in `uint64_t` are rejected
 * (usage error, exit 1). Any value that fits is accepted here and clamped later by `resolve_jobs`.
 *
 * @throws BatchOptionError on any rejected input
 */
inline std::uint64_t parse_jobs(const std::string& text)
{
    const std::string bad = "invalid --jobs value '" + text + "': ";
    if (text.empty()) throw BatchOptionError(bad + "expected a non-negative integer (0 = automatic)");
    constexpr std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') throw BatchOptionError(bad + "expected a non-negative integer (0 = automatic)");
        const auto digit = static_cast<std::uint64_t>(c - '0');
        if (value > (kMax - digit) / 10) throw BatchOptionError(bad + "value is too large");
        value = value * 10 + digit;
    }
    return value;
}

/// Effective worker count: `requested` (0 = `default_jobs()`), at most `work_items` (a file is never split, so
/// more workers than files are useless), at most `kMaxJobs`, at least 1.
inline std::size_t resolve_jobs(std::uint64_t requested, std::size_t work_items,
                                unsigned hardware_concurrency = std::thread::hardware_concurrency()) noexcept
{
    std::uint64_t n = requested == 0 ? default_jobs(hardware_concurrency) : requested;
    n = std::min<std::uint64_t>(n, kMaxJobs);
    n = std::min<std::uint64_t>(n, work_items);
    return static_cast<std::size_t>(std::max<std::uint64_t>(n, 1));
}

} // namespace entropy
