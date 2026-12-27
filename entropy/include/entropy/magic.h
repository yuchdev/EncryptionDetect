// Story 04.3: format recognition by magic bytes. Header-only, no Boost, no new link deps.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string_view>

namespace entropy {

/// Broad family of a recognised container format. Also drives the CLI/CSV label (see to_string()).
/// `EncryptedContainer` is deliberately separate from `Compressed`: a recognised encryption header
/// (OpenPGP, LUKS, OpenSSL `Salted__`) must never be reported as "compressed".
enum class FormatCategory : std::uint8_t {
    Compressed,
    Executable,
    Image,
    Document,
    Database,
    Archive,
    EncryptedContainer
};

/// Stable lower-case label for a category (used by the CLI and CSV later; never changes).
/// @return a non-empty static string; "unknown" for an out-of-range value.
constexpr const char* to_string(FormatCategory c) noexcept
{
    switch (c) {
    case FormatCategory::Compressed: return "compressed";
    case FormatCategory::Executable: return "executable";
    case FormatCategory::Image: return "image";
    case FormatCategory::Document: return "document";
    case FormatCategory::Database: return "database";
    case FormatCategory::Archive: return "archive";
    case FormatCategory::EncryptedContainer: return "encrypted-container";
    }
    return "unknown";
}

/// Number of leading bytes detect() ever examines; every signature must lie inside it.
inline constexpr std::size_t kMagicWindow = 64;

/// Maximum pattern length of one table row.
inline constexpr std::size_t kMagicMaxPatternLength = 32;

/// Extra verification applied after the byte pattern matched.
enum class SignatureCheck : std::uint8_t {
    None,
    /// PE: `MZ` alone is only 2 bytes, so the DOS header's `e_lfanew` (u32 LE at offset 60) is also
    /// checked. Needs n >= 64 (otherwise no match). If `e_lfanew + 4 <= 64` the bytes `PE\0\0` must be
    /// there; if the PE header lies beyond the 64-byte window it cannot be verified, so it is accepted
    /// only when `e_lfanew` is plausible (<= 0x100000). Together this is well over 4 effective bytes.
    PeHeader
};

/// One row of the signature table. Adding a format is one line.
/// A byte of the head matches pattern byte i when it is equal; the *last* pattern byte is compared
/// under `last_byte_mask` (default 0xFF = exact), which lets a row accept a value range there
/// (gzip flags, bzip2 level digit, JPEG marker class, Mach-O fat arch count).
struct MagicSignature {
    const char* name;           ///< unique, stable, lower-case identifier ("gzip", "mach-o-64-le", ...)
    FormatCategory category;
    std::uint8_t offset;        ///< position of the pattern inside the head
    std::uint8_t length;        ///< pattern length, 1..kMagicMaxPatternLength; offset + length <= kMagicWindow
    std::uint8_t pattern[kMagicMaxPatternLength];
    std::uint8_t last_byte_mask = 0xFF; ///< bits of the last pattern byte that are compared
    SignatureCheck check = SignatureCheck::None;
};

/// Result of a successful detect(). `name` points to the matched row's static string (it lives as long
/// as the table that was searched; for the built-in table, for the whole program).
struct Magic {
    std::string_view name;
    FormatCategory category;
};

/// Built-in table. Order is the tie-break: the first matching row wins. Every row matches at least
/// 4 bytes (some through `last_byte_mask`/`check`); DOCX/JAR share zip's `PK\3\4` and are reported as zip.
inline constexpr MagicSignature kMagicTable[] = {
    // Compressed
    {"gzip", FormatCategory::Compressed, 0, 4, {0x1F, 0x8B, 0x08, 0x00}, 0xE0},       // flags reserved bits 5-7 == 0
    {"xz", FormatCategory::Compressed, 0, 6, {0xFD, '7', 'z', 'X', 'Z', 0x00}},
    {"bzip2", FormatCategory::Compressed, 0, 4, {'B', 'Z', 'h', 0x30}, 0xF0},          // level digit '1'..'9' (0x30..0x3F)
    {"zstd", FormatCategory::Compressed, 0, 4, {0x28, 0xB5, 0x2F, 0xFD}},
    {"lz4", FormatCategory::Compressed, 0, 4, {0x04, 0x22, 0x4D, 0x18}},
    {"mp4", FormatCategory::Compressed, 4, 4, {'f', 't', 'y', 'p'}},                   // ISO base media `ftyp` at offset 4
    // Archive
    {"zip", FormatCategory::Archive, 0, 4, {'P', 'K', 0x03, 0x04}},
    {"7z", FormatCategory::Archive, 0, 6, {'7', 'z', 0xBC, 0xAF, 0x27, 0x1C}},
    {"rar", FormatCategory::Archive, 0, 6, {'R', 'a', 'r', '!', 0x1A, 0x07}},
    // Image
    {"png", FormatCategory::Image, 0, 8, {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A}},
    {"jpeg", FormatCategory::Image, 0, 4, {0xFF, 0xD8, 0xFF, 0xC0}, 0xC0},             // FF D8 FF + marker byte >= 0xC0
    {"gif", FormatCategory::Image, 0, 4, {'G', 'I', 'F', '8'}},
    // Document
    {"pdf", FormatCategory::Document, 0, 5, {'%', 'P', 'D', 'F', '-'}},
    // Executable
    {"elf", FormatCategory::Executable, 0, 4, {0x7F, 'E', 'L', 'F'}},
    {"pe", FormatCategory::Executable, 0, 2, {'M', 'Z'}, 0xFF, SignatureCheck::PeHeader},
    {"mach-o-32-le", FormatCategory::Executable, 0, 4, {0xCE, 0xFA, 0xED, 0xFE}},
    {"mach-o-64-le", FormatCategory::Executable, 0, 4, {0xCF, 0xFA, 0xED, 0xFE}},
    {"mach-o-32-be", FormatCategory::Executable, 0, 4, {0xFE, 0xED, 0xFA, 0xCE}},
    {"mach-o-64-be", FormatCategory::Executable, 0, 4, {0xFE, 0xED, 0xFA, 0xCF}},
    // Fat: CA FE BA BE + arch count (u32 BE) < 32; Java class files share CAFEBABE but have a version >= 45 there.
    {"mach-o-fat", FormatCategory::Executable, 0, 8, {0xCA, 0xFE, 0xBA, 0xBE, 0x00, 0x00, 0x00, 0x00}, 0xE0},
    // Database
    {"sqlite", FormatCategory::Database, 0, 16,
     {'S', 'Q', 'L', 'i', 't', 'e', ' ', 'f', 'o', 'r', 'm', 'a', 't', ' ', '3', 0x00}},
    // Encrypted containers
    {"openpgp", FormatCategory::EncryptedContainer, 0, 4, {0x8C, 0x0D, 0x04, 0x00}, 0xF0}, // `gpg -c` SKESK packet (old format, tag 3, v4, cipher id < 16)
    {"openpgp-armored", FormatCategory::EncryptedContainer, 0, 27,
     {'-', '-', '-', '-', '-', 'B', 'E', 'G', 'I', 'N', ' ', 'P', 'G', 'P', ' ', 'M', 'E', 'S', 'S', 'A', 'G', 'E', '-', '-', '-', '-', '-'}},
    {"luks", FormatCategory::EncryptedContainer, 0, 6, {'L', 'U', 'K', 'S', 0xBA, 0xBE}},
    {"openssl-salted", FormatCategory::EncryptedContainer, 0, 8, {'S', 'a', 'l', 't', 'e', 'd', '_', '_'}},
};

/// Number of rows in kMagicTable.
inline constexpr std::size_t kMagicTableSize = sizeof(kMagicTable) / sizeof(kMagicTable[0]);

namespace detail {

/// True if the row's pattern (and extra check) matches `head[0, n)`. Never reads at or past `head + n`.
inline bool magic_row_matches(const MagicSignature& row, const std::uint8_t* head, std::size_t n) noexcept
{
    const std::size_t len = row.length;
    if (len == 0 || len > kMagicMaxPatternLength) return false;
    if (static_cast<std::size_t>(row.offset) + len > n) return false;
    for (std::size_t i = 0; i < len; ++i) {
        const std::uint8_t mask = (i + 1 == len) ? row.last_byte_mask : std::uint8_t{0xFF};
        if ((head[row.offset + i] & mask) != (row.pattern[i] & mask)) return false;
    }
    if (row.check == SignatureCheck::PeHeader) {
        if (n < kMagicWindow) return false; // e_lfanew (offset 60..63) not available
        const std::uint32_t lfanew = static_cast<std::uint32_t>(head[60]) | (static_cast<std::uint32_t>(head[61]) << 8) |
                                     (static_cast<std::uint32_t>(head[62]) << 16) |
                                     (static_cast<std::uint32_t>(head[63]) << 24);
        if (lfanew <= kMagicWindow - 4) { // lfanew + 4 <= 64 (no overflow): header inside the window, verify it
            return head[lfanew] == 'P' && head[lfanew + 1] == 'E' && head[lfanew + 2] == 0 && head[lfanew + 3] == 0;
        }
        return lfanew <= 0x100000u; // beyond the window: cannot verify, require plausibility
    }
    return true;
}

} // namespace detail

/// Matches `head[0, min(n, 64))` against `table[0, count)`; the first matching row wins.
/// Allocation-free and thread-safe (no shared mutable state). Bytes at or after index 64 are ignored.
/// @throws std::invalid_argument if `head == nullptr` and `n > 0`.
/// @return the matching row's name and category, or an empty optional.
inline std::optional<Magic> detect(const std::uint8_t* head, std::size_t n, const MagicSignature* table,
                                   std::size_t count)
{
    if (head == nullptr && n > 0) {
        throw std::invalid_argument("entropy::detect: null head with non-zero size");
    }
    if (n == 0 || table == nullptr) return std::nullopt;
    const std::size_t window = n < kMagicWindow ? n : kMagicWindow;
    for (std::size_t i = 0; i < count; ++i) {
        if (detail::magic_row_matches(table[i], head, window)) {
            return Magic{table[i].name, table[i].category};
        }
    }
    return std::nullopt;
}

/// detect() over the built-in kMagicTable.
inline std::optional<Magic> detect(const std::uint8_t* head, std::size_t n)
{
    return detect(head, n, kMagicTable, kMagicTableSize);
}

} // namespace entropy
