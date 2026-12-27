#pragma once

// CLI-side value parsers for the --blocks / --stride / --tolerance options (story 03.3).
// Header-only, no Boost, no dependency on the `entropy` library.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <string>

namespace entropy {

/**
 * @brief Error raised for an invalid --blocks/--stride/--raw/--tolerance usage.
 *
 * Derives from std::logic_error like the other command-line validation errors; the CLI
 * catches it specifically and prints the message on stderr with exit status 1.
 */
class BlocksOptionError : public std::logic_error {
public:
    using std::logic_error::logic_error;
};

/**
 * @brief Parse a byte size: decimal digits with an optional single `k`/`m` suffix.
 *
 * The suffixes (either case) are powers of 1024. Everything else is rejected: empty text, signs,
 * decimals, hex, other suffixes (`g`, `t`, ...), spaces, trailing text, zero, and any value that
 * does not fit in `size_t` (including after the suffix multiplication). Never wraps.
 *
 * @param text    the option value
 * @param option  option name used in error messages (e.g. "--blocks")
 * @throws BlocksOptionError on any rejected input
 */
inline std::size_t parse_size(const std::string& text, const std::string& option = "size")
{
    const std::string bad = "invalid " + option + " value '" + text + "': ";
    if (text.empty()) {
        throw BlocksOptionError(bad + "expected a positive integer with optional k/m suffix");
    }

    std::size_t end = text.size();
    std::uint64_t multiplier = 1;
    const char last = text.back();
    if (last == 'k' || last == 'K') {
        multiplier = 1024ull;
        --end;
    } else if (last == 'm' || last == 'M') {
        multiplier = 1024ull * 1024ull;
        --end;
    }
    if (end == 0) {
        throw BlocksOptionError(bad + "missing number before the suffix");
    }

    constexpr std::uint64_t kMax = static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max());
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < end; ++i) {
        const char c = text[i];
        if (c < '0' || c > '9') {
            throw BlocksOptionError(bad + "expected digits with an optional k or m suffix (powers of 1024)");
        }
        const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
        if (value > (kMax - digit) / 10) {
            throw BlocksOptionError(bad + "value is too large");
        }
        value = value * 10 + digit;
    }
    if (value == 0) {
        throw BlocksOptionError(bad + "must be greater than zero");
    }
    if (value > kMax / multiplier) {
        throw BlocksOptionError(bad + "value is too large");
    }
    return static_cast<std::size_t>(value * multiplier);
}

/**
 * @brief Parse a merge tolerance in bits: a finite, non-negative decimal number.
 *
 * Accepts plain decimal/scientific notation only (digits, `.`, `e`, `E`, `+`, `-`); rejects
 * empty text, NaN/inf, hex floats, spaces, trailing text and negatives. `-0` yields `+0.0`.
 *
 * @throws BlocksOptionError on any rejected input
 */
inline double parse_tolerance(const std::string& text)
{
    const std::string bad = "invalid --tolerance value '" + text + "': ";
    if (text.empty() || text.find_first_not_of("0123456789.eE+-") != std::string::npos) {
        throw BlocksOptionError(bad + "expected a finite number of bits >= 0");
    }
    char* parse_end = nullptr;
    const double value = std::strtod(text.c_str(), &parse_end);
    if (parse_end != text.c_str() + text.size()) {
        throw BlocksOptionError(bad + "expected a finite number of bits >= 0");
    }
    if (!std::isfinite(value)) {
        throw BlocksOptionError(bad + "value must be finite");
    }
    if (value < 0.0) {
        throw BlocksOptionError(bad + "value must be >= 0");
    }
    return value + 0.0; // never -0
}

} // namespace entropy
