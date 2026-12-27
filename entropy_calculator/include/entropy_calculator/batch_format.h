#pragma once
/// @file batch_format.h
/// @brief Serialisation of one `BatchRow` as a JSON object or a CSV record (story 05.2). Header-only, no
///        Boost, no JSON library. The schema is documented in `docs/output_schema.md` (a test keeps doc and
///        code in step).
///
/// Rules shared by both formats:
///  - every row has the same fields; the numeric/verdict fields are `null` (JSON) or empty (CSV) on `error`
///    and `skipped` rows, never absent and never `0`;
///  - numbers use the 04.6 shortest round-trip form (`JsonReportRenderer::number`);
///  - a path that is not well-formed UTF-8 is written with U+FFFD for every bad byte and the original bytes
///    are kept as standard base64 in `path_b64` (JSON: only when a replacement happened; CSV: a column that
///    is empty otherwise);
///  - CSV is RFC 4180 (CRLF records); a cell is quoted when it contains `,` `"` CR LF or starts/ends with a
///    space. Cells starting with `= + - @` are NOT altered (documented; spreadsheets users should import as
///    text).

#include <entropy_calculator/batch_row.h>
#include <entropy_calculator/report.h>
#include <entropy_calculator/report_json.h>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace entropy {

/// Value of the `schema` field/column. Additive fields keep 1; renaming, removing or re-typing bumps it.
inline constexpr int kOutputSchemaVersion = 1;

/// JSON keys present in EVERY row object, in output order (`path_b64` and `regions` are optional extras).
inline constexpr std::array<const char*, 17> kRowJsonKeys = {
    "schema", "seq", "path", "status", "error", "reason", "size", "entropy", "chi_square", "p_value",
    "mean", "serial_correlation", "verdict", "confidence", "magic", "min_compressed_size", "evidence"};

/// Optional JSON keys: `path_b64` (right after `path`, only when the path needed U+FFFD replacement) and
/// `regions` (last, only with `--blocks`).
inline constexpr const char* kRowJsonKeyPathB64 = "path_b64";
inline constexpr const char* kRowJsonKeyRegions = "regions";

/// CSV columns in output order.
inline constexpr std::array<const char*, 18> kCsvColumns = {
    "schema", "seq", "path", "path_b64", "status", "error", "reason", "size", "entropy", "chi_square",
    "p_value", "mean", "serial_correlation", "verdict", "confidence", "magic", "min_compressed_size", "evidence"};

/// Keys of one element of the `regions` array.
inline constexpr std::array<const char*, 7> kRegionJsonKeys = {"offset", "length", "min", "mean", "max", "partial", "class"};

/// Separator between evidence items inside the single CSV `evidence` cell.
inline constexpr const char* kCsvEvidenceSeparator = "; ";

namespace batch_detail {

/// Standard base64 (RFC 4648, with padding) of arbitrary bytes.
inline std::string base64(std::string_view bytes)
{
    static const char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    std::size_t i = 0;
    for (; i + 2 < bytes.size(); i += 3) {
        const std::uint32_t v = (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i])) << 16) |
                                (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i + 1])) << 8) |
                                static_cast<unsigned char>(bytes[i + 2]);
        out.push_back(kAlphabet[(v >> 18) & 63]);
        out.push_back(kAlphabet[(v >> 12) & 63]);
        out.push_back(kAlphabet[(v >> 6) & 63]);
        out.push_back(kAlphabet[v & 63]);
    }
    if (i + 1 == bytes.size()) {
        const std::uint32_t v = static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i])) << 16;
        out.push_back(kAlphabet[(v >> 18) & 63]);
        out.push_back(kAlphabet[(v >> 12) & 63]);
        out += "==";
    } else if (i + 2 == bytes.size()) {
        const std::uint32_t v = (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i])) << 16) |
                                (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i + 1])) << 8);
        out.push_back(kAlphabet[(v >> 18) & 63]);
        out.push_back(kAlphabet[(v >> 12) & 63]);
        out.push_back(kAlphabet[(v >> 6) & 63]);
        out.push_back('=');
    }
    return out;
}

/// `s` with every byte that is not part of a well-formed UTF-8 sequence replaced by U+FFFD (EF BF BD).
/// `replaced` (optional) is set to true when anything was replaced; it is never cleared.
inline std::string replace_invalid_utf8(std::string_view s, bool* replaced = nullptr)
{
    std::string out;
    out.reserve(s.size());
    const auto* p = reinterpret_cast<const unsigned char*>(s.data());
    for (std::size_t i = 0; i < s.size();) {
        const std::size_t len = report_detail::utf8_sequence_length(p + i, s.size() - i);
        if (len == 0) {
            out += "\xEF\xBF\xBD";
            if (replaced) *replaced = true;
            ++i;
        } else {
            out.append(s.substr(i, len));
            i += len;
        }
    }
    return out;
}

/// RFC 4180 cell: quoted (inner `"` doubled) when it holds `,` `"` CR LF or has a leading/trailing space.
/// `force_quote` quotes a non-empty cell regardless (the evidence cell).
inline std::string csv_cell(std::string_view s, bool force_quote = false)
{
    bool quote = force_quote && !s.empty();
    if (!s.empty() && (s.front() == ' ' || s.back() == ' ')) quote = true;
    if (!quote) {
        for (const char c : s) {
            if (c == ',' || c == '"' || c == '\r' || c == '\n') {
                quote = true;
                break;
            }
        }
    }
    if (!quote) return std::string(s);
    std::string out = "\"";
    for (const char c : s) {
        if (c == '"') out.push_back('"');
        out.push_back(c);
    }
    out.push_back('"');
    return out;
}

/// The statistics of a row, or null when the row has none (error/skipped, or a text-blocks row).
inline const Report* row_report(const BatchRow& row) noexcept
{
    return row.status == RowStatus::Ok && row.report ? &*row.report : nullptr;
}

} // namespace batch_detail

/// One row as a compact single-line JSON object (no trailing newline). See docs/output_schema.md.
inline std::string row_to_json(const BatchRow& row)
{
    JsonWriter w;
    bool path_valid = true;
    w.begin_object();
    w.key("schema").integer(static_cast<std::int64_t>(kOutputSchemaVersion));
    w.key("seq").integer(static_cast<std::uint64_t>(row.seq));
    w.key("path").string(row.path, &path_valid);
    if (!path_valid) w.key(kRowJsonKeyPathB64).string(batch_detail::base64(row.path));
    w.key("status").string(to_string(row.status));
    w.key("error");
    if (row.status == RowStatus::Error) w.string(row.error); else w.null();
    w.key("reason");
    if (row.reason.empty()) w.null(); else w.string(row.reason);

    const Report* r = batch_detail::row_report(row);
    const auto num = [&](const char* k, double v) {
        w.key(k);
        if (r) w.number(v); else w.null();
    };
    w.key("size");
    if (r) w.integer(r->size_bytes); else w.null();
    num("entropy", r ? r->entropy : 0.0);
    num("chi_square", r ? r->chi_square : 0.0);
    num("p_value", r ? r->chi_square_p_value : 0.0);
    num("mean", r ? r->mean : 0.0);
    num("serial_correlation", r ? r->serial_correlation : 0.0);
    w.key("verdict");
    if (r) w.string(to_string(r->data_class)); else w.null();
    num("confidence", r ? r->confidence : 0.0);
    w.key("magic");
    if (r && r->format) w.string(r->format->name); else w.null();
    w.key("min_compressed_size");
    if (r) w.integer(r->min_compressed_size); else w.null();
    w.key("evidence");
    if (r) {
        w.begin_array();
        for (const std::string& e : r->evidence) w.string(e);
        w.end_array();
    } else {
        w.null();
    }
    if (row.regions) {
        w.key(kRowJsonKeyRegions).begin_array();
        for (const Region& g : *row.regions) {
            w.begin_object();
            w.key("offset").integer(g.offset);
            w.key("length").integer(g.length);
            w.key("min").number(g.min);
            w.key("mean").number(g.mean);
            w.key("max").number(g.max);
            w.key("partial").boolean(g.partial);
            w.key("class").string(to_string(g.data_class));
            w.end_object();
        }
        w.end_array();
    }
    w.end_object();
    return w.str();
}

/// The CSV header record (CRLF-terminated).
inline std::string csv_header()
{
    std::string out;
    for (std::size_t i = 0; i < kCsvColumns.size(); ++i) {
        if (i != 0) out.push_back(',');
        out += kCsvColumns[i];
    }
    out += "\r\n";
    return out;
}

/// One row as a CSV record (CRLF-terminated), columns as in `kCsvColumns`. Regions are not representable
/// (`--blocks` with csv is a usage error), so `row.regions` is ignored.
inline std::string row_to_csv(const BatchRow& row)
{
    using batch_detail::csv_cell;
    const Report* r = batch_detail::row_report(row);
    const auto num = [&](double v) { return r ? JsonReportRenderer::number(v) : std::string(); };
    // `number` yields "null" for non-finite values: an empty cell is the CSV spelling of null.
    const auto cell_num = [&](double v) {
        std::string s = num(v);
        return s == "null" ? std::string() : s;
    };
    bool replaced = false;
    const std::string path = batch_detail::replace_invalid_utf8(row.path, &replaced);
    std::string evidence;
    if (r) {
        for (std::size_t i = 0; i < r->evidence.size(); ++i) {
            if (i != 0) evidence += kCsvEvidenceSeparator;
            evidence += r->evidence[i];
        }
    }
    const std::string error = row.status == RowStatus::Error ? batch_detail::replace_invalid_utf8(row.error) : std::string();

    std::string out;
    bool first = true;
    const auto add = [&](const std::string& cell) {
        if (!first) out.push_back(',');
        first = false;
        out += cell;
    };
    add(std::to_string(kOutputSchemaVersion));
    add(std::to_string(row.seq));
    add(csv_cell(path));
    add(replaced ? batch_detail::base64(row.path) : std::string());
    add(to_string(row.status));
    add(csv_cell(error));
    add(csv_cell(row.reason));
    add(r ? std::to_string(r->size_bytes) : std::string());
    add(cell_num(r ? r->entropy : 0.0));
    add(cell_num(r ? r->chi_square : 0.0));
    add(cell_num(r ? r->chi_square_p_value : 0.0));
    add(cell_num(r ? r->mean : 0.0));
    add(cell_num(r ? r->serial_correlation : 0.0));
    add(r ? to_string(r->data_class) : std::string());
    add(cell_num(r ? r->confidence : 0.0));
    add(r && r->format ? csv_cell(r->format->name) : std::string());
    add(r ? std::to_string(r->min_compressed_size) : std::string());
    add(csv_cell(batch_detail::replace_invalid_utf8(evidence), true));
    out += "\r\n";
    return out;
}

/// Wrap a single report as a row (seq 0, path = the report's source) for the per-report renderers.
inline BatchRow row_from_report(const Report& report)
{
    BatchRow row;
    row.seq = 0;
    row.path = report.source;
    row.status = RowStatus::Ok;
    row.report = report;
    return row;
}

/// `--format jsonl` for one `Report`: the row object plus `\n`.
class JsonlReportRenderer final : public ReportRenderer {
public:
    const char* name() const noexcept override { return "jsonl"; }
    std::string render(const Report& report) const override { return row_to_json(row_from_report(report)) + "\n"; }
};

/// `--format csv` for one `Report`: the header record and one data record.
class CsvReportRenderer final : public ReportRenderer {
public:
    const char* name() const noexcept override { return "csv"; }
    std::string render(const Report& report) const override { return csv_header() + row_to_csv(row_from_report(report)); }
};

} // namespace entropy
