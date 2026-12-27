#pragma once
/// @file report_text.h
/// @brief Plain-text renderer of the CLI report (layout of story 04.6). Header-only, no Boost.
///
/// ```
/// File:        sample.bin
/// Size:        1,048,576 bytes
/// Entropy:     7.999812 bits/byte
/// Chi-square:  248.3 (p = 0.61)
/// Mean:        127.49
/// Serial corr: 0.0004
/// Format:      none detected
/// Verdict:     Encrypted (confidence 0.97)
/// Evidence:    first reason; second reason, wrapped at 80 columns with
///              the continuation indented to the value column
/// Min compressed size: 1,048,551 bytes
/// ```
/// `-r` runs print `Source:` instead of `File:`. A Monte Carlo pi line (`Pi estimate:`) follows
/// `Serial corr:` only when the model carries one. No line has trailing whitespace; non-finite numbers
/// print `n/a`; control characters in the source name are escaped (terminal-injection guard) while other
/// bytes, including non-ASCII ones, pass through unchanged.

#include <entropy_calculator/report.h>

#include <cstdio>
#include <string>
#include <string_view>

namespace entropy {

class TextReportRenderer final : public ReportRenderer {
public:
    /// Width of the label column (`"Chi-square:  "`), also the continuation indent of the evidence.
    static constexpr std::size_t kValueColumn = 13;
    /// Evidence lines are wrapped so they do not exceed this many columns (a single longer word is kept whole).
    static constexpr std::size_t kWrapColumns = 80;

    const char* name() const noexcept override { return "text"; }

    std::string render(const Report& r) const override
    {
        using report_detail::format_fixed;
        using report_detail::format_thousands;
        std::string out;
        line(out, r.source_kind == ReportSourceKind::File ? "File:" : "Source:", escape_for_terminal(r.source));
        line(out, "Size:", format_thousands(r.size_bytes) + " bytes");
        line(out, "Entropy:", format_fixed(r.entropy, 6) + " bits/byte");

        std::string p;
        if (!std::isfinite(r.chi_square_p_value)) {
            p = "p = n/a";
        } else if (format_fixed(r.chi_square_p_value, 2) == "0.00") {
            p = "p < 0.01";
        } else {
            p = "p = " + format_fixed(r.chi_square_p_value, 2);
        }
        line(out, "Chi-square:", format_fixed(r.chi_square, 1) + " (" + p + ")");
        line(out, "Mean:", format_fixed(r.mean, 2));
        line(out, "Serial corr:", format_fixed(r.serial_correlation, 4));
        if (r.monte_carlo_pi) line(out, "Pi estimate:", format_fixed(*r.monte_carlo_pi, 6));

        line(out, "Format:",
             r.format ? r.format->name + " (" + report_detail::capitalised(r.format->category) + ")"
                      : std::string("none detected"));
        line(out, "Verdict:",
             report_detail::capitalised(to_string(r.data_class)) + " (confidence " + format_fixed(r.confidence, 2) +
                 ")");
        evidence(out, r.evidence);
        // Longer than the label column on purpose: one space, as in the spec layout.
        out += "Min compressed size: " + format_thousands(r.min_compressed_size) + " bytes\n";
        return out;
    }

    /// Escape bytes that could drive a terminal: C0 controls and DEL as `\xHH`, C1 controls (UTF-8
    /// U+0080..U+009F) as `\u00HH`. Everything else is copied unchanged.
    static std::string escape_for_terminal(std::string_view s)
    {
        std::string out;
        out.reserve(s.size());
        char buf[8];
        for (std::size_t i = 0; i < s.size(); ++i) {
            const auto c = static_cast<unsigned char>(s[i]);
            if (c < 0x20 || c == 0x7F) {
                std::snprintf(buf, sizeof buf, "\\x%02x", c);
                out += buf;
            } else if (c == 0xC2 && i + 1 < s.size() && static_cast<unsigned char>(s[i + 1]) >= 0x80 &&
                       static_cast<unsigned char>(s[i + 1]) <= 0x9F) {
                std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned char>(s[i + 1]));
                out += buf;
                ++i;
            } else {
                out.push_back(s[i]);
            }
        }
        return out;
    }

private:
    static void line(std::string& out, const std::string& label, const std::string& value)
    {
        out += label;
        out.append(label.size() < kValueColumn ? kValueColumn - label.size() : 1, ' ');
        out += value;
        out.push_back('\n');
    }

    /// `Evidence:` line(s): items joined by `; `, greedy word wrap at kWrapColumns, continuation lines
    /// indented to the value column.
    static void evidence(std::string& out, const std::vector<std::string>& items)
    {
        const std::string label = "Evidence:";
        if (items.empty()) {
            line(out, label, "none");
            return;
        }
        std::string current = label;
        current.append(kValueColumn - label.size(), ' ');
        bool line_has_word = false;
        for (std::size_t i = 0; i < items.size(); ++i) {
            const bool last_item = i + 1 == items.size();
            std::size_t pos = 0;
            const std::string& item = items[i];
            while (pos < item.size()) {
                while (pos < item.size() && item[pos] == ' ') ++pos;
                if (pos >= item.size()) break;
                std::size_t end = item.find(' ', pos);
                if (end == std::string::npos) end = item.size();
                std::string word = item.substr(pos, end - pos);
                pos = end;
                // The separator belongs to the last word of an item.
                const bool item_done = [&] {
                    std::size_t q = pos;
                    while (q < item.size() && item[q] == ' ') ++q;
                    return q >= item.size();
                }();
                if (item_done && !last_item) word.push_back(';');
                if (line_has_word && current.size() + 1 + word.size() > kWrapColumns) {
                    out += current;
                    out.push_back('\n');
                    current.assign(kValueColumn, ' ');
                    line_has_word = false;
                }
                if (line_has_word) current.push_back(' ');
                current += word;
                line_has_word = true;
            }
        }
        if (!line_has_word) { // only empty items: never leave trailing whitespace
            line(out, label, "none");
            return;
        }
        out += current;
        out.push_back('\n');
    }
};

} // namespace entropy
