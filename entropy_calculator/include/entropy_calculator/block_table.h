#pragma once

// CLI-side rendering of the --blocks table and its entropy bar (story 03.3).
// Header-only; depends on nothing but the standard library.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace entropy {

/// Width of the entropy bar in display columns.
constexpr int kBarWidth = 20;

/// Entropy (bits/byte) that fills the whole bar.
constexpr double kBarMaxBits = 8.0;

/**
 * @brief Render an entropy as a fixed-width bar, linear over 0..8 bits.
 *
 * The bar is always exactly `kBarWidth` display columns (code points): full cells are U+2588,
 * the fractional cell is one of the eighth blocks U+258F..U+2589, and the rest is padded with
 * spaces. The value is rounded to the nearest eighth of a cell (half away from zero); values
 * below 0 and NaN render empty, values above 8 render full. Output is always UTF-8 (there is no
 * ASCII fallback, also when piped).
 */
inline std::string render_bar(double entropy)
{
    // U+258F (1/8) .. U+2589 (7/8), left-aligned eighth blocks.
    static const char* const kPartial[8] = {
        "", "\xE2\x96\x8F", "\xE2\x96\x8E", "\xE2\x96\x8D", "\xE2\x96\x8C",
        "\xE2\x96\x8B", "\xE2\x96\x8A", "\xE2\x96\x89"};
    static const char* const kFull = "\xE2\x96\x88";

    constexpr int kTotalEighths = kBarWidth * 8;
    int eighths = 0;
    if (std::isnan(entropy) || entropy <= 0.0) {
        eighths = 0;
    } else if (entropy >= kBarMaxBits) { // includes +inf
        eighths = kTotalEighths;
    } else {
        eighths = static_cast<int>(std::lround(entropy / kBarMaxBits * kTotalEighths));
    }
    eighths = std::max(0, std::min(eighths, kTotalEighths));

    const int full = eighths / 8;
    const int rem = eighths % 8;
    std::string bar;
    for (int i = 0; i < full; ++i) bar += kFull;
    int used = full;
    if (rem != 0) {
        bar += kPartial[rem];
        ++used;
    }
    bar.append(static_cast<std::size_t>(kBarWidth - used), ' ');
    return bar;
}

/// One printed row (a region or a raw block).
struct TableRow {
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
    double entropy = 0.0;
    bool partial = false;
};

/// Marker printed in the last column of a row that covers a truncated tail block.
constexpr const char* kPartialMarker = "partial";

namespace detail {
inline std::string pad_left(const std::string& s, std::size_t width)
{
    return s.size() >= width ? s : std::string(width - s.size(), ' ') + s;
}
} // namespace detail

/**
 * @brief Render the aligned table: a header line followed by one line per row (in the given order).
 *
 * Columns (two spaces apart): offset in hex (`0x...`), offset in decimal, length in bytes, entropy
 * (4 decimals), the 20-column bar, and a `partial` marker for tail rows. Numeric columns are right
 * aligned to the widest value or header label, so every row's columns start where the header's do.
 * Trailing spaces are removed from each line. With no rows, a `(no data)` line follows the header.
 */
inline std::string render_table(const std::vector<TableRow>& rows)
{
    using detail::pad_left;

    const std::string h_hex = "Offset(hex)", h_dec = "Offset(dec)", h_len = "Length",
                      h_ent = "Entropy", h_bar = "Bar(0-8 bits)", h_note = "Note";
    std::size_t w_hex = h_hex.size(), w_dec = h_dec.size(), w_len = h_len.size(), w_ent = h_ent.size();

    struct Cells { std::string hex, dec, len, ent, bar, note; };
    std::vector<Cells> cells;
    cells.reserve(rows.size());
    for (const TableRow& r : rows) {
        char buf[32];
        std::snprintf(buf, sizeof buf, "0x%llX", static_cast<unsigned long long>(r.offset));
        Cells c;
        c.hex = buf;
        c.dec = std::to_string(r.offset);
        c.len = std::to_string(r.length);
        std::snprintf(buf, sizeof buf, "%.4f", std::isfinite(r.entropy) ? r.entropy + 0.0 : 0.0);
        c.ent = buf;
        c.bar = render_bar(r.entropy);
        c.note = r.partial ? kPartialMarker : "";
        w_hex = std::max(w_hex, c.hex.size());
        w_dec = std::max(w_dec, c.dec.size());
        w_len = std::max(w_len, c.len.size());
        w_ent = std::max(w_ent, c.ent.size());
        cells.push_back(std::move(c));
    }

    auto line = [&](const std::string& hex, const std::string& dec, const std::string& len,
                    const std::string& ent, const std::string& bar, const std::string& note) {
        // The bar is kBarWidth display columns but more bytes in UTF-8; pad by display width
        // (code points), so the header label is padded up to the bar width.
        std::string bar_col = bar;
        const std::size_t shown = static_cast<std::size_t>(std::count_if(
            bar.begin(), bar.end(), [](char ch) { return (static_cast<unsigned char>(ch) & 0xC0) != 0x80; }));
        if (shown < static_cast<std::size_t>(kBarWidth)) bar_col.append(kBarWidth - shown, ' ');
        std::string s = pad_left(hex, w_hex) + "  " + pad_left(dec, w_dec) + "  " + pad_left(len, w_len) + "  " +
                        pad_left(ent, w_ent) + "  " + bar_col + "  " + note;
        while (!s.empty() && s.back() == ' ') s.pop_back();
        return s + "\n";
    };

    std::string out = line(h_hex, h_dec, h_len, h_ent, h_bar, h_note);
    if (rows.empty()) {
        out += "(no data)\n";
        return out;
    }
    for (const Cells& c : cells) out += line(c.hex, c.dec, c.len, c.ent, c.bar, c.note);
    return out;
}

} // namespace entropy
