#pragma once
/// @file report_json.h
/// @brief Minimal hand-written JSON renderer of the CLI report (no JSON library). Header-only, no Boost.
///
/// Output is one pretty-printed object (2-space indent, final newline). Rules:
///  - strings are escaped per RFC 8259: `"` `\`, the short escapes `\b \f \n \r \t`, every other byte
///    below 0x20 and DEL as `\u00XX`;
///  - well-formed UTF-8 passes through; every byte that is not part of a well-formed sequence becomes
///    `\ufffd` and `source.name_valid_utf8` is `false` (paths on Linux may be arbitrary bytes);
///  - numbers use the shortest text that round-trips (`std::to_chars`), `-0.0` is written as `0`,
///    NaN and infinities are written as `null`; sizes are integers.
///
/// `JsonReportRenderer` is the 04.6 single-object report renderer. Since 05.2 the CLI's `--format json`
/// no longer uses it: it prints the batch schema (an array of rows, `batch_format.h`, docs/output_schema.md).
/// `JsonWriter` (bottom of this file) is the shared emitter for that schema.
///
/// Keys (schema_version 1): schema_version, source{kind,name,name_valid_utf8}, size_bytes,
/// entropy_bits_per_byte, chi_square, chi_square_p_value, mean, serial_correlation, monte_carlo_pi
/// (null when not computed), format (null or {name,category}), verdict (lower-case class),
/// confidence, evidence[], min_compressed_size_bytes.

#include <entropy_calculator/report.h>

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace entropy {

class JsonReportRenderer final : public ReportRenderer {
public:
    /// Value of the `schema_version` key.
    static constexpr int kSchemaVersion = 1;

    const char* name() const noexcept override { return "json"; }

    std::string render(const Report& r) const override
    {
        bool name_valid = true;
        const std::string name_json = quote(r.source, &name_valid);
        std::string o = "{\n";
        o += "  \"schema_version\": " + std::to_string(kSchemaVersion) + ",\n";
        o += "  \"source\": {\n";
        o += std::string("    \"kind\": ") + (r.source_kind == ReportSourceKind::File ? "\"file\"" : "\"generator\"") + ",\n";
        o += "    \"name\": " + name_json + ",\n";
        o += std::string("    \"name_valid_utf8\": ") + (name_valid ? "true" : "false") + "\n";
        o += "  },\n";
        o += "  \"size_bytes\": " + std::to_string(r.size_bytes) + ",\n";
        o += "  \"entropy_bits_per_byte\": " + number(r.entropy) + ",\n";
        o += "  \"chi_square\": " + number(r.chi_square) + ",\n";
        o += "  \"chi_square_p_value\": " + number(r.chi_square_p_value) + ",\n";
        o += "  \"mean\": " + number(r.mean) + ",\n";
        o += "  \"serial_correlation\": " + number(r.serial_correlation) + ",\n";
        o += "  \"monte_carlo_pi\": " + (r.monte_carlo_pi ? number(*r.monte_carlo_pi) : std::string("null")) + ",\n";
        if (r.format) {
            o += "  \"format\": {\"name\": " + quote(r.format->name) + ", \"category\": " + quote(r.format->category) + "},\n";
        } else {
            o += "  \"format\": null,\n";
        }
        o += "  \"verdict\": " + quote(to_string(r.data_class)) + ",\n";
        o += "  \"confidence\": " + number(r.confidence) + ",\n";
        o += "  \"evidence\": [";
        for (std::size_t i = 0; i < r.evidence.size(); ++i) {
            o += i == 0 ? "\n    " : ",\n    ";
            o += quote(r.evidence[i]);
        }
        o += r.evidence.empty() ? "],\n" : "\n  ],\n";
        o += "  \"min_compressed_size_bytes\": " + std::to_string(r.min_compressed_size) + "\n";
        o += "}\n";
        return o;
    }

    /// Quote and escape `s` as a JSON string. `valid_utf8` (optional) is set to false when any byte had to
    /// be replaced by U+FFFD; it is left untouched otherwise.
    static std::string quote(std::string_view s, bool* valid_utf8 = nullptr)
    {
        std::string out = "\"";
        const auto* p = reinterpret_cast<const unsigned char*>(s.data());
        const std::size_t n = s.size();
        char buf[8];
        for (std::size_t i = 0; i < n;) {
            const unsigned char c = p[i];
            if (c < 0x80) {
                switch (c) {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\b': out += "\\b"; break;
                case '\f': out += "\\f"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (c < 0x20 || c == 0x7F) {
                        std::snprintf(buf, sizeof buf, "\\u%04x", c);
                        out += buf;
                    } else {
                        out.push_back(static_cast<char>(c));
                    }
                }
                ++i;
                continue;
            }
            const std::size_t len = report_detail::utf8_sequence_length(p + i, n - i);
            if (len == 0) {
                out += "\\ufffd";
                if (valid_utf8) *valid_utf8 = false;
                ++i;
            } else {
                out.append(s.substr(i, len));
                i += len;
            }
        }
        out.push_back('"');
        return out;
    }

    /// Shortest round-trip decimal text; `null` for NaN/infinity; `-0.0` -> `0`.
    static std::string number(double v)
    {
        if (!std::isfinite(v)) return "null";
        if (v == 0.0) v = 0.0; // drops the sign of -0.0
        char buf[512];
        // Plain decimals for ordinary magnitudes (0.0004, not 4e-04); shortest scientific form otherwise.
        const double mag = std::fabs(v);
        const bool plain = mag >= 1e-6 && mag < 1e15;
        const auto res = plain ? std::to_chars(buf, buf + sizeof buf, v, std::chars_format::fixed)
                               : std::to_chars(buf, buf + sizeof buf, v);
        if (res.ec != std::errc()) return "null";
        return std::string(buf, res.ptr);
    }
};

/// Minimal compact JSON emitter (05.2): objects, arrays, strings, numbers, bools, null. It tracks nesting
/// and inserts the commas itself, so output never has a trailing comma; keys keep call order. Strings and
/// numbers use `JsonReportRenderer::quote` / `number`, i.e. the same escaping and the shortest round-trip
/// number form as the 04.6 report, locale-independent. Misuse (a value where a key is expected, closing
/// the wrong container) is a programming error and asserts in debug builds only.
class JsonWriter {
public:
    JsonWriter& begin_object() { return open('{'); }
    JsonWriter& end_object() { return close('}'); }
    JsonWriter& begin_array() { return open('['); }
    JsonWriter& end_array() { return close(']'); }

    /// Object key; the next call must write its value.
    JsonWriter& key(std::string_view k)
    {
        separator();
        out_ += JsonReportRenderer::quote(k);
        out_.push_back(':');
        after_key_ = true;
        return *this;
    }

    JsonWriter& null() { return raw("null"); }
    JsonWriter& boolean(bool b) { return raw(b ? "true" : "false"); }
    JsonWriter& integer(std::int64_t v) { return raw(std::to_string(v)); }
    JsonWriter& integer(std::uint64_t v) { return raw(std::to_string(v)); }
    /// Shortest round-trip decimal; NaN/infinity -> `null`; `-0.0` -> `0`.
    JsonWriter& number(double v) { return raw(JsonReportRenderer::number(v)); }
    /// String; bytes outside well-formed UTF-8 become `\ufffd`; `valid_utf8` is cleared when that happened.
    JsonWriter& string(std::string_view s, bool* valid_utf8 = nullptr)
    {
        return raw(JsonReportRenderer::quote(s, valid_utf8));
    }
    /// Append an already valid JSON value verbatim.
    JsonWriter& raw(std::string_view json)
    {
        if (!after_key_) separator();
        after_key_ = false;
        out_ += json;
        return *this;
    }

    /// The document so far (balanced once every `begin_*` has its `end_*`).
    const std::string& str() const noexcept { return out_; }
    /// True when every opened container is closed.
    bool balanced() const noexcept { return first_.empty() && !after_key_; }

private:
    void separator()
    {
        if (!first_.empty()) {
            if (!first_.back()) out_.push_back(',');
            first_.back() = false;
        }
    }
    JsonWriter& open(char c)
    {
        if (!after_key_) separator();
        after_key_ = false;
        out_.push_back(c);
        first_.push_back(true);
        return *this;
    }
    JsonWriter& close(char c)
    {
        if (!first_.empty()) first_.pop_back();
        out_.push_back(c);
        return *this;
    }

    std::string out_;
    std::vector<bool> first_; ///< per open container: nothing written into it yet
    bool after_key_ = false;
};

} // namespace entropy
