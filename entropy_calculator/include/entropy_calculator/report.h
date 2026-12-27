#pragma once
/// @file report.h
/// @brief Format-agnostic report model of the CLI single-source report (story 04.6) plus the small
///        helpers every renderer shares. Header-only, no Boost.
///
/// The model (`Report`) carries every field the CLI can show; renderers (`report_text.h`,
/// `report_json.h`; the batch formats `json`/`jsonl`/`csv` of 05.2 live in `batch_format.h`) only turn it into bytes through the `ReportRenderer`
/// interface and never compute anything. Number formatting here is locale-independent
/// (`std::to_chars`, hand-rolled `,` grouping): the checker and `setlocale(0, "")` in `main` must not
/// change a single output byte.

#include <entropy/classifier.h>
#include <entropy/shannon_entropy.h>

#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace entropy {

/// Raised for an unusable `--format` value or combination; the CLI prints `Error: <what>` and exits 1.
class ReportFormatError : public std::logic_error {
public:
    using std::logic_error::logic_error;
};

/// Output formats selectable with `--format` (05.2 added `Jsonl` and `Csv`).
enum class ReportFormat { Text, Json, Jsonl, Csv };

/// Accepted `--format` values, for help and error text.
inline constexpr const char* kReportFormatChoices = "text|json|jsonl|csv";

/// Lower-case option value of a format.
inline const char* to_string(ReportFormat f) noexcept
{
    switch (f) {
    case ReportFormat::Text: return "text";
    case ReportFormat::Json: return "json";
    case ReportFormat::Jsonl: return "jsonl";
    case ReportFormat::Csv: return "csv";
    }
    return "text";
}

/// Parse a `--format` value (exact, case-sensitive).
/// @throws ReportFormatError naming the rejected value and the accepted ones.
inline ReportFormat parse_report_format(const std::string& value)
{
    if (value == "text") return ReportFormat::Text;
    if (value == "json") return ReportFormat::Json;
    if (value == "jsonl") return ReportFormat::Jsonl;
    if (value == "csv") return ReportFormat::Csv;
    throw ReportFormatError("invalid --format value '" + value + "': expected one of " + kReportFormatChoices);
}

/// Where the analysed bytes came from.
enum class ReportSourceKind { File, Generator };

/// Detected container/file format (a copy of the magic match, decoupled from the static table).
struct ReportFormatInfo {
    std::string name;     ///< stable lower-case id, e.g. "gzip"
    std::string category; ///< `to_string(FormatCategory)`, e.g. "compressed"
};

/// Everything the CLI reports about one source. Plain value type; no field is ever computed by a renderer.
struct Report {
    ReportSourceKind source_kind = ReportSourceKind::File;
    std::string source;                  ///< file path as given, or a generator description
    std::uint64_t size_bytes = 0;
    double entropy = 0.0;                ///< bits/byte
    double chi_square = 0.0;
    double chi_square_p_value = 1.0;
    double mean = 0.0;
    double serial_correlation = 0.0;
    std::optional<double> monte_carlo_pi;
    std::optional<ReportFormatInfo> format;
    DataClass data_class = DataClass::Unknown;
    double confidence = 0.0;
    std::vector<std::string> evidence;
    std::uint64_t min_compressed_size = 0; ///< bytes, from ShannonEncryptionChecker::min_compressed_size
};

/// Build the report from a classifier verdict (which carries the statistics and the magic match).
/// The minimum compressed size uses the existing checker logic (integer truncation as before).
inline Report make_report(ReportSourceKind kind, std::string source, const Verdict& verdict)
{
    Report r;
    r.source_kind = kind;
    r.source = std::move(source);
    const Statistics& s = verdict.stats;
    r.size_bytes = s.sample_size;
    r.entropy = s.entropy;
    r.chi_square = s.chi_square;
    r.chi_square_p_value = s.chi_square_p_value;
    r.mean = s.arithmetic_mean;
    r.serial_correlation = s.serial_correlation;
    r.monte_carlo_pi = s.monte_carlo_pi;
    if (verdict.format) {
        r.format = ReportFormatInfo{std::string(verdict.format->name), to_string(verdict.format->category)};
    }
    r.data_class = verdict.data_class;
    r.confidence = verdict.confidence;
    r.evidence = verdict.evidence;
    const ShannonEncryptionChecker checker;
    r.min_compressed_size = static_cast<std::uint64_t>(
        checker.min_compressed_size(std::isfinite(s.entropy) ? s.entropy + 0.0 : 0.0,
                                    static_cast<std::size_t>(s.sample_size)));
    return r;
}

/// Renderer interface: one implementation per `ReportFormat`. Stateless and const; the returned
/// string is the complete document including the final newline.
class ReportRenderer {
public:
    virtual ~ReportRenderer() = default;
    /// Render `report` completely.
    virtual std::string render(const Report& report) const = 0;
    /// The `--format` value this renderer serves.
    virtual const char* name() const noexcept = 0;
};

/// Shared, locale-independent formatting helpers.
namespace report_detail {

/// `1048576` -> `1,048,576`.
inline std::string format_thousands(std::uint64_t v)
{
    const std::string digits = std::to_string(v);
    std::string out;
    out.reserve(digits.size() + digits.size() / 3);
    for (std::size_t i = 0; i < digits.size(); ++i) {
        if (i != 0 && (digits.size() - i) % 3 == 0) out.push_back(',');
        out.push_back(digits[i]);
    }
    return out;
}

/// Fixed-point with `decimals` digits, never scientific; non-finite -> `n/a`; a value that rounds to
/// zero never carries a minus sign (`-0.0000` is printed as `0.0000`).
inline std::string format_fixed(double v, int decimals)
{
    if (!std::isfinite(v)) return "n/a";
    char buf[512];
    const auto res = std::to_chars(buf, buf + sizeof buf, v, std::chars_format::fixed, decimals);
    if (res.ec != std::errc()) return "n/a";
    std::string s(buf, res.ptr);
    if (!s.empty() && s[0] == '-' && s.find_first_not_of("-0.") == std::string::npos) s.erase(0, 1);
    return s;
}

/// Length (1..4) of the well-formed UTF-8 sequence starting at `p`, or 0 if the bytes there are not
/// well-formed (stray continuation, truncated, overlong, surrogate, above U+10FFFF).
inline std::size_t utf8_sequence_length(const unsigned char* p, std::size_t n) noexcept
{
    if (n == 0) return 0;
    const unsigned b = p[0];
    const auto cont = [&](std::size_t i, unsigned lo, unsigned hi) { return i < n && p[i] >= lo && p[i] <= hi; };
    if (b < 0x80) return 1;
    if (b >= 0xC2 && b <= 0xDF) return cont(1, 0x80, 0xBF) ? 2 : 0;
    if (b >= 0xE0 && b <= 0xEF) {
        const unsigned lo = b == 0xE0 ? 0xA0 : 0x80;
        const unsigned hi = b == 0xED ? 0x9F : 0xBF;
        return cont(1, lo, hi) && cont(2, 0x80, 0xBF) ? 3 : 0;
    }
    if (b >= 0xF0 && b <= 0xF4) {
        const unsigned lo = b == 0xF0 ? 0x90 : 0x80;
        const unsigned hi = b == 0xF4 ? 0x8F : 0xBF;
        return cont(1, lo, hi) && cont(2, 0x80, 0xBF) && cont(3, 0x80, 0xBF) ? 4 : 0;
    }
    return 0;
}

/// Capitalise the first ASCII letter (`encrypted` -> `Encrypted`).
inline std::string capitalised(std::string s)
{
    if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') s[0] = static_cast<char>(s[0] - 'a' + 'A');
    return s;
}

} // namespace report_detail
} // namespace entropy
