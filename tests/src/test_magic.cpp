// Story 04.3: format recognition by magic bytes (entropy/magic.h).
//
// Test classification (unit tests; boundary: header-only entropy::detect / kMagicTable; committed real
// headers under tests/fixtures/magic/, each <= 64 bytes):
//  - magic_table_*: table invariants (names, lengths, window, categories, required formats).
//    On failure first check the offending row in kMagicTable (magic.h).
//  - magic_every_signature_*: fixtures are built from the table's own offset/pattern, so every new row
//    is tested automatically. On failure first check whether an earlier row shadows the new one
//    (first match wins) or the new row's pattern/mask.
//  - magic_real_headers_detected: real ELF/PE/PNG/JPEG/PDF/gzip/SQLite heads. On failure first check
//    the row for that format (e.g. gzip flag mask, PE e_lfanew check).
//  - magic_random_head_*: 10,000 random heads with fixed seed kSeed (printed on failure). On failure
//    first check for a too-short/too-permissive row; do NOT change the seed.
//  - magic_short_*/empty/null/longer_than_64/pe_*: bounds handling; the ASan build proves no read past n.
//  - magic_detect_is_constexpr_table_no_allocation / thread_safe: no heap, no shared mutable state.

#include <boost/test/unit_test.hpp>

#include <entropy/magic.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

/// Defined in alloc_counter.cpp (global operator new replacement that only counts calls).
unsigned long long entropy_test_new_calls();

namespace {

using entropy::FormatCategory;
using entropy::kMagicTable;
using entropy::kMagicTableSize;
using entropy::kMagicWindow;
using entropy::MagicSignature;
using entropy::SignatureCheck;
using Bytes = std::vector<std::uint8_t>;

/// Fixed seed; printed on failure.
constexpr std::uint32_t kSeed = 20261122u;

std::uint8_t random_byte(std::mt19937& rng) { return static_cast<std::uint8_t>(rng() >> 11); }

/// 64-byte head: pattern at its offset, zeros elsewhere, or random bytes after the pattern when rng is set.
/// Rows with the PE check also get a valid e_lfanew (0xF8, beyond the window) at offset 60.
Bytes make_head(const MagicSignature& row, std::mt19937* rng = nullptr)
{
    Bytes head(kMagicWindow, 0);
    std::copy(row.pattern, row.pattern + row.length, head.begin() + row.offset);
    if (rng) {
        for (std::size_t i = row.offset + row.length; i < head.size(); ++i) head[i] = random_byte(*rng);
    }
    if (row.check == SignatureCheck::PeHeader) {
        head[60] = 0xF8; head[61] = head[62] = head[63] = 0;
    }
    return head;
}

Bytes read_file(const std::string& name)
{
    std::ifstream in(std::string(ENTROPY_FIXTURES_DIR) + "/magic/" + name, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

const MagicSignature* find_row(const std::string& name)
{
    for (const auto& r : kMagicTable) if (name == r.name) return &r;
    return nullptr;
}

constexpr bool table_static_ok()
{
    for (std::size_t i = 0; i < kMagicTableSize; ++i)
        if (kMagicTable[i].length == 0 || kMagicTable[i].offset + kMagicTable[i].length > kMagicWindow) return false;
    return kMagicTableSize > 0;
}
static_assert(table_static_ok(), "kMagicTable must be a constant expression with all rows inside the window");

} // namespace

BOOST_AUTO_TEST_CASE(magic_table_not_empty_and_names_unique)
{
    BOOST_REQUIRE_GT(kMagicTableSize, 0u);
    std::set<std::string> names;
    for (const auto& r : kMagicTable) {
        BOOST_CHECK_MESSAGE(r.name && *r.name, "row with empty name");
        BOOST_CHECK_MESSAGE(names.insert(r.name).second, "duplicate name " << r.name);
        BOOST_CHECK_MESSAGE(r.length > 0 && r.length <= entropy::kMagicMaxPatternLength, r.name << ": bad length");
        BOOST_CHECK_MESSAGE(r.offset + r.length <= kMagicWindow, r.name << ": outside the 64-byte window");
        BOOST_CHECK_MESSAGE(static_cast<int>(r.category) <= static_cast<int>(FormatCategory::EncryptedContainer),
                            r.name << ": invalid category");
    }
}

BOOST_AUTO_TEST_CASE(magic_table_covers_required_formats)
{
    for (const char* n : {"gzip", "zip", "xz", "bzip2", "zstd", "7z", "png", "jpeg", "pdf", "elf", "pe",
                          "mach-o-32-le", "mach-o-64-le", "mach-o-32-be", "mach-o-64-be", "mach-o-fat", "sqlite"}) {
        BOOST_CHECK_MESSAGE(find_row(n) != nullptr, "missing required format " << n);
    }
}

BOOST_AUTO_TEST_CASE(magic_table_covers_encrypted_container_signatures)
{
    for (const char* n : {"openpgp", "openpgp-armored", "luks", "openssl-salted"}) {
        const MagicSignature* r = find_row(n);
        BOOST_REQUIRE_MESSAGE(r != nullptr, "missing " << n);
        BOOST_CHECK(r->category == FormatCategory::EncryptedContainer);
    }
}

BOOST_AUTO_TEST_CASE(magic_table_signatures_have_four_effective_bytes)
{
    // Ruling: >= 4 matched bytes. PE is the documented exception: 2 pattern bytes + the PeHeader check.
    for (const auto& r : kMagicTable) {
        if (r.check == SignatureCheck::PeHeader) continue;
        BOOST_CHECK_MESSAGE(r.length >= 4, r.name << " matches fewer than 4 bytes");
    }
}

BOOST_AUTO_TEST_CASE(magic_every_signature_detected_from_fixture)
{
    for (const auto& r : kMagicTable) {
        const Bytes head = make_head(r);
        const auto m = entropy::detect(head.data(), head.size());
        BOOST_REQUIRE_MESSAGE(m.has_value(), r.name << ": not detected");
        BOOST_CHECK_MESSAGE(m->name == r.name, r.name << ": detected as " << std::string(m->name));
        BOOST_CHECK_MESSAGE(m->category == r.category, r.name << ": wrong category");
    }
}

BOOST_AUTO_TEST_CASE(magic_every_signature_detected_with_random_tail)
{
    std::mt19937 rng(kSeed);
    BOOST_TEST_CONTEXT("seed " << kSeed)
    for (const auto& r : kMagicTable) {
        for (int rep = 0; rep < 50; ++rep) {
            const Bytes head = make_head(r, &rng);
            const auto m = entropy::detect(head.data(), head.size());
            BOOST_REQUIRE_MESSAGE(m.has_value() && m->name == r.name, r.name << ": tail-sensitive match, rep " << rep);
        }
    }
}

BOOST_AUTO_TEST_CASE(magic_detect_reports_name_and_category)
{
    const struct { const char* row; const char* name; FormatCategory cat; } expect[] = {
        {"gzip", "gzip", FormatCategory::Compressed}, {"png", "png", FormatCategory::Image},
        {"elf", "elf", FormatCategory::Executable},   {"pdf", "pdf", FormatCategory::Document},
        {"sqlite", "sqlite", FormatCategory::Database}, {"zip", "zip", FormatCategory::Archive}};
    for (const auto& e : expect) {
        const Bytes head = make_head(*find_row(e.row));
        const auto m = entropy::detect(head.data(), head.size());
        BOOST_REQUIRE(m.has_value());
        BOOST_CHECK(m->name == e.name);
        BOOST_CHECK(m->category == e.cat);
    }
    const std::uint8_t gz[] = {0x1F, 0x8B, 0x08};
    BOOST_CHECK_MESSAGE(!entropy::detect(gz, sizeof gz), "3-byte gzip prefix is below the 4-byte rule");
    const std::uint8_t gz4[] = {0x1F, 0x8B, 0x08, 0x08, 0, 0};
    BOOST_REQUIRE(entropy::detect(gz4, sizeof gz4).has_value());
    BOOST_CHECK(entropy::detect(gz4, sizeof gz4)->name == "gzip");
}

BOOST_AUTO_TEST_CASE(magic_real_headers_detected)
{
    const struct { const char* file; const char* name; } expect[] = {
        {"elf.bin", "elf"},   {"pe.bin", "pe"},   {"png.bin", "png"},       {"jpeg.bin", "jpeg"},
        {"pdf.bin", "pdf"},   {"gzip.bin", "gzip"}, {"sqlite.bin", "sqlite"}};
    for (const auto& e : expect) {
        const Bytes head = read_file(e.file);
        BOOST_REQUIRE_MESSAGE(!head.empty() && head.size() <= kMagicWindow, e.file << ": missing or > 64 bytes");
        const auto m = entropy::detect(head.data(), head.size());
        BOOST_REQUIRE_MESSAGE(m.has_value(), e.file << ": not detected");
        BOOST_CHECK_MESSAGE(m->name == e.name, e.file << ": detected as " << std::string(m->name));
    }
}

BOOST_AUTO_TEST_CASE(magic_nonzero_offset_signature)
{
    // tar `ustar` at 257 is outside the 64-byte window: it is not in the table and cannot match.
    Bytes big(4096, 0);
    std::memcpy(big.data() + 257, "ustar", 5);
    BOOST_CHECK(!entropy::detect(big.data(), big.size()));

    const MagicSignature* mp4 = find_row("mp4");
    BOOST_REQUIRE(mp4 != nullptr);
    BOOST_CHECK_EQUAL(static_cast<int>(mp4->offset), 4);
    Bytes head(kMagicWindow, 0);
    std::memcpy(head.data() + 4, "ftyp", 4);
    auto m = entropy::detect(head.data(), head.size());
    BOOST_REQUIRE(m.has_value());
    BOOST_CHECK(m->name == "mp4");

    for (std::size_t at : {std::size_t{0}, std::size_t{3}, std::size_t{5}}) {
        Bytes other(kMagicWindow, 0);
        std::memcpy(other.data() + at, "ftyp", 4);
        BOOST_CHECK_MESSAGE(!entropy::detect(other.data(), other.size()), "ftyp at " << at << " must not match");
    }
}

BOOST_AUTO_TEST_CASE(magic_random_head_matches_nothing_10000_trials)
{
    std::mt19937 rng(kSeed);
    std::size_t hits = 0;
    Bytes head(kMagicWindow);
    for (int t = 0; t < 10000; ++t) {
        for (auto& b : head) b = random_byte(rng);
        const auto m = entropy::detect(head.data(), head.size());
        if (m) {
            ++hits;
            BOOST_ERROR("seed " << kSeed << " trial " << t << ": random head matched " << std::string(m->name));
        }
    }
    BOOST_CHECK_EQUAL(hits, 0u);
}

BOOST_AUTO_TEST_CASE(magic_empty_input_matches_nothing)
{
    const std::uint8_t b = 0x7F;
    BOOST_CHECK(!entropy::detect(&b, 0));
    BOOST_CHECK(!entropy::detect(nullptr, 0));
}

BOOST_AUTO_TEST_CASE(magic_short_input_truncated_pattern)
{
    // Exact-size heap buffers so ASan flags any read past n.
    const std::uint8_t png[] = {0x89, 'P'};
    BOOST_CHECK(!entropy::detect(std::vector<std::uint8_t>(png, png + 2).data(), 2));
    for (const auto& r : kMagicTable) {
        const Bytes full = make_head(r);
        const std::size_t end = r.offset + r.length;
        for (std::size_t n : {std::size_t{1}, end - 1}) {
            Bytes cut(full.begin(), full.begin() + static_cast<std::ptrdiff_t>(n));
            const auto m = entropy::detect(cut.data(), cut.size());
            BOOST_CHECK_MESSAGE(!m || m->name != r.name, r.name << ": matched with truncated head n=" << n);
        }
    }
    // gzip needs 4 bytes (3 fixed + flags)
    const Bytes gz3 = {0x1F, 0x8B, 0x08};
    BOOST_CHECK(!entropy::detect(gz3.data(), gz3.size()));
}

BOOST_AUTO_TEST_CASE(magic_input_longer_than_64_ignores_tail)
{
    Bytes big(4096, 0);
    std::memcpy(big.data() + 100, "\x7F" "ELF", 4);
    BOOST_CHECK(!entropy::detect(big.data(), big.size()));
    std::memcpy(big.data(), "\x7F" "ELF", 4);
    const auto m = entropy::detect(big.data(), big.size());
    BOOST_REQUIRE(m.has_value());
    BOOST_CHECK(m->name == "elf");
}

BOOST_AUTO_TEST_CASE(magic_null_with_nonzero_size_throws)
{
    BOOST_CHECK_THROW(entropy::detect(nullptr, 1), std::invalid_argument);
    BOOST_CHECK_THROW(entropy::detect(nullptr, 4096), std::invalid_argument);
}

BOOST_AUTO_TEST_CASE(magic_first_match_wins_deterministically)
{
    // zip vs docx/jar both start with PK\3\4: the built-in table reports "zip" (docx/jar not listed);
    // table order is the tie-break.
    const MagicSignature a{"first", FormatCategory::Archive, 0, 4, {'P', 'K', 0x03, 0x04}};
    const MagicSignature b{"second", FormatCategory::Document, 0, 4, {'P', 'K', 0x03, 0x04}};
    const MagicSignature ab[] = {a, b};
    const MagicSignature ba[] = {b, a};
    const std::uint8_t head[] = {'P', 'K', 3, 4, 0, 0};
    for (int i = 0; i < 3; ++i) {
        BOOST_CHECK(entropy::detect(head, sizeof head, ab, 2)->name == "first");
        BOOST_CHECK(entropy::detect(head, sizeof head, ba, 2)->name == "second");
    }
    BOOST_CHECK(entropy::detect(head, sizeof head)->name == "zip");
}

BOOST_AUTO_TEST_CASE(magic_partial_signature_not_a_match)
{
    // gzip is encoded as 1F 8B 08 + flags byte with reserved bits 5..7 clear.
    for (const Bytes& h : {Bytes{0x1F, 0x8B, 0x07, 0x00}, Bytes{0x1F, 0x8B, 0x08, 0xE0}, Bytes{0x1F, 0x8B},
                           Bytes{0x1F, 0x8B, 0x07}}) {
        BOOST_CHECK(!entropy::detect(h.data(), h.size()));
    }
    for (std::uint8_t flags : {std::uint8_t{0x00}, std::uint8_t{0x08}, std::uint8_t{0x1F}}) {
        const Bytes h = {0x1F, 0x8B, 0x08, flags};
        BOOST_CHECK(entropy::detect(h.data(), h.size()).has_value());
    }
    // PNG with last byte wrong
    Bytes png = make_head(*find_row("png"));
    png[7] ^= 0xFF;
    BOOST_CHECK(!entropy::detect(png.data(), png.size()));
}

BOOST_AUTO_TEST_CASE(magic_pe_header_verification)
{
    auto pe_head = [](std::uint32_t lfanew) {
        Bytes h(kMagicWindow, 0);
        h[0] = 'M'; h[1] = 'Z';
        for (int i = 0; i < 4; ++i) h[60 + i] = static_cast<std::uint8_t>(lfanew >> (8 * i));
        return h;
    };
    auto is_pe = [](const Bytes& h, std::size_t n) {
        const auto m = entropy::detect(h.data(), n);
        return m && m->name == "pe";
    };
    BOOST_CHECK(is_pe(pe_head(0xF8), 64));           // beyond window, plausible
    BOOST_CHECK(!is_pe(pe_head(0x7FFFFFFF), 64));    // beyond window, implausible
    BOOST_CHECK(!is_pe(pe_head(0xFFFFFFFC), 64));    // lfanew + 4 wraps in 32 bits: still rejected
    BOOST_CHECK(!is_pe(pe_head(0), 64));             // in window, no PE\0\0 there
    Bytes in = pe_head(0x20);
    BOOST_CHECK(!is_pe(in, 64));                     // in window, wrong bytes
    std::memcpy(in.data() + 0x20, "PE", 2);
    BOOST_CHECK(is_pe(in, 64));                      // in window, verified
    in[0x22] = 1;
    BOOST_CHECK(!is_pe(in, 64));
    BOOST_CHECK(!is_pe(pe_head(0xF8), 63));          // e_lfanew not available: documented no-match
    const std::uint8_t mz[] = {'M', 'Z', 0x90, 0x00};
    BOOST_CHECK(!entropy::detect(mz, sizeof mz));
}

BOOST_AUTO_TEST_CASE(magic_detect_is_constexpr_table_no_allocation)
{
    std::vector<Bytes> heads;
    for (const auto& r : kMagicTable) heads.push_back(make_head(r));
    heads.emplace_back(kMagicWindow, 0xAA);
    const auto before = entropy_test_new_calls();
    std::size_t found = 0;
    for (int i = 0; i < 10000; ++i) {
        const Bytes& h = heads[static_cast<std::size_t>(i) % heads.size()];
        if (entropy::detect(h.data(), h.size())) ++found;
    }
    const auto after = entropy_test_new_calls();
    BOOST_CHECK_EQUAL(after - before, 0ull);
    BOOST_CHECK_GT(found, 0u);
}

BOOST_AUTO_TEST_CASE(magic_detect_thread_safe_concurrent)
{
    std::vector<Bytes> heads;
    std::mt19937 rng(kSeed);
    for (const auto& r : kMagicTable) heads.push_back(make_head(r, &rng));
    for (int i = 0; i < 8; ++i) {
        Bytes h(kMagicWindow);
        for (auto& b : h) b = random_byte(rng);
        heads.push_back(h);
    }
    std::vector<std::string> expected;
    for (const auto& h : heads) {
        const auto m = entropy::detect(h.data(), h.size());
        expected.push_back(m ? std::string(m->name) : std::string());
    }
    constexpr int kThreads = 4, kCalls = 1000;
    std::array<int, kThreads> mismatches{};
    std::vector<std::thread> pool;
    for (int t = 0; t < kThreads; ++t) {
        pool.emplace_back([&, t] {
            for (int i = 0; i < kCalls; ++i) {
                const std::size_t k = static_cast<std::size_t>(t * 7 + i) % heads.size();
                const auto m = entropy::detect(heads[k].data(), heads[k].size());
                if ((m ? std::string(m->name) : std::string()) != expected[k]) ++mismatches[static_cast<std::size_t>(t)];
            }
        });
    }
    for (auto& th : pool) th.join();
    for (int t = 0; t < kThreads; ++t) BOOST_CHECK_EQUAL(mismatches[static_cast<std::size_t>(t)], 0);
}

BOOST_AUTO_TEST_CASE(magic_encrypted_container_not_reported_as_compressed)
{
    for (const char* n : {"openssl-salted", "luks", "openpgp", "openpgp-armored"}) {
        const Bytes head = make_head(*find_row(n));
        const auto m = entropy::detect(head.data(), head.size());
        BOOST_REQUIRE_MESSAGE(m.has_value(), n);
        BOOST_CHECK(m->category == FormatCategory::EncryptedContainer);
        BOOST_CHECK(m->category != FormatCategory::Compressed);
    }
}

BOOST_AUTO_TEST_CASE(magic_name_strings_are_stable)
{
    std::set<std::string> seen;
    for (auto c : {FormatCategory::Compressed, FormatCategory::Executable, FormatCategory::Image,
                   FormatCategory::Document, FormatCategory::Database, FormatCategory::Archive,
                   FormatCategory::EncryptedContainer}) {
        const std::string s = entropy::to_string(c);
        BOOST_CHECK(!s.empty());
        BOOST_CHECK_MESSAGE(seen.insert(s).second, "duplicate label " << s);
    }
    BOOST_CHECK_EQUAL(std::string(entropy::to_string(FormatCategory::EncryptedContainer)), "encrypted-container");
    BOOST_CHECK_EQUAL(std::string(entropy::to_string(FormatCategory::Compressed)), "compressed");
}

BOOST_AUTO_TEST_CASE(magic_table_additions_are_one_line)
{
    // A test-local row via the public row type, searched with the same detect() (table overload).
    const MagicSignature extra[] = {{"mine", FormatCategory::Image, 2, 4, {1, 2, 3, 4}}};
    const std::uint8_t head[] = {0, 0, 1, 2, 3, 4, 0};
    const auto m = entropy::detect(head, sizeof head, extra, 1);
    BOOST_REQUIRE(m.has_value());
    BOOST_CHECK(m->name == "mine");
    BOOST_CHECK(m->category == FormatCategory::Image);
    BOOST_CHECK(!entropy::detect(head, 5, extra, 1)); // truncated
    BOOST_CHECK(!entropy::detect(head, sizeof head, extra, 0));
}
