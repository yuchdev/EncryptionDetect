// Story 05.2: JSON and CSV output (json / jsonl / csv renderers, JsonWriter, docs/output_schema.md).
//
// Test classification:
//  - json_emit_*: unit tests of JsonWriter / JsonReportRenderer::quote/number (report_json.h), no I/O. A
//    test-local strict JSON parser (RFC 8259, UTF-8 checked) is the oracle. On failure first check
//    JsonReportRenderer::quote()/number() and JsonWriter comma handling.
//  - schema_*: unit tests of row_to_json()/row_to_csv() (batch_format.h) against docs/output_schema.md; the doc
//    tables and examples are parsed, so code and doc cannot drift. On failure first check kRowJsonKeys /
//    kCsvColumns and the doc tables, then row_to_json().
//  - format_*: unit tests of the BatchRenderer implementations (batch_render.h) with synthetic rows and
//    in-process run_batch (flush/cancel seams), plus process-level tests of the built entropy_calculator
//    (ENTROPY_CALCULATOR_EXE, stdout and stderr captured apart). A test-local RFC 4180 reader checks csv.
//    On failure first check the renderer's begin/write/end, then run_file_sources() in main.cpp.
//  - blocks_*: process-level tests of `--blocks` with json/jsonl/csv/text (regions nested in the row);
//    oracle is the library (block_entropy + summarise + classify_regions) run in-process.
//  - stdout_* / no_secret_*: process-level tests that stdout carries only data.
//  - python_*: process-level round trips through python3's json/csv modules; each skips (logged) when python3
//    is absent. ctest label `python`; run the python-free tests with `ctest -LE python`.
//  - Fixtures are built at run time under ENTROPY_TEST_BINARY_DIR/output_fixtures (RAII, never committed).
//    All randomised data uses the fixed seed kSeed (printed in failure messages).
//  - CLI/python tests are POSIX only (popen, file names with newlines and invalid UTF-8); on Windows only the
//    unit tests are registered.

#include <boost/test/unit_test.hpp>

#include <entropy_calculator/batch_format.h>
#include <entropy_calculator/batch_render.h>
#include <entropy_calculator/batch_scan.h>
#include <entropy_calculator/batch_walker.h>
#include <entropy_calculator/block_table.h>
#include <entropy_calculator/report.h>
#include <entropy_calculator/report_json.h>
#include <entropy_calculator/report_renderer.h>
#include <entropy_calculator/report_text.h>

#include <entropy/block_entropy.h>
#include <entropy/region_summary.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <locale>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace entropy;

namespace {

constexpr std::uint32_t kSeed = 20261112u;
using Bytes = std::vector<std::uint8_t>;
using Strings = std::vector<std::string>;

// ---------------------------------------------------------------------------------------------
// Test-local strict JSON parser (the oracle) and RFC 4180 reader
// ---------------------------------------------------------------------------------------------

struct JV {
    enum Kind { Null, Bool, Num, Str, Arr, Obj } kind = Null;
    bool b = false;
    std::string s; ///< string value, or the raw text of a number
    std::vector<JV> a;
    std::vector<std::pair<std::string, JV>> o;

    const JV* get(const std::string& key) const
    {
        for (const auto& kv : o) {
            if (kv.first == key) return &kv.second;
        }
        return nullptr;
    }
    Strings keys() const
    {
        Strings k;
        for (const auto& kv : o) k.push_back(kv.first);
        return k;
    }
    double num() const { return std::strtod(s.c_str(), nullptr); }
    bool is_null() const { return kind == Null; }
};

class JsonParser {
public:
    explicit JsonParser(const std::string& text) : t_(text) {}
    bool parse(JV& out)
    {
        skip_ws();
        if (!value(out, 0)) return false;
        skip_ws();
        return i_ == t_.size();
    }

private:
    const std::string& t_;
    std::size_t i_ = 0;

    void skip_ws()
    {
        while (i_ < t_.size() && (t_[i_] == ' ' || t_[i_] == '\t' || t_[i_] == '\n' || t_[i_] == '\r')) ++i_;
    }
    bool lit(const char* w)
    {
        const std::size_t n = std::strlen(w);
        if (t_.compare(i_, n, w) != 0) return false;
        i_ += n;
        return true;
    }
    static void put_utf8(std::string& out, std::uint32_t cp)
    {
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    bool hex4(std::uint32_t& v)
    {
        if (i_ + 4 > t_.size()) return false;
        v = 0;
        for (int k = 0; k < 4; ++k) {
            const char c = t_[i_++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<std::uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<std::uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<std::uint32_t>(c - 'A' + 10);
            else return false;
        }
        return true;
    }
    bool string(std::string& out)
    {
        if (i_ >= t_.size() || t_[i_] != '"') return false;
        ++i_;
        out.clear();
        while (i_ < t_.size()) {
            const auto c = static_cast<unsigned char>(t_[i_]);
            if (c == '"') {
                ++i_;
                return true;
            }
            if (c < 0x20) return false;
            if (c == '\\') {
                if (++i_ >= t_.size()) return false;
                const char e = t_[i_++];
                switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    std::uint32_t cp = 0;
                    if (!hex4(cp)) return false;
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        std::uint32_t lo = 0;
                        if (t_.compare(i_, 2, "\\u") != 0) return false;
                        i_ += 2;
                        if (!hex4(lo) || lo < 0xDC00 || lo > 0xDFFF) return false;
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                        return false; // lone low surrogate
                    }
                    put_utf8(out, cp);
                    break;
                }
                default: return false;
                }
                continue;
            }
            if (c < 0x80) {
                out.push_back(static_cast<char>(c));
                ++i_;
                continue;
            }
            const std::size_t len = report_detail::utf8_sequence_length(
                reinterpret_cast<const unsigned char*>(t_.data()) + i_, t_.size() - i_);
            if (len == 0) return false; // invalid UTF-8 inside a JSON string
            out.append(t_, i_, len);
            i_ += len;
        }
        return false;
    }
    bool number(std::string& out)
    {
        const std::size_t start = i_;
        if (i_ < t_.size() && t_[i_] == '-') ++i_;
        if (i_ >= t_.size()) return false;
        if (t_[i_] == '0') {
            ++i_;
        } else if (t_[i_] >= '1' && t_[i_] <= '9') {
            while (i_ < t_.size() && std::isdigit(static_cast<unsigned char>(t_[i_]))) ++i_;
        } else {
            return false;
        }
        if (i_ < t_.size() && t_[i_] == '.') {
            ++i_;
            if (i_ >= t_.size() || !std::isdigit(static_cast<unsigned char>(t_[i_]))) return false;
            while (i_ < t_.size() && std::isdigit(static_cast<unsigned char>(t_[i_]))) ++i_;
        }
        if (i_ < t_.size() && (t_[i_] == 'e' || t_[i_] == 'E')) {
            ++i_;
            if (i_ < t_.size() && (t_[i_] == '+' || t_[i_] == '-')) ++i_;
            if (i_ >= t_.size() || !std::isdigit(static_cast<unsigned char>(t_[i_]))) return false;
            while (i_ < t_.size() && std::isdigit(static_cast<unsigned char>(t_[i_]))) ++i_;
        }
        out = t_.substr(start, i_ - start);
        return true;
    }
    bool value(JV& v, int depth)
    {
        if (depth > 64 || i_ >= t_.size()) return false;
        const char c = t_[i_];
        if (c == '{') {
            ++i_;
            v.kind = JV::Obj;
            skip_ws();
            if (i_ < t_.size() && t_[i_] == '}') {
                ++i_;
                return true;
            }
            while (true) {
                skip_ws();
                std::string k;
                if (!string(k)) return false;
                skip_ws();
                if (i_ >= t_.size() || t_[i_++] != ':') return false;
                skip_ws();
                JV child;
                if (!value(child, depth + 1)) return false;
                v.o.emplace_back(std::move(k), std::move(child));
                skip_ws();
                if (i_ >= t_.size()) return false;
                if (t_[i_] == ',') {
                    ++i_;
                    continue;
                }
                if (t_[i_] == '}') {
                    ++i_;
                    return true;
                }
                return false;
            }
        }
        if (c == '[') {
            ++i_;
            v.kind = JV::Arr;
            skip_ws();
            if (i_ < t_.size() && t_[i_] == ']') {
                ++i_;
                return true;
            }
            while (true) {
                skip_ws();
                JV child;
                if (!value(child, depth + 1)) return false;
                v.a.push_back(std::move(child));
                skip_ws();
                if (i_ >= t_.size()) return false;
                if (t_[i_] == ',') {
                    ++i_;
                    continue;
                }
                if (t_[i_] == ']') {
                    ++i_;
                    return true;
                }
                return false;
            }
        }
        if (c == '"') {
            v.kind = JV::Str;
            return string(v.s);
        }
        if (c == 't') {
            v.kind = JV::Bool;
            v.b = true;
            return lit("true");
        }
        if (c == 'f') {
            v.kind = JV::Bool;
            return lit("false");
        }
        if (c == 'n') {
            v.kind = JV::Null;
            return lit("null");
        }
        v.kind = JV::Num;
        return number(v.s);
    }
};

bool parse_json(const std::string& text, JV& out)
{
    out = JV();
    return JsonParser(text).parse(out);
}

JV must_parse(const std::string& text)
{
    JV v;
    BOOST_REQUIRE_MESSAGE(parse_json(text, v), "not valid JSON:\n" << text);
    return v;
}

/// RFC 4180 reader: CRLF records (every record, the last included, must end in CRLF), quoted fields with
/// doubled quotes, no bare quote in an unquoted field, no bare CR/LF outside quotes. Returns false on any
/// violation.
bool read_csv(const std::string& t, std::vector<Strings>& records)
{
    records.clear();
    std::size_t i = 0;
    while (i < t.size()) {
        Strings rec;
        while (true) {
            std::string f;
            if (i < t.size() && t[i] == '"') {
                ++i;
                bool closed = false;
                while (i < t.size()) {
                    if (t[i] == '"') {
                        if (i + 1 < t.size() && t[i + 1] == '"') {
                            f.push_back('"');
                            i += 2;
                            continue;
                        }
                        ++i;
                        closed = true;
                        break;
                    }
                    f.push_back(t[i++]);
                }
                if (!closed) return false;
                if (i < t.size() && t[i] != ',' && t[i] != '\r') return false;
            } else {
                while (i < t.size() && t[i] != ',' && t[i] != '\r' && t[i] != '\n') {
                    if (t[i] == '"') return false;
                    f.push_back(t[i++]);
                }
                if (i < t.size() && t[i] == '\n') return false; // bare LF
            }
            rec.push_back(std::move(f));
            if (i >= t.size()) return false; // no CRLF at the end
            if (t[i] == ',') {
                ++i;
                continue;
            }
            if (t.compare(i, 2, "\r\n") != 0) return false;
            i += 2;
            break;
        }
        records.push_back(std::move(rec));
    }
    return true;
}

std::vector<Strings> must_read_csv(const std::string& t)
{
    std::vector<Strings> r;
    BOOST_REQUIRE_MESSAGE(read_csv(t, r), "not valid RFC 4180 CSV:\n" << t);
    return r;
}

Strings split_lines(const std::string& s)
{
    Strings v;
    std::size_t p = 0;
    while (p < s.size()) {
        const std::size_t e = s.find('\n', p);
        if (e == std::string::npos) {
            v.push_back(s.substr(p));
            break;
        }
        v.push_back(s.substr(p, e - p));
        p = e + 1;
    }
    return v;
}

bool contains(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

std::string base64_decode(const std::string& in)
{
    std::string out;
    std::uint32_t acc = 0;
    int bits = 0;
    for (const char c : in) {
        int v;
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '+') v = 62;
        else if (c == '/') v = 63;
        else continue; // '='
        acc = (acc << 6) | static_cast<std::uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((acc >> bits) & 0xFF));
        }
    }
    return out;
}

std::string slurp(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

Bytes random_bytes(std::size_t n, std::uint32_t seed = kSeed)
{
    std::mt19937 gen(seed);
    Bytes v(n);
    for (auto& b : v) b = static_cast<std::uint8_t>(gen() & 0xFFu);
    return v;
}

// ---------------------------------------------------------------------------------------------
// Row fixtures
// ---------------------------------------------------------------------------------------------

Report sample_report()
{
    Report r;
    r.source_kind = ReportSourceKind::File;
    r.source = "sample.bin";
    r.size_bytes = 4096;
    r.entropy = 7.5;
    r.chi_square = 255.25;
    r.chi_square_p_value = 0.5;
    r.mean = 127.5;
    r.serial_correlation = 0.015625;
    r.format = ReportFormatInfo{"gzip", "compressed"};
    r.data_class = DataClass::Compressed;
    r.confidence = 0.875;
    r.evidence = {"first reason", "second reason"};
    r.min_compressed_size = 3900;
    return r;
}

BatchRow ok_row(std::size_t seq = 0, const std::string& path = "sample.bin")
{
    BatchRow row;
    row.seq = seq;
    row.path = path;
    row.status = RowStatus::Ok;
    row.report = sample_report();
    row.report->source = path;
    return row;
}

BatchRow error_row(std::size_t seq = 1, const std::string& path = "gone.bin")
{
    BatchRow row;
    row.seq = seq;
    row.path = path;
    row.status = RowStatus::Error;
    row.reason = row_reason::kNotFound;
    row.error = "cannot read file: " + path + " (No such file or directory)";
    return row;
}

BatchRow skipped_row(std::size_t seq = 2, const std::string& path = "huge.bin")
{
    BatchRow row;
    row.seq = seq;
    row.path = path;
    row.status = RowStatus::Skipped;
    row.reason = row_reason::kExceedsMaxSize;
    row.size_bytes = 123456;
    return row;
}

/// Render rows through a batch renderer into a string (begin, every row, end).
std::string render_rows(ReportFormat f, const std::vector<BatchRow>& rows, bool cancelled = false)
{
    std::ostringstream out, err;
    const auto r = make_batch_renderer(f, out, err, rows.size() > 1);
    r->begin();
    for (const BatchRow& row : rows) r->write(row);
    r->end(cancelled);
    return out.str();
}

// ---------------------------------------------------------------------------------------------
// Documentation parsing (docs/output_schema.md)
// ---------------------------------------------------------------------------------------------

fs::path schema_doc_path() { return fs::path(ENTROPY_TEST_SOURCE_DIR).parent_path() / "docs" / "output_schema.md"; }

struct DocField {
    std::string name, presence;
};

/// Rows `| `name` | type | presence | ... |` between the two markers; `presence_col` is the 0-based cell index
/// of the presence column (-1: none).
std::vector<DocField> doc_table(const std::string& doc, const std::string& begin, const std::string& end, int presence_col)
{
    std::vector<DocField> out;
    const std::size_t b = doc.find(begin), e = doc.find(end);
    if (b == std::string::npos || e == std::string::npos || e < b) return out;
    for (const std::string& line : split_lines(doc.substr(b, e - b))) {
        if (line.compare(0, 3, "| `") != 0) continue;
        Strings cells;
        std::size_t p = 1;
        while (p < line.size()) {
            const std::size_t q = line.find('|', p);
            if (q == std::string::npos) break;
            std::string c = line.substr(p, q - p);
            const std::size_t a = c.find_first_not_of(' ');
            const std::size_t z = c.find_last_not_of(' ');
            cells.push_back(a == std::string::npos ? "" : c.substr(a, z - a + 1));
            p = q + 1;
        }
        if (cells.empty()) continue;
        DocField f;
        f.name = cells[0].substr(1, cells[0].size() - 2); // strip backticks
        if (presence_col >= 0 && static_cast<std::size_t>(presence_col) < cells.size()) f.presence = cells[static_cast<std::size_t>(presence_col)];
        out.push_back(f);
    }
    return out;
}

Strings doc_always_fields(const std::string& doc)
{
    Strings v;
    for (const auto& f : doc_table(doc, "<!-- field-table:begin -->", "<!-- field-table:end -->", 2)) {
        if (f.presence == "always") v.push_back(f.name);
    }
    return v;
}

/// Contents of the fenced code blocks of a given language (e.g. "json") that appear after `after`.
Strings doc_code_blocks(const std::string& doc, const std::string& lang, const std::string& after)
{
    Strings blocks;
    std::size_t p = doc.find(after);
    if (p == std::string::npos) return blocks;
    const std::string open = "```" + lang + "\n";
    while ((p = doc.find(open, p)) != std::string::npos) {
        p += open.size();
        const std::size_t e = doc.find("```", p);
        if (e == std::string::npos) break;
        blocks.push_back(doc.substr(p, e - p));
        p = e + 3;
    }
    return blocks;
}

// ---------------------------------------------------------------------------------------------
// Process helpers and fixture directory (POSIX only)
// ---------------------------------------------------------------------------------------------

#if !defined(_WIN32)

std::string q(const std::string& s) { return "'" + s + "'"; }

class Dir {
public:
    Dir()
    {
        static int counter = 0;
        root_ = fs::path(ENTROPY_TEST_BINARY_DIR) / "output_fixtures" /
                ("d" + std::to_string(++counter) + "_" + std::to_string(static_cast<long>(::getpid())));
        std::error_code ec;
        fs::remove_all(root_, ec);
        fs::create_directories(root_);
    }
    ~Dir()
    {
        std::error_code ec;
        fs::remove_all(root_, ec);
    }
    Dir(const Dir&) = delete;
    Dir& operator=(const Dir&) = delete;

    std::string str() const { return root_.string(); }
    std::string path(const std::string& name) const { return (root_ / name).string(); }
    void file(const std::string& name, const Bytes& data) const
    {
        std::ofstream out(root_ / name, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    }
    void text(const std::string& name, const std::string& s) const { file(name, Bytes(s.begin(), s.end())); }

private:
    fs::path root_;
};

struct CliResult {
    int exit_code = -1;
    std::string out, err;
    std::string all() const { return "exit " + std::to_string(exit_code) + "\nstdout:\n" + out + "\nstderr:\n" + err; }
};

/// Run the CLI (`args` already shell-quoted); stdin from `stdin_data`; stdout/stderr captured apart.
CliResult run_cli(const std::string& args, const std::string& stdin_data = std::string(), const std::string& cwd = std::string())
{
    static int counter = 0;
    const fs::path base = fs::path(ENTROPY_TEST_BINARY_DIR) / "output_fixtures";
    fs::create_directories(base);
    const std::string id = std::to_string(++counter) + "_" + std::to_string(static_cast<long>(::getpid()));
    const fs::path err_path = base / ("stderr_" + id + ".txt");
    const fs::path in_path = base / ("stdin_" + id + ".txt");
    {
        std::ofstream in(in_path, std::ios::binary | std::ios::trunc);
        in.write(stdin_data.data(), static_cast<std::streamsize>(stdin_data.size()));
    }
    std::string cmd;
    if (!cwd.empty()) cmd += "cd " + q(cwd) + " && ";
    cmd += "timeout 30 " + q(ENTROPY_CALCULATOR_EXE) + " " + args + " < " + q(in_path.string()) + " 2> " + q(err_path.string());
    CliResult r;
    FILE* pipe = popen(cmd.c_str(), "r");
    BOOST_REQUIRE_MESSAGE(pipe != nullptr, "cannot start: " << cmd);
    char buf[4096];
    std::size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, pipe)) > 0) r.out.append(buf, n);
    const int status = pclose(pipe);
    r.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    r.err = slurp(err_path);
    std::error_code ec;
    fs::remove(err_path, ec);
    fs::remove(in_path, ec);
    return r;
}

bool have_python()
{
    static const bool ok = std::system("python3 -c 'import json, csv' >/dev/null 2>&1") == 0;
    return ok;
}

/// Run a python3 one-liner (no single quotes inside) with `file` as argv[1]; returns stdout.
std::string run_python(const std::string& script, const std::string& file)
{
    const std::string cmd = "python3 -c " + q(script) + " " + q(file) + " 2>&1";
    FILE* pipe = popen(cmd.c_str(), "r");
    BOOST_REQUIRE_MESSAGE(pipe != nullptr, "cannot start python3");
    std::string out;
    char buf[4096];
    std::size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, pipe)) > 0) out.append(buf, n);
    pclose(pipe);
    return out;
}

/// A directory with `count` small seeded random files a0.bin, a1.bin, ...
void fill(const Dir& d, int count)
{
    for (int i = 0; i < count; ++i) d.file("a" + std::to_string(i) + ".bin", random_bytes(2048, kSeed + static_cast<std::uint32_t>(i)));
}

const std::string kFmtJson = "--format json", kFmtJsonl = "--format jsonl", kFmtCsv = "--format csv";

#endif // !_WIN32

bool is_hex_digits_dot_e(const std::string& s)
{
    return !s.empty() && s.find_first_not_of("0123456789.eE+-") == std::string::npos;
}

} // namespace

// =============================================================================================
// JSON emitter
// =============================================================================================

BOOST_AUTO_TEST_CASE(json_emit_primitives)
{
    JsonWriter w;
    w.begin_array()
        .null()
        .boolean(true)
        .boolean(false)
        .integer(std::numeric_limits<std::int64_t>::min())
        .integer(std::numeric_limits<std::int64_t>::max())
        .integer(std::numeric_limits<std::uint64_t>::max())
        .integer(std::uint64_t{0})
        .string("")
        .string("plain")
        .end_array();
    BOOST_CHECK_EQUAL(w.str(),
                      "[null,true,false,-9223372036854775808,9223372036854775807,18446744073709551615,0,\"\",\"plain\"]");
    BOOST_CHECK(w.balanced());
    const JV v = must_parse(w.str());
    BOOST_REQUIRE_EQUAL(v.a.size(), 9u);
    BOOST_CHECK(v.a[0].is_null());
    BOOST_CHECK(v.a[1].b && !v.a[2].b);
    BOOST_CHECK_EQUAL(v.a[3].s, "-9223372036854775808");
    BOOST_CHECK_EQUAL(v.a[5].s, "18446744073709551615");
}

BOOST_AUTO_TEST_CASE(json_emit_double_round_trips)
{
    std::mt19937_64 gen(kSeed);
    std::size_t checked = 0;
    for (int i = 0; i < 10000; ++i) {
        double v;
        if (i % 2 == 0) {
            const std::uint64_t bits = gen();
            std::memcpy(&v, &bits, sizeof v);
        } else {
            v = std::ldexp(static_cast<double>(gen() >> 11), -static_cast<int>(gen() % 80)) * ((gen() & 1u) ? 1.0 : -1.0);
        }
        if (!std::isfinite(v) || v == 0.0) continue;
        const std::string text = JsonWriter().number(v).str();
        const double back = std::strtod(text.c_str(), nullptr);
        std::uint64_t a, b;
        std::memcpy(&a, &v, sizeof a);
        std::memcpy(&b, &back, sizeof b);
        BOOST_CHECK_MESSAGE(a == b, "seed " << kSeed << " i=" << i << " text=" << text);
        ++checked;
    }
    BOOST_CHECK_GT(checked, 9000u);
    // The ruled form (A2) is the 04.6 shortest round-trip text, not %.17g.
    BOOST_CHECK_EQUAL(JsonWriter().number(0.1).str(), "0.1");
    BOOST_CHECK_EQUAL(JsonWriter().number(1234567.5).str(), "1234567.5");
    BOOST_CHECK_EQUAL(JsonWriter().number(1e-7).str(), "1e-07");
}

BOOST_AUTO_TEST_CASE(json_emit_double_non_finite_is_null)
{
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    for (const double v : {nan, inf, -inf}) BOOST_CHECK_EQUAL(JsonWriter().number(v).str(), "null");
    BOOST_CHECK_EQUAL(JsonWriter().number(-0.0).str(), "0");
    BOOST_CHECK_EQUAL(JsonWriter().number(0.0).str(), "0");
    JsonWriter w;
    w.begin_array().number(nan).number(-0.0).number(inf).end_array();
    BOOST_CHECK_EQUAL(w.str(), "[null,0,null]");
    must_parse(w.str());
}

BOOST_AUTO_TEST_CASE(json_emit_string_escapes_required_chars)
{
    BOOST_CHECK_EQUAL(JsonReportRenderer::quote("\"\\"), "\"\\\"\\\\\"");
    BOOST_CHECK_EQUAL(JsonReportRenderer::quote("a/b"), "\"a/b\""); // '/' is not escaped
    for (int c = 0; c < 0x80; ++c) {
        const std::string raw(1, static_cast<char>(c));
        const std::string q = JsonReportRenderer::quote(raw);
        // Everything between the quotes is printable ASCII (control characters and DEL are escaped).
        for (std::size_t i = 1; i + 1 < q.size(); ++i) {
            BOOST_CHECK_MESSAGE(static_cast<unsigned char>(q[i]) >= 0x20 && static_cast<unsigned char>(q[i]) < 0x7F,
                                "byte " << c << " produced a raw control byte");
        }
        const JV v = must_parse(q);
        BOOST_CHECK_MESSAGE(v.s == raw, "byte " << c << " does not round-trip");
    }
    BOOST_CHECK_EQUAL(JsonReportRenderer::quote("\x01"), "\"\\u0001\"");
    BOOST_CHECK_EQUAL(JsonReportRenderer::quote("\x1f"), "\"\\u001f\"");
    BOOST_CHECK_EQUAL(JsonReportRenderer::quote("\n\r\t\b\f"), "\"\\n\\r\\t\\b\\f\"");
    BOOST_CHECK_EQUAL(JsonReportRenderer::quote(std::string("\0", 1)), "\"\\u0000\"");
    BOOST_CHECK_EQUAL(JsonReportRenderer::quote("\x7f"), "\"\\u007f\""); // DEL
}

BOOST_AUTO_TEST_CASE(json_emit_invalid_utf8_name_is_valid_json)
{
    const Strings bad = {"a\x80" "b",          // lone continuation byte
                         "ab\xC3",             // truncated sequence
                         "\xC0\xAF",           // overlong '/'
                         "\xED\xA0\x80",       // UTF-16 surrogate encoded in UTF-8
                         "x\xFF" "y",          // 0xFF
                         "\xF4\x90\x80\x80",   // above U+10FFFF
                         "\xE2\x82"};          // truncated euro sign
    for (const std::string& s : bad) {
        bool valid = true;
        const std::string q = JsonReportRenderer::quote(s, &valid);
        BOOST_CHECK(!valid);
        JV v;
        BOOST_CHECK_MESSAGE(parse_json(q, v), "invalid output for input of " << s.size() << " bytes: " << q);
        BOOST_CHECK_MESSAGE(contains(v.s, "\xEF\xBF\xBD"), "no U+FFFD in the parsed string");
        // Ruled strategy (A2): the row carries the original bytes in path_b64.
        BatchRow row = ok_row(0, s);
        const JV obj = must_parse(row_to_json(row));
        const JV* b64 = obj.get("path_b64");
        BOOST_REQUIRE_MESSAGE(b64 != nullptr, "path_b64 missing");
        BOOST_CHECK_EQUAL(base64_decode(b64->s), s);
    }
    // A valid name needs no side field.
    BOOST_CHECK(must_parse(row_to_json(ok_row(0, "fine.bin"))).get("path_b64") == nullptr);
}

BOOST_AUTO_TEST_CASE(json_emit_valid_utf8_non_ascii_passes_through)
{
    const std::string names = "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E"   // CJK
                              "\xF0\x9F\x98\x80"                        // emoji (surrogate pair in UTF-16)
                              "e\xCC\x81";                              // e + combining acute
    bool valid = true;
    const std::string q = JsonReportRenderer::quote(names, &valid);
    BOOST_CHECK(valid);
    BOOST_CHECK_EQUAL(q, "\"" + names + "\""); // unescaped, passes through byte for byte
    BOOST_CHECK_EQUAL(must_parse(q).s, names);
    BOOST_CHECK(must_parse(row_to_json(ok_row(0, names))).get("path_b64") == nullptr);
    // The parser also reads the \u-escaped form incl. a surrogate pair (what other emitters produce).
    BOOST_CHECK_EQUAL(must_parse("\"\\ud83d\\ude00\"").s, "\xF0\x9F\x98\x80");
}

BOOST_AUTO_TEST_CASE(json_emit_nested_arrays_and_objects_balanced)
{
    JsonWriter w;
    w.begin_object()
        .key("z").begin_array()
        .begin_object().key("y").begin_array().begin_object().key("x").begin_array().integer(std::uint64_t{1}).end_array().end_object().end_array().end_object()
        .end_array()
        .key("a").begin_object().end_object()
        .key("m").begin_array().end_array()
        .end_object();
    BOOST_CHECK(w.balanced());
    BOOST_CHECK_EQUAL(w.str(), "{\"z\":[{\"y\":[{\"x\":[1]}]}],\"a\":{},\"m\":[]}"); // declaration order, not sorted
    const JV v = must_parse(w.str());
    BOOST_CHECK((v.keys() == Strings{"z", "a", "m"}));
    JsonWriter open;
    open.begin_array();
    BOOST_CHECK(!open.balanced());
}

BOOST_AUTO_TEST_CASE(json_emit_no_trailing_commas_with_empty_evidence_and_regions)
{
    BatchRow row = ok_row();
    row.report->evidence.clear();
    row.regions = std::vector<Region>{};
    const std::string j = row_to_json(row);
    BOOST_CHECK(contains(j, "\"evidence\":[]"));
    BOOST_CHECK(contains(j, "\"regions\":[]"));
    BOOST_CHECK(!contains(j, ",]") && !contains(j, ",}") && !contains(j, "[,") && !contains(j, ",,"));
    const JV v = must_parse(j);
    BOOST_CHECK(v.get("evidence")->a.empty());
    BOOST_CHECK(v.get("regions")->a.empty());
    BOOST_CHECK_EQUAL(render_rows(ReportFormat::Json, {}), "[]\n");
}

BOOST_AUTO_TEST_CASE(json_emitter_is_locale_independent)
{
    struct CommaPunct : std::numpunct<char> {
        char do_decimal_point() const override { return ','; }
        char do_thousands_sep() const override { return '.'; }
        std::string do_grouping() const override { return "\3"; }
    };
    const std::locale previous = std::locale::global(std::locale(std::locale::classic(), new CommaPunct));
    {
        std::ostringstream probe;
        probe << 1234.5;
        BOOST_CHECK_EQUAL(probe.str(), "1.234,5"); // the injected locale is in force for iostreams
        BOOST_CHECK_EQUAL(JsonWriter().number(1234.5).str(), "1234.5");
        BOOST_CHECK(contains(row_to_json(ok_row()), "\"entropy\":7.5,"));
        BOOST_CHECK(contains(row_to_csv(ok_row()), ",7.5,"));
    }
    std::locale::global(previous);
    // A real C locale with a decimal comma, when the machine has one.
    if (std::setlocale(LC_NUMERIC, "de_DE.UTF-8") != nullptr || std::setlocale(LC_NUMERIC, "de_DE") != nullptr) {
        BOOST_CHECK_EQUAL(JsonWriter().number(1234.5).str(), "1234.5");
        BOOST_CHECK(contains(row_to_csv(ok_row()), ",7.5,"));
        std::setlocale(LC_NUMERIC, "C");
    } else {
        BOOST_TEST_MESSAGE("de_DE locale not installed: only the injected facet was exercised");
    }
}

// =============================================================================================
// Schema and model mapping
// =============================================================================================

BOOST_AUTO_TEST_CASE(schema_field_present_in_every_object)
{
    const std::vector<BatchRow> rows = {ok_row(0), error_row(1), skipped_row(2)};
    const Strings lines = split_lines(render_rows(ReportFormat::Jsonl, rows));
    BOOST_REQUIRE_EQUAL(lines.size(), 3u);
    for (const std::string& l : lines) {
        const JV v = must_parse(l);
        BOOST_REQUIRE(v.get("schema") != nullptr);
        BOOST_CHECK_EQUAL(v.get("schema")->s, "1");
    }
    const JV arr = must_parse(render_rows(ReportFormat::Json, rows));
    BOOST_REQUIRE_EQUAL(arr.a.size(), 3u);
    for (const JV& v : arr.a) BOOST_CHECK_EQUAL(v.get("schema")->s, "1");
    const auto csv = must_read_csv(render_rows(ReportFormat::Csv, rows));
    BOOST_REQUIRE_EQUAL(csv.size(), 4u);
    BOOST_CHECK_EQUAL(csv[0][0], "schema");
    for (std::size_t i = 1; i < csv.size(); ++i) BOOST_CHECK_EQUAL(csv[i][0], "1");
    BOOST_CHECK_EQUAL(kOutputSchemaVersion, 1);
}

BOOST_AUTO_TEST_CASE(schema_field_names_match_documented_list)
{
    const std::string doc = slurp(schema_doc_path());
    BOOST_REQUIRE_MESSAGE(!doc.empty(), "cannot read " << schema_doc_path());
    const Strings documented = doc_always_fields(doc);
    BOOST_REQUIRE(!documented.empty());
    BOOST_CHECK((Strings(kRowJsonKeys.begin(), kRowJsonKeys.end()) == documented));
    for (const BatchRow& row : {ok_row(), error_row(), skipped_row()}) {
        BOOST_CHECK_MESSAGE(must_parse(row_to_json(row)).keys() == documented, "status " << to_string(row.status));
    }
    // Optional keys: path_b64 (JSON only when replaced), regions (only with --blocks); documented as optional.
    const auto all = doc_table(doc, "<!-- field-table:begin -->", "<!-- field-table:end -->", 2);
    for (const char* opt : {kRowJsonKeyPathB64, kRowJsonKeyRegions}) {
        const auto it = std::find_if(all.begin(), all.end(), [&](const DocField& f) { return f.name == opt; });
        BOOST_REQUIRE_MESSAGE(it != all.end(), opt << " is not documented");
        BOOST_CHECK_EQUAL(it->presence, "optional");
    }
    BOOST_CHECK_EQUAL(all.size(), documented.size() + 2);
    // CSV: the documented list with path_b64 as a column right after path.
    Strings csv_expected;
    for (const std::string& f : documented) {
        csv_expected.push_back(f);
        if (f == "path") csv_expected.push_back(kRowJsonKeyPathB64);
    }
    BOOST_CHECK((Strings(kCsvColumns.begin(), kCsvColumns.end()) == csv_expected));
    // Region keys.
    Strings region_doc;
    for (const auto& f : doc_table(doc, "<!-- region-table:begin -->", "<!-- region-table:end -->", -1)) region_doc.push_back(f.name);
    BOOST_CHECK((Strings(kRegionJsonKeys.begin(), kRegionJsonKeys.end()) == region_doc));
    BatchRow with_regions = ok_row();
    with_regions.regions = std::vector<Region>{Region{0, 4096, 1.0, 1.5, 2.0, false}};
    const JV v = must_parse(row_to_json(with_regions));
    BOOST_REQUIRE(v.get("regions") != nullptr && v.get("regions")->a.size() == 1);
    BOOST_CHECK(v.get("regions")->a[0].keys() == region_doc);
}

BOOST_AUTO_TEST_CASE(schema_success_row_has_all_report_fields)
{
    const Report r = sample_report();
    const JV v = must_parse(row_to_json(ok_row(7, "sample.bin")));
    BOOST_CHECK_EQUAL(v.get("seq")->s, "7");
    BOOST_CHECK_EQUAL(v.get("path")->s, "sample.bin");
    BOOST_CHECK_EQUAL(v.get("status")->s, "ok");
    BOOST_CHECK(v.get("error")->is_null() && v.get("reason")->is_null());
    BOOST_CHECK_EQUAL(v.get("size")->s, std::to_string(r.size_bytes));
    BOOST_CHECK_EQUAL(v.get("entropy")->num(), r.entropy);
    BOOST_CHECK_EQUAL(v.get("chi_square")->num(), r.chi_square);
    BOOST_CHECK_EQUAL(v.get("p_value")->num(), r.chi_square_p_value);
    BOOST_CHECK_EQUAL(v.get("mean")->num(), r.mean);
    BOOST_CHECK_EQUAL(v.get("serial_correlation")->num(), r.serial_correlation);
    BOOST_CHECK_EQUAL(v.get("verdict")->s, "compressed");
    BOOST_CHECK_EQUAL(v.get("confidence")->num(), r.confidence);
    BOOST_CHECK_EQUAL(v.get("magic")->s, "gzip");
    BOOST_CHECK_EQUAL(v.get("min_compressed_size")->s, "3900");
    BOOST_REQUIRE_EQUAL(v.get("evidence")->a.size(), 2u);
    BOOST_CHECK_EQUAL(v.get("evidence")->a[1].s, "second reason");
    Report none = sample_report();
    none.format.reset();
    BatchRow row = ok_row();
    row.report = none;
    BOOST_CHECK(must_parse(row_to_json(row)).get("magic")->is_null());
}

BOOST_AUTO_TEST_CASE(schema_error_row_shape)
{
    const JV v = must_parse(row_to_json(error_row()));
    BOOST_CHECK_EQUAL(v.get("status")->s, "error");
    BOOST_CHECK_EQUAL(v.get("reason")->s, "not-found");
    BOOST_REQUIRE(v.get("error")->kind == JV::Str);
    BOOST_CHECK(!v.get("error")->s.empty());
    for (const char* k : {"size", "entropy", "chi_square", "p_value", "mean", "serial_correlation", "verdict", "confidence", "magic",
                          "min_compressed_size", "evidence"}) {
        BOOST_REQUIRE_MESSAGE(v.get(k) != nullptr, k << " absent"); // never absent
        BOOST_CHECK_MESSAGE(v.get(k)->is_null(), k << " must be null, not 0");
    }
}

BOOST_AUTO_TEST_CASE(schema_skipped_row_shape)
{
    const JV v = must_parse(row_to_json(skipped_row()));
    BOOST_CHECK_EQUAL(v.get("status")->s, "skipped");
    BOOST_CHECK_EQUAL(v.get("reason")->s, "exceeds-max-size");
    BOOST_CHECK(v.get("error")->is_null());
    for (const char* k : {"size", "entropy", "chi_square", "p_value", "mean", "serial_correlation", "verdict", "confidence", "magic",
                          "min_compressed_size", "evidence"}) {
        BOOST_REQUIRE_MESSAGE(v.get(k) != nullptr, k << " absent");
        BOOST_CHECK_MESSAGE(v.get(k)->is_null(), k << " must be null");
    }
}

BOOST_AUTO_TEST_CASE(schema_verdict_strings_stable)
{
    const Strings expected = {"empty", "text", "structured", "compressed", "encrypted", "random", "unknown"};
    const std::string doc = slurp(schema_doc_path());
    int n = 0;
    for (int i = 0; i < 64; ++i) {
        const std::string s = to_string(static_cast<DataClass>(i));
        if (s == "invalid") break;
        BOOST_REQUIRE_MESSAGE(static_cast<std::size_t>(i) < expected.size(), "new DataClass value '" << s << "': document it and extend this test");
        BOOST_CHECK_EQUAL(s, expected[static_cast<std::size_t>(i)]);
        BOOST_CHECK_MESSAGE(contains(doc, "`" + s + "`"), s << " is not documented");
        BatchRow row = ok_row();
        row.report->data_class = static_cast<DataClass>(i);
        BOOST_CHECK_EQUAL(must_parse(row_to_json(row)).get("verdict")->s, s);
        ++n;
    }
    BOOST_CHECK_EQUAL(static_cast<std::size_t>(n), expected.size());
    BOOST_CHECK_EQUAL(std::string(to_string(static_cast<DataClass>(n))), "invalid"); // an unknown value is never silently emitted as valid
}

BOOST_AUTO_TEST_CASE(schema_doc_example_is_valid_and_current)
{
    const std::string doc = slurp(schema_doc_path());
    const Strings blocks = doc_code_blocks(doc, "json", "## Examples");
    BOOST_REQUIRE_EQUAL(blocks.size(), 3u);
    const std::vector<BatchRow> fixtures = {ok_row(), error_row(), skipped_row()};
    const Strings statuses = {"ok", "error", "skipped"};
    for (std::size_t i = 0; i < blocks.size(); ++i) {
        JV example;
        BOOST_REQUIRE_MESSAGE(parse_json(blocks[i], example), "doc example " << i << " is not valid JSON:\n" << blocks[i]);
        BOOST_CHECK_EQUAL(example.get("status")->s, statuses[i]);
        BOOST_CHECK_MESSAGE(example.keys() == must_parse(row_to_json(fixtures[i])).keys(), "doc example " << i << " keys differ from the emitter");
        BOOST_CHECK_EQUAL(example.get("schema")->s, "1");
    }
    const Strings csv_blocks = doc_code_blocks(doc, "csv", "## Examples");
    BOOST_REQUIRE_EQUAL(csv_blocks.size(), 1u);
    std::string csv_text;
    for (const std::string& line : split_lines(csv_blocks[0])) csv_text += line + "\r\n";
    const auto rec = must_read_csv(csv_text);
    BOOST_REQUIRE_EQUAL(rec.size(), 2u);
    BOOST_CHECK((rec[0] == Strings(kCsvColumns.begin(), kCsvColumns.end())));
    BOOST_CHECK_EQUAL(rec[1].size(), kCsvColumns.size());
    BOOST_CHECK_EQUAL(csv_header(), [&] {
        std::string h;
        for (std::size_t i = 0; i < kCsvColumns.size(); ++i) h += (i ? "," : "") + std::string(kCsvColumns[i]);
        return h + "\r\n";
    }());
}

BOOST_AUTO_TEST_CASE(schema_version_bump_rule_documented)
{
    std::string doc = slurp(schema_doc_path());
    std::transform(doc.begin(), doc.end(), doc.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    BOOST_CHECK(contains(doc, "additive"));
    BOOST_CHECK(contains(doc, "keep `\"schema\": 1`"));
    BOOST_CHECK(contains(doc, "rename"));
    BOOST_CHECK(contains(doc, "removal"));
    BOOST_CHECK(contains(doc, "bumps"));
}

// =============================================================================================
// Formats (unit level: renderers)
// =============================================================================================

BOOST_AUTO_TEST_CASE(format_factory_returns_all_four_renderers)
{
    for (const ReportFormat f : {ReportFormat::Text, ReportFormat::Json, ReportFormat::Jsonl, ReportFormat::Csv}) {
        const auto r = make_report_renderer(f);
        BOOST_REQUIRE(r != nullptr);
        BOOST_CHECK_EQUAL(std::string(r->name()), to_string(f));
        BOOST_CHECK(!r->render(sample_report()).empty());
        std::ostringstream out, err;
        BOOST_CHECK_EQUAL(std::string(make_batch_renderer(f, out, err)->name()), to_string(f));
        BOOST_CHECK(parse_report_format(to_string(f)) == f);
    }
    // Text and Json (the 04.6 per-report renderers) are unchanged.
    BOOST_CHECK_EQUAL(make_report_renderer(ReportFormat::Text)->render(sample_report()), TextReportRenderer().render(sample_report()));
    BOOST_CHECK_EQUAL(make_report_renderer(ReportFormat::Json)->render(sample_report()), JsonReportRenderer().render(sample_report()));
    BOOST_CHECK_EQUAL(make_report_renderer(ReportFormat::Jsonl)->render(sample_report()), row_to_json(row_from_report(sample_report())) + "\n");
    BOOST_CHECK_EQUAL(make_report_renderer(ReportFormat::Csv)->render(sample_report()),
                      csv_header() + row_to_csv(row_from_report(sample_report())));
    BOOST_CHECK_EQUAL(std::string(kReportFormatChoices), "text|json|jsonl|csv");
}

BOOST_AUTO_TEST_CASE(format_jsonl_one_object_per_line)
{
    std::vector<BatchRow> rows;
    for (std::size_t i = 0; i < 6; ++i) rows.push_back(i % 3 == 0 ? ok_row(i, "f" + std::to_string(i)) : i % 3 == 1 ? error_row(i, "f" + std::to_string(i)) : skipped_row(i, "f" + std::to_string(i)));
    const std::string out = render_rows(ReportFormat::Jsonl, rows);
    BOOST_REQUIRE(!out.empty());
    BOOST_CHECK_EQUAL(out.back(), '\n');
    BOOST_CHECK(!contains(out, "\n\n"));
    BOOST_CHECK(!contains(out, "\r"));
    const Strings lines = split_lines(out);
    BOOST_REQUIRE_EQUAL(lines.size(), rows.size());
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const JV v = must_parse(lines[i]);
        BOOST_CHECK_EQUAL(v.get("seq")->s, std::to_string(i)); // seq order
        BOOST_CHECK_EQUAL(v.get("path")->s, rows[i].path);
    }
    BOOST_CHECK_EQUAL(render_rows(ReportFormat::Jsonl, {}), ""); // no rows, no bytes
}

BOOST_AUTO_TEST_CASE(format_jsonl_survives_truncation)
{
    std::vector<BatchRow> rows;
    for (std::size_t i = 0; i < 12; ++i) rows.push_back(i % 2 ? error_row(i, "name \"" + std::to_string(i) + "\"\n") : ok_row(i, "p" + std::to_string(i)));
    const std::string full = render_rows(ReportFormat::Jsonl, rows);
    std::mt19937 gen(kSeed);
    for (int t = 0; t < 40; ++t) {
        const std::size_t cut = gen() % (full.size() + 1);
        const std::string prefix = full.substr(0, cut);
        const std::size_t last_nl = prefix.rfind('\n');
        const std::string complete = last_nl == std::string::npos ? std::string() : prefix.substr(0, last_nl + 1);
        std::size_t expect = 0;
        for (const char c : complete) expect += c == '\n';
        const Strings lines = split_lines(complete);
        BOOST_CHECK_EQUAL(lines.size(), expect);
        for (const std::string& l : lines) {
            JV v;
            BOOST_CHECK_MESSAGE(parse_json(l, v), "seed " << kSeed << " cut " << cut << ": " << l);
        }
    }
}

#if !defined(_WIN32)

namespace {
/// A stream buffer that counts flushes (sync) so a test can see that each row was flushed.
class FlushCountingBuf : public std::stringbuf {
public:
    int syncs = 0;

protected:
    int sync() override
    {
        ++syncs;
        return std::stringbuf::sync();
    }
};
} // namespace

BOOST_AUTO_TEST_CASE(format_jsonl_flushes_each_line)
{
    Dir d;
    fill(d, 3);
    FlushCountingBuf buf;
    std::ostream out(&buf);
    std::ostringstream err;
    const auto renderer = make_batch_renderer(ReportFormat::Jsonl, out, err);
    int calls = 0;
    int syncs_before_second = -1;
    std::string seen_before_second;
    BatchScanConfig cfg;
    cfg.analyze = [&](const std::string& path, const ScanOptions& o) {
        if (++calls == 2) { // file 2 "blocks" here: line 1 must already be readable on the sink
            seen_before_second = buf.str();
            syncs_before_second = buf.syncs;
        }
        return analyze_file(path, o);
    };
    static const std::unique_ptr<FileSystem> fsys = make_boost_file_system();
    cfg.fs = fsys.get();
    renderer->begin();
    run_batch(walk_directory(d.str(), WalkOptions(), *fsys), cfg, [&](const BatchRow& r) { renderer->write(r); });
    renderer->end(false);
    BOOST_CHECK_EQUAL(calls, 3);
    BOOST_CHECK_GE(syncs_before_second, 1);
    BOOST_CHECK_EQUAL(split_lines(seen_before_second).size(), 1u);
    BOOST_CHECK(!seen_before_second.empty() && seen_before_second.back() == '\n');
    BOOST_CHECK_EQUAL(split_lines(buf.str()).size(), 3u);
}

BOOST_AUTO_TEST_CASE(format_json_is_single_array)
{
    Dir d;
    fill(d, 3);
    const auto r = run_cli("-q " + kFmtJson + " -f " + q(d.str()));
    BOOST_REQUIRE_MESSAGE(r.exit_code == 0 && r.err.empty(), r.all());
    const JV v = must_parse(r.out);
    BOOST_REQUIRE(v.kind == JV::Arr);
    BOOST_CHECK_EQUAL(v.a.size(), 3u);
    BOOST_CHECK_EQUAL(r.out.compare(0, 2, "[\n"), 0);
    BOOST_CHECK_EQUAL(r.out.substr(r.out.size() - 3), "\n]\n");
    Dir empty;
    const auto e = run_cli("-q " + kFmtJson + " -f " + q(empty.str()));
    BOOST_CHECK_MESSAGE(e.exit_code == 0 && e.out == "[]\n", e.all());
    BOOST_CHECK(must_parse(e.out).a.empty());
}

BOOST_AUTO_TEST_CASE(format_json_array_contains_error_rows)
{
    Dir d;
    d.file("ok.bin", random_bytes(2048));
    d.file("big.bin", random_bytes(4096));
    const std::string list = d.path("ok.bin") + "\n" + d.path("missing.bin") + "\n" + d.path("big.bin") + "\n";
    const auto r = run_cli("-q " + kFmtJson + " --max-size 3000 --files-from -", list);
    BOOST_CHECK_EQUAL(r.exit_code, 2);
    const JV v = must_parse(r.out);
    BOOST_REQUIRE_EQUAL(v.a.size(), 3u);
    BOOST_CHECK_EQUAL(v.a[0].get("status")->s, "ok");
    BOOST_CHECK_EQUAL(v.a[1].get("status")->s, "error");
    BOOST_CHECK_EQUAL(v.a[1].get("reason")->s, "not-found");
    BOOST_CHECK_EQUAL(v.a[2].get("status")->s, "skipped");
    BOOST_CHECK_EQUAL(v.a[2].get("reason")->s, "exceeds-max-size");
}

BOOST_AUTO_TEST_CASE(format_json_array_closed_on_cancel)
{
    Dir d;
    fill(d, 4);
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    int calls = 0;
    BatchScanConfig cfg;
    cfg.scan.cancel = cancel;
    cfg.analyze = [&](const std::string& path, const ScanOptions& o) {
        if (++calls == 3) { // the run is cancelled while file 3 is being scanned
            cancel->store(true);
            FileAnalysis a;
            a.status = ScanStatus::Cancelled;
            return a;
        }
        return analyze_file(path, o);
    };
    static const std::unique_ptr<FileSystem> fsys = make_boost_file_system();
    cfg.fs = fsys.get();
    for (const ReportFormat f : {ReportFormat::Json, ReportFormat::Jsonl, ReportFormat::Csv}) {
        calls = 0;
        cancel->store(false);
        std::ostringstream out, err;
        const auto renderer = make_batch_renderer(f, out, err);
        renderer->begin();
        const BatchOutcome outcome = run_batch(walk_directory(d.str(), WalkOptions(), *fsys), cfg, [&](const BatchRow& r) { renderer->write(r); });
        renderer->end(outcome.cancelled);
        BOOST_CHECK(outcome.cancelled);
        BOOST_CHECK_EQUAL(batch_exit_code(outcome), 130);
        if (f == ReportFormat::Json) {
            const JV v = must_parse(out.str()); // closed with ']' although cancelled
            BOOST_CHECK_EQUAL(v.a.size(), 2u);  // the completed rows only
        } else if (f == ReportFormat::Jsonl) {
            BOOST_CHECK_EQUAL(split_lines(out.str()).size(), 2u);
        } else {
            BOOST_CHECK_EQUAL(must_read_csv(out.str()).size(), 3u);
        }
    }
}

BOOST_AUTO_TEST_CASE(format_json_single_file_is_array_of_one)
{
    Dir d;
    d.file("one.bin", random_bytes(2048));
    const auto r = run_cli("-q " + kFmtJson + " -f " + q(d.path("one.bin")));
    BOOST_REQUIRE_MESSAGE(r.exit_code == 0, r.all());
    const JV v = must_parse(r.out);
    BOOST_REQUIRE(v.kind == JV::Arr); // ruling A3: supersedes the 04.6 single object
    BOOST_REQUIRE_EQUAL(v.a.size(), 1u);
    BOOST_CHECK_EQUAL(v.a[0].get("path")->s, d.path("one.bin"));
    BOOST_CHECK_EQUAL(v.a[0].get("seq")->s, "0");
    const auto g = run_cli("-q " + kFmtJson + " -f " + q(d.path("missing.bin")));
    BOOST_CHECK_MESSAGE(g.exit_code == 2 && must_parse(g.out).a.size() == 1 && must_parse(g.out).a[0].get("status")->s == "error", g.all());
}

BOOST_AUTO_TEST_CASE(format_csv_header_and_one_row_per_file)
{
    Dir d;
    fill(d, 4);
    const auto r = run_cli("-q " + kFmtCsv + " -f " + q(d.str()));
    BOOST_REQUIRE_MESSAGE(r.exit_code == 0 && r.err.empty(), r.all());
    const auto rec = must_read_csv(r.out);
    BOOST_REQUIRE_EQUAL(rec.size(), 5u);
    BOOST_CHECK((rec[0] == Strings(kCsvColumns.begin(), kCsvColumns.end())));
    BOOST_CHECK_EQUAL(r.out.substr(0, csv_header().size()), csv_header());
    for (std::size_t i = 1; i < rec.size(); ++i) {
        BOOST_CHECK_EQUAL(rec[i].size(), kCsvColumns.size());
        BOOST_CHECK_EQUAL(rec[i][1], std::to_string(i - 1));
        BOOST_CHECK_EQUAL(rec[i][4], "ok");
    }
    Dir empty;
    const auto e = run_cli("-q " + kFmtCsv + " -f " + q(empty.str()));
    BOOST_CHECK_EQUAL(e.out, csv_header()); // header only for an empty run
}

#endif // !_WIN32

BOOST_AUTO_TEST_CASE(format_csv_rfc4180_quotes_comma_quote_newline)
{
    const Strings names = {"a,b", "q\"uote", "l\nf", "c\rr", "x\r\ny", "all,\"\r\n"};
    std::vector<BatchRow> rows;
    for (std::size_t i = 0; i < names.size(); ++i) rows.push_back(ok_row(i, names[i]));
    const std::string out = render_rows(ReportFormat::Csv, rows);
    BOOST_CHECK(contains(out, ",\"a,b\","));
    BOOST_CHECK(contains(out, ",\"q\"\"uote\","));
    BOOST_CHECK(contains(out, ",\"l\nf\","));
    BOOST_CHECK(contains(out, ",\"x\r\ny\","));
    BOOST_CHECK_EQUAL(out.substr(out.size() - 2), "\r\n"); // records end in CRLF
    const auto rec = must_read_csv(out);
    BOOST_REQUIRE_EQUAL(rec.size(), names.size() + 1);
    for (std::size_t i = 0; i < names.size(); ++i) {
        BOOST_CHECK_EQUAL(rec[i + 1][2], names[i]);
        BOOST_CHECK_EQUAL(rec[i + 1].size(), kCsvColumns.size());
    }
}

BOOST_AUTO_TEST_CASE(format_csv_no_quoting_when_not_needed)
{
    const std::string plain = row_to_csv(ok_row(0, "plain.bin"));
    BOOST_CHECK(plain.compare(0, 24, "1,0,plain.bin,,ok,,,4096") == 0);
    BOOST_CHECK(contains(plain, ",gzip,"));
    BOOST_CHECK(!contains(plain.substr(0, plain.find(",\"first")), "\""));
    BOOST_CHECK(contains(row_to_csv(ok_row(0, " lead")), ",\" lead\","));
    BOOST_CHECK(contains(row_to_csv(ok_row(0, "trail ")), ",\"trail \","));
    BOOST_CHECK(contains(row_to_csv(ok_row(0, "in ner")), ",in ner,"));
}

BOOST_AUTO_TEST_CASE(format_csv_evidence_list_encoding)
{
    BatchRow row = ok_row();
    row.report->evidence = {"a", "b; c", "has \"quote\", comma"};
    const auto rec = must_read_csv(csv_header() + row_to_csv(row));
    BOOST_REQUIRE_EQUAL(rec[1].size(), kCsvColumns.size());
    BOOST_CHECK_EQUAL(rec[1].back(), "a; b; c; has \"quote\", comma"); // joined with "; ", one cell, content intact
    BOOST_CHECK(contains(row_to_csv(row), ",\"a; b; c; has \"\"quote\"\", comma\"\r\n"));
    row.report->evidence = {"only"};
    BOOST_CHECK(contains(row_to_csv(row), ",\"only\"\r\n")); // a single item is quoted too (one quoted field)
    row.report->evidence.clear();
    BOOST_CHECK(contains(row_to_csv(row), ",3900,\r\n")); // none: empty cell
}

BOOST_AUTO_TEST_CASE(format_csv_error_and_skipped_rows)
{
    const auto rec = must_read_csv(render_rows(ReportFormat::Csv, {ok_row(0), error_row(1), skipped_row(2)}));
    BOOST_REQUIRE_EQUAL(rec.size(), 4u);
    const Strings& header = rec[0];
    const auto col = [&](const char* name) {
        return static_cast<std::size_t>(std::find(header.begin(), header.end(), name) - header.begin());
    };
    for (std::size_t i = 1; i < rec.size(); ++i) BOOST_CHECK_EQUAL(rec[i].size(), kCsvColumns.size()); // constant
    for (const std::size_t row : {std::size_t{2}, std::size_t{3}}) {
        for (const char* c : {"size", "entropy", "chi_square", "p_value", "mean", "serial_correlation", "verdict", "confidence", "magic",
                              "min_compressed_size", "evidence"}) {
            BOOST_CHECK_MESSAGE(rec[row][col(c)].empty(), "row " << row << " column " << c << " must be empty, not 0");
        }
    }
    BOOST_CHECK_EQUAL(rec[2][col("status")], "error");
    BOOST_CHECK(!rec[2][col("error")].empty());
    BOOST_CHECK_EQUAL(rec[2][col("reason")], "not-found");
    BOOST_CHECK_EQUAL(rec[3][col("status")], "skipped");
    BOOST_CHECK_EQUAL(rec[3][col("reason")], "exceeds-max-size");
    BOOST_CHECK(rec[3][col("error")].empty());
}

BOOST_AUTO_TEST_CASE(format_csv_every_row_has_header_column_count)
{
    std::mt19937 gen(kSeed);
    const std::string alphabet = std::string("ab,\"\r\n \t=+-@;|\\/'") + "\xC3\xA9";
    const auto rnd_string = [&](std::size_t max_len, bool any_byte) {
        std::string s;
        const std::size_t n = gen() % (max_len + 1);
        for (std::size_t i = 0; i < n; ++i) {
            s.push_back(any_byte ? static_cast<char>(gen() & 0xFF) : alphabet[gen() % alphabet.size()]);
        }
        return s;
    };
    std::vector<BatchRow> rows;
    for (std::size_t i = 0; i < 1000; ++i) {
        const std::string path = rnd_string(12, gen() % 3 == 0);
        BatchRow row = i % 3 == 0 ? ok_row(i, path) : i % 3 == 1 ? error_row(i, path) : skipped_row(i, path);
        if (row.status == RowStatus::Ok) {
            row.report->evidence.clear();
            for (std::size_t k = gen() % 4; k > 0; --k) row.report->evidence.push_back(rnd_string(10, false));
        }
        if (row.status == RowStatus::Error) row.error = rnd_string(20, false);
        rows.push_back(std::move(row));
    }
    const std::string out = render_rows(ReportFormat::Csv, rows);
    std::vector<Strings> rec;
    BOOST_REQUIRE_MESSAGE(read_csv(out, rec), "seed " << kSeed << ": csv does not parse");
    BOOST_REQUIRE_EQUAL(rec.size(), rows.size() + 1);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        BOOST_REQUIRE_MESSAGE(rec[i + 1].size() == rec[0].size(), "seed " << kSeed << " row " << i);
        BOOST_CHECK_EQUAL(rec[i + 1][2], batch_detail::replace_invalid_utf8(rows[i].path));
        BOOST_CHECK_EQUAL(rec[i + 1][1], std::to_string(i));
        if (!rec[i + 1][3].empty()) BOOST_CHECK_EQUAL(base64_decode(rec[i + 1][3]), rows[i].path);
    }
}

BOOST_AUTO_TEST_CASE(format_csv_invalid_utf8_name_policy)
{
    const std::string bad = "a\xFF" "b\xC3.bin";
    const auto rec = must_read_csv(csv_header() + row_to_csv(ok_row(0, bad)));
    BOOST_REQUIRE_EQUAL(rec[1].size(), kCsvColumns.size());
    BOOST_CHECK_EQUAL(rec[1][2], "a\xEF\xBF\xBD" "b\xEF\xBF\xBD.bin"); // U+FFFD per bad byte (A2)
    BOOST_CHECK_EQUAL(base64_decode(rec[1][3]), bad);                 // original bytes recoverable
    const auto good = must_read_csv(csv_header() + row_to_csv(ok_row(0, "g\xC3\xA9.bin")));
    BOOST_CHECK(good[1][3].empty());
    BatchRow err = error_row(0, bad);
    const auto e = must_read_csv(csv_header() + row_to_csv(err));
    BOOST_CHECK(contains(e[1][5], "\xEF\xBF\xBD")); // the message holds the path too
}

BOOST_AUTO_TEST_CASE(format_csv_numbers_use_dot_and_no_thousands_separator)
{
    BatchRow row = ok_row();
    row.report->entropy = 1234567.891;
    row.report->chi_square = 1e20;
    row.report->size_bytes = 1234567890123ull;
    row.report->min_compressed_size = 9876543210ull;
    const auto check = [&] {
        const auto rec = must_read_csv(csv_header() + row_to_csv(row));
        BOOST_CHECK_EQUAL(rec[1][7], "1234567890123");
        BOOST_CHECK_EQUAL(rec[1][8], "1234567.891");
        BOOST_CHECK_EQUAL(rec[1][16], "9876543210");
        for (const std::size_t c : {std::size_t{7}, std::size_t{8}, std::size_t{9}, std::size_t{10}, std::size_t{11}, std::size_t{12},
                                    std::size_t{14}, std::size_t{16}}) {
            BOOST_CHECK_MESSAGE(is_hex_digits_dot_e(rec[1][c]), "column " << c << ": " << rec[1][c]);
        }
        BOOST_CHECK_EQUAL(std::strtod(rec[1][9].c_str(), nullptr), 1e20);
    };
    check();
    if (std::setlocale(LC_NUMERIC, "de_DE.UTF-8") != nullptr) {
        check();
        std::setlocale(LC_NUMERIC, "C");
    }
}

BOOST_AUTO_TEST_CASE(format_csv_formula_injection_documented)
{
    // Ruling A4: cells starting with = + - @ are written verbatim (no apostrophe/tab prefix); the doc says so.
    for (const std::string name : {"=cmd|' /C calc'!A0", "+1+1", "-2+3", "@SUM(1,1)"}) {
        const auto rec = must_read_csv(csv_header() + row_to_csv(ok_row(0, name)));
        BOOST_CHECK_EQUAL(rec[1][2], name);
    }
    const std::string doc = slurp(schema_doc_path());
    BOOST_CHECK(contains(doc, "Formula injection"));
    BOOST_CHECK(contains(doc, "not altered"));
}

BOOST_AUTO_TEST_CASE(format_text_error_row_rendering)
{
    // In-process: an error row never touches the data sink; its line goes to the diagnostics sink.
    std::ostringstream out, err;
    const auto r = make_batch_renderer(ReportFormat::Text, out, err, true);
    r->begin();
    r->write(error_row(0, "gone\x1b[31m.bin"));
    r->write(skipped_row(1));
    r->end(false);
    BOOST_CHECK(out.str().empty());
    BOOST_CHECK(contains(err.str(), "Error: cannot read file: gone"));
    BOOST_CHECK(err.str().find('\x1b') == std::string::npos); // terminal-injection guard
    BOOST_CHECK(contains(err.str(), "Skipped: huge.bin: exceeds-max-size"));
}

// =============================================================================================
// Formats and blocks (process level)
// =============================================================================================

#if !defined(_WIN32)

BOOST_AUTO_TEST_CASE(format_text_batch_reuses_04_6_report_per_file)
{
    const auto golden = [](const char* name) { return slurp(fs::path(ENTROPY_TEST_SOURCE_DIR) / "golden" / name); };
    // Single-file text equals the 04.6 goldens byte for byte.
    const auto one = run_cli("-q -f corpus/encrypted/enc_random_64k.bin", "", ENTROPY_TEST_SOURCE_DIR);
    BOOST_CHECK_EQUAL(one.out, golden("random.txt"));
    const auto one_json = run_cli("-q --format text -f fixtures/plain_text.txt", "", ENTROPY_TEST_SOURCE_DIR);
    BOOST_CHECK_EQUAL(one_json.out, golden("text.txt"));
    // Several files: the 04.6 report per file with the ruled "==> path <==" separator and a blank line between.
    Dir d;
    fill(d, 2);
    const auto multi = run_cli("-q -f " + q(d.str()));
    const auto a = run_cli("-q -f " + q(d.path("a0.bin")));
    const auto b = run_cli("-q -f " + q(d.path("a1.bin")));
    BOOST_CHECK_EQUAL(multi.out, "==> " + d.path("a0.bin") + " <==\n" + a.out + "\n==> " + d.path("a1.bin") + " <==\n" + b.out);
}

BOOST_AUTO_TEST_CASE(format_text_error_row_rendering_cli)
{
    Dir d;
    d.file("ok.bin", random_bytes(1024));
    const auto r = run_cli("-q --files-from -", d.path("ok.bin") + "\n" + d.path("missing.bin") + "\n");
    BOOST_CHECK_EQUAL(r.exit_code, 2);
    BOOST_CHECK(!contains(r.out, "Error:") && !contains(r.out, "missing.bin"));
    BOOST_CHECK(contains(r.err, "Error: cannot read file") && contains(r.err, "missing.bin"));
}

BOOST_AUTO_TEST_CASE(format_unknown_value_is_usage_error)
{
    for (const char* args : {"--format xml -f x", "--format JSON -f x", "--format '' -f x", "--format xml -r uniform -s 10"}) {
        const auto r = run_cli(args);
        BOOST_CHECK_MESSAGE(r.exit_code == 1 && r.out.empty() && contains(r.err, "Error: invalid --format value") &&
                                contains(r.err, "text|json|jsonl|csv"), args << "\n" << r.all());
    }
}

BOOST_AUTO_TEST_CASE(format_help_documents_all_formats)
{
    const auto r = run_cli("-h");
    BOOST_CHECK_EQUAL(r.exit_code, 0);
    const std::size_t p = r.out.find("--format");
    BOOST_REQUIRE(p != std::string::npos);
    const std::string section = r.out.substr(p, 700);
    for (const char* f : {"text", "json", "jsonl", "csv"}) BOOST_CHECK_MESSAGE(contains(section, f), f);
    BOOST_CHECK(contains(section, "output_schema.md"));
}

namespace {

/// 16 KiB zeros, 16 KiB random, 1000 bytes of zeros: several regions plus a partial tail block.
Bytes banded_file()
{
    Bytes data(16384, 0);
    const Bytes rnd = random_bytes(16384);
    data.insert(data.end(), rnd.begin(), rnd.end());
    data.insert(data.end(), 1000, 0);
    return data;
}

/// Library oracle for the regions of `data` (block 4096, default tolerance), classified.
std::vector<Region> oracle_regions(const Bytes& data, bool raw)
{
    const std::vector<BlockResult> blocks = block_entropy(data.data(), data.size(), BlockOptions{4096, 4096});
    std::vector<Region> regions;
    if (raw) {
        for (const BlockResult& b : blocks) regions.push_back(Region{b.offset, b.length, b.entropy, b.entropy, b.entropy, b.partial});
    } else {
        regions = summarise(blocks);
    }
    classify_regions(regions, data.data(), data.size());
    return regions;
}

} // namespace

BOOST_AUTO_TEST_CASE(blocks_json_nests_regions_array)
{
    Dir d;
    const Bytes data = banded_file();
    d.file("band.bin", data);
    const auto r = run_cli("-q " + kFmtJson + " --blocks 4096 -f " + q(d.path("band.bin")));
    BOOST_REQUIRE_MESSAGE(r.exit_code == 0 && r.err.empty(), r.all());
    const JV v = must_parse(r.out);
    BOOST_REQUIRE_EQUAL(v.a.size(), 1u);
    const JV* regions = v.a[0].get("regions");
    BOOST_REQUIRE(regions != nullptr && regions->kind == JV::Arr);
    const std::vector<Region> expected = oracle_regions(data, false);
    BOOST_REQUIRE_EQUAL(regions->a.size(), expected.size());
    BOOST_CHECK_GE(regions->a.size(), 3u);
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const JV& g = regions->a[i];
        BOOST_CHECK((g.keys() == Strings(kRegionJsonKeys.begin(), kRegionJsonKeys.end())));
        BOOST_CHECK_EQUAL(g.get("offset")->s, std::to_string(expected[i].offset));
        BOOST_CHECK_EQUAL(g.get("length")->s, std::to_string(expected[i].length));
        BOOST_CHECK_EQUAL(g.get("mean")->num(), expected[i].mean);
        BOOST_CHECK_EQUAL(g.get("min")->num(), expected[i].min);
        BOOST_CHECK_EQUAL(g.get("max")->num(), expected[i].max);
        BOOST_CHECK_EQUAL(g.get("partial")->b, expected[i].partial);
        BOOST_CHECK_EQUAL(g.get("class")->s, to_string(expected[i].data_class)); // streamed classification == library
    }
    BOOST_CHECK_EQUAL(v.a[0].get("size")->s, std::to_string(data.size())); // the file object keeps its report fields
    const auto raw = run_cli("-q " + kFmtJson + " --blocks 4096 --raw -f " + q(d.path("band.bin")));
    BOOST_REQUIRE_MESSAGE(raw.exit_code == 0, raw.all());
    BOOST_CHECK_EQUAL(must_parse(raw.out).a[0].get("regions")->a.size(), oracle_regions(data, true).size());
}

BOOST_AUTO_TEST_CASE(blocks_regions_cover_file_without_gaps_in_json)
{
    Dir d;
    const Bytes data = banded_file();
    d.file("band.bin", data);
    d.file("other.bin", random_bytes(9000));
    const auto r = run_cli("-q " + kFmtJson + " --blocks 4096 -f " + q(d.str()));
    BOOST_REQUIRE_MESSAGE(r.exit_code == 0, r.all());
    const JV v = must_parse(r.out);
    BOOST_REQUIRE_EQUAL(v.a.size(), 2u);
    BOOST_CHECK(v.get("regions") == nullptr);                          // never at the top level
    for (const JV& file : v.a) {
        const JV* regions = file.get("regions");
        BOOST_REQUIRE(regions != nullptr);
        std::uint64_t next = 0;
        for (const JV& g : regions->a) {
            BOOST_CHECK_EQUAL(std::stoull(g.get("offset")->s), next);   // contiguous
            next += std::stoull(g.get("length")->s);
        }
        BOOST_CHECK_EQUAL(next, std::stoull(file.get("size")->s));      // last end == size
    }
}

BOOST_AUTO_TEST_CASE(blocks_empty_file_regions_empty_array)
{
    Dir d;
    d.file("empty.bin", Bytes{});
    for (const std::string& fmt : {kFmtJson, kFmtJsonl}) {
        const auto r = run_cli("-q " + fmt + " --blocks 4096 -f " + q(d.path("empty.bin")));
        BOOST_REQUIRE_MESSAGE(r.exit_code == 0, r.all());
        BOOST_CHECK(contains(r.out, "\"regions\":[]"));
        BOOST_CHECK(contains(r.out, "\"verdict\":\"empty\""));
        const JV v = must_parse(fmt == kFmtJson ? r.out : r.out.substr(0, r.out.size() - 1));
        BOOST_CHECK(fmt == kFmtJson ? v.a[0].get("regions")->a.empty() : v.get("regions")->a.empty());
    }
}

BOOST_AUTO_TEST_CASE(blocks_jsonl_regions_inside_line)
{
    Dir d;
    d.file("band.bin", banded_file());
    d.file("small.bin", random_bytes(5000));
    const auto r = run_cli("-q " + kFmtJsonl + " --blocks 4096 -f " + q(d.str()));
    BOOST_REQUIRE_MESSAGE(r.exit_code == 0, r.all());
    const Strings lines = split_lines(r.out);
    BOOST_REQUIRE_EQUAL(lines.size(), 2u); // one physical line per file, however many regions
    const JV first = must_parse(lines[0]);
    BOOST_CHECK_GE(first.get("regions")->a.size(), 3u);
    BOOST_CHECK_GE(must_parse(lines[1]).get("regions")->a.size(), 1u);
}

BOOST_AUTO_TEST_CASE(blocks_csv_policy)
{
    // Ruling A5: csv with --blocks is a usage error (exit 1), nothing on stdout.
    Dir d;
    fill(d, 1);
    for (const std::string& args : {"-f " + q(d.path("a0.bin")), "-f " + q(d.str()), std::string("--files-from -")}) {
        const auto r = run_cli("--format csv --blocks 4096 " + args, d.path("a0.bin") + "\n");
        BOOST_CHECK_MESSAGE(r.exit_code == 1 && r.out.empty() && contains(r.err, "csv") && contains(r.err, "--blocks"), args << "\n" << r.all());
    }
    // Without --blocks the same input is fine, and --blocks without --format csv too.
    BOOST_CHECK_EQUAL(run_cli("-q --format csv -f " + q(d.str())).exit_code, 0);
    BOOST_CHECK_EQUAL(run_cli("-q --blocks 4096 -f " + q(d.str())).exit_code, 0);
}

BOOST_AUTO_TEST_CASE(blocks_text_unchanged)
{
    Dir d;
    const Bytes data = banded_file();
    d.file("band.bin", data);
    d.file("small.bin", random_bytes(5000));
    const auto table = [](const Bytes& bytes) {
        std::vector<TableRow> rows;
        for (const Region& g : oracle_regions(bytes, false)) rows.push_back({g.offset, g.length, g.mean, g.partial});
        return render_table(rows);
    };
    // The 0003 table, byte for byte; the 04.6 rule "--format with --blocks is an error" no longer applies.
    for (const char* extra : {"", "--format text "}) {
        const auto r = run_cli(std::string("-q ") + extra + "--blocks 4096 -f " + q(d.path("band.bin")));
        BOOST_REQUIRE_MESSAGE(r.exit_code == 0 && r.err.empty(), r.all());
        BOOST_CHECK_EQUAL(r.out, table(data));
    }
    // Several files: the table repeated per file with "==> path <==" separators.
    const auto multi = run_cli("-q --blocks 4096 -f " + q(d.str()));
    BOOST_REQUIRE_MESSAGE(multi.exit_code == 0, multi.all());
    BOOST_CHECK_EQUAL(multi.out, "==> " + d.path("band.bin") + " <==\n" + table(data) + "\n==> " + d.path("small.bin") + " <==\n" +
                                     table(random_bytes(5000)));
}

BOOST_AUTO_TEST_CASE(blocks_without_flag_has_no_regions_key)
{
    Dir d;
    fill(d, 2);
    for (const std::string& fmt : {kFmtJson, kFmtJsonl}) {
        const auto r = run_cli("-q " + fmt + " -f " + q(d.str()));
        BOOST_REQUIRE_MESSAGE(r.exit_code == 0, r.all());
        BOOST_CHECK(!contains(r.out, "regions")); // absent, not an empty array
    }
}

// =============================================================================================
// stdout purity
// =============================================================================================

BOOST_AUTO_TEST_CASE(stdout_is_pure_data_with_progress_enabled)
{
    Dir d;
    fill(d, 3);
    // No -q: banner and progress are enabled (progress itself hides when stderr is not a terminal).
    const auto json = run_cli(kFmtJson + " -f " + q(d.str()));
    const auto jsonl = run_cli(kFmtJsonl + " -f " + q(d.str()));
    const auto csv = run_cli(kFmtCsv + " -f " + q(d.str()));
    const auto text = run_cli("--format text -f " + q(d.str()));
    for (const CliResult* r : {&json, &jsonl, &csv, &text}) {
        BOOST_CHECK_MESSAGE(r->exit_code == 0, r->all());
        BOOST_CHECK_MESSAGE(contains(r->err, "Please patience"), "banner on stderr\n" << r->all());
        BOOST_CHECK_MESSAGE(!contains(r->out, "Please patience") && !contains(r->out, "Warning") && !contains(r->out, "%"), r->all());
    }
    BOOST_CHECK_EQUAL(must_parse(json.out).a.size(), 3u);
    for (const std::string& l : split_lines(jsonl.out)) must_parse(l);
    BOOST_CHECK_EQUAL(must_read_csv(csv.out).size(), 4u);
    BOOST_CHECK_EQUAL(text.out.compare(0, 4, "==> "), 0);
    // One file, with the progress callback active.
    const auto one = run_cli(kFmtJson + " -f " + q(d.path("a0.bin")));
    BOOST_CHECK_MESSAGE(one.exit_code == 0 && must_parse(one.out).a.size() == 1 && !contains(one.out, "%"), one.all());
}

BOOST_AUTO_TEST_CASE(stdout_pure_when_file_errors_occur)
{
    Dir d;
    d.file("ok.bin", random_bytes(1024));
    const std::string list = d.path("ok.bin") + "\n" + d.path("missing-file.bin") + "\n";
    for (const std::string& fmt : {kFmtJson, kFmtJsonl, kFmtCsv}) {
        const auto r = run_cli("-q " + fmt + " --files-from -", list);
        BOOST_CHECK_MESSAGE(r.exit_code == 2 && r.err.empty(), fmt << "\n" << r.all());
        BOOST_CHECK(!contains(r.out, "Error:")); // no stray diagnostic lines; the message lives in the row
        if (fmt == kFmtJson) {
            BOOST_CHECK_EQUAL(must_parse(r.out).a.size(), 2u);
        } else if (fmt == kFmtJsonl) {
            for (const std::string& l : split_lines(r.out)) must_parse(l);
            BOOST_CHECK_EQUAL(split_lines(r.out).size(), 2u);
        } else {
            const auto rec = must_read_csv(r.out);
            BOOST_REQUIRE_EQUAL(rec.size(), 3u);
            BOOST_CHECK(contains(rec[2][5], "missing-file.bin"));
        }
    }
}

BOOST_AUTO_TEST_CASE(stdout_pure_for_generator_mode)
{
    const auto jsonl = run_cli(kFmtJsonl + " -r uniform -s 4096");
    BOOST_CHECK_MESSAGE(jsonl.exit_code == 0 && split_lines(jsonl.out).size() == 1, jsonl.all());
    BOOST_CHECK(!contains(jsonl.out, "Random device"));
    BOOST_CHECK(contains(jsonl.err, "Random device provided entropy")); // the note is on stderr
    const JV row = must_parse(split_lines(jsonl.out)[0]);
    BOOST_CHECK_EQUAL(row.get("path")->s, "uniform random generator");
    BOOST_CHECK_EQUAL(row.get("status")->s, "ok");
    BOOST_CHECK_EQUAL(row.get("verdict")->s, "random"); // generator hint
    const auto csv = run_cli("-q " + kFmtCsv + " -r uniform -s 4096");
    BOOST_CHECK_MESSAGE(csv.exit_code == 0 && !contains(csv.out, "Random device"), csv.all());
    BOOST_CHECK_EQUAL(must_read_csv(csv.out).size(), 2u);
    const auto json = run_cli("-q " + kFmtJson + " -r normal -m 128 -d 20 -s 4096");
    BOOST_CHECK_MESSAGE(json.exit_code == 0 && must_parse(json.out).a.size() == 1, json.all());
}

BOOST_AUTO_TEST_CASE(stdout_has_no_banner_for_machine_formats)
{
    Dir d;
    fill(d, 2);
    for (const std::string& fmt : {kFmtJson, kFmtJsonl, kFmtCsv}) {
        const auto loud = run_cli(fmt + " -f " + q(d.str()));
        BOOST_CHECK_MESSAGE(!contains(loud.out, "patience") && contains(loud.err, "Please patience"), fmt << "\n" << loud.all());
        const auto quiet = run_cli("-q " + fmt + " -f " + q(d.str()));
        BOOST_CHECK_MESSAGE(quiet.err.empty() && !contains(quiet.out, "patience"), fmt << "\n" << quiet.all());
    }
}

BOOST_AUTO_TEST_CASE(no_secret_content_in_output)
{
    Dir d;
    std::string secret;
    for (int i = 0; i < 40; ++i) secret += "SECRET-MARKER-XYZ-0451 ";
    d.text("s.txt", secret);
    for (const std::string& fmt : {std::string("--format text"), kFmtJson, kFmtJsonl, kFmtCsv, kFmtJson + " --blocks 64", kFmtJsonl + " --blocks 64"}) {
        const auto r = run_cli(fmt + " -f " + q(d.str()));
        BOOST_CHECK_MESSAGE(r.exit_code == 0, fmt << "\n" << r.all());
        BOOST_CHECK_MESSAGE(!contains(r.out, "SECRET-MARKER") && !contains(r.err, "SECRET-MARKER"), fmt << "\n" << r.all());
    }
}

// =============================================================================================
// Round trip with external parsers (label python)
// =============================================================================================

namespace {

const Strings& nasty_names()
{
    static const Strings names = {"plain.bin",
                                  "q\"uote.bin",
                                  "com,ma.bin",
                                  "new\nline.bin",
                                  "crlf\r\n.bin",
                                  "h\xC3\xA9llo-\xE6\x97\xA5\xE6\x9C\xAC.bin",
                                  "\xF0\x9F\x98\x80.bin",
                                  "bad\xFF" "byte.bin"};
    return names;
}

/// Directory holding one small file per nasty name; the expected row order is the byte-wise sorted names.
Strings make_nasty_dir(const Dir& d)
{
    Strings sorted = nasty_names();
    std::sort(sorted.begin(), sorted.end());
    for (std::size_t i = 0; i < sorted.size(); ++i) d.file(sorted[i], random_bytes(1500, kSeed + static_cast<std::uint32_t>(i)));
    return sorted;
}

std::string write_temp(const Dir& d, const std::string& name, const std::string& data)
{
    const std::string p = d.path(name);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    return p;
}

} // namespace

BOOST_AUTO_TEST_CASE(python_json_parses_all_formats)
{
    if (!have_python()) {
        BOOST_TEST_MESSAGE("python3 not found: python_json_parses_all_formats skipped");
        return;
    }
    Dir d, out_dir;
    const Strings names = make_nasty_dir(d);
    const auto json = run_cli("-q " + kFmtJson + " -f " + q(d.str()));
    const auto jsonl = run_cli("-q " + kFmtJsonl + " -f " + q(d.str()));
    BOOST_REQUIRE_MESSAGE(json.exit_code == 0 && jsonl.exit_code == 0, json.all());
    const std::string jf = write_temp(out_dir, "o.json", json.out), lf = write_temp(out_dir, "o.jsonl", jsonl.out);
    const std::string whole = run_python("import json,sys; d=json.load(open(sys.argv[1],encoding=\"utf-8\")); print(len(d), [x[\"status\"] for x in d].count(\"ok\"))", jf);
    BOOST_CHECK_EQUAL(whole, std::to_string(names.size()) + " " + std::to_string(names.size()) + "\n");
    const std::string lines = run_python("import json,sys; d=[json.loads(l.decode(\"utf-8\")) for l in open(sys.argv[1],\"rb\")]; print(len(d), [x[\"seq\"] for x in d])", lf);
    BOOST_CHECK_EQUAL(lines.substr(0, 2), std::to_string(names.size()) + " ");
}

BOOST_AUTO_TEST_CASE(python_csv_module_round_trips_names)
{
    if (!have_python()) {
        BOOST_TEST_MESSAGE("python3 not found: python_csv_module_round_trips_names skipped");
        return;
    }
    Dir d, out_dir;
    const Strings names = make_nasty_dir(d);
    const auto csv = run_cli("-q " + kFmtCsv + " -f " + q(d.str()));
    BOOST_REQUIRE_MESSAGE(csv.exit_code == 0, csv.all());
    const std::string f = write_temp(out_dir, "o.csv", csv.out);
    const std::string res = run_python(
        "import csv,sys,base64,json; r=list(csv.reader(open(sys.argv[1],newline=\"\",encoding=\"utf-8\"))); "
        "print(json.dumps([[len(x),x[2],base64.b64decode(x[3]).hex() if x[3] else \"\"] for x in r[1:]]+[len(r[0])]))", f);
    const JV v = must_parse(res);
    BOOST_REQUIRE_EQUAL(v.a.size(), names.size() + 1);
    BOOST_CHECK_EQUAL(v.a.back().s, std::to_string(kCsvColumns.size()));
    for (std::size_t i = 0; i < names.size(); ++i) {
        const JV& row = v.a[i];
        BOOST_CHECK_EQUAL(row.a[0].s, std::to_string(kCsvColumns.size())); // constant column count
        const std::string expected = d.str() + "/" + batch_detail::replace_invalid_utf8(names[i]);
        BOOST_CHECK_MESSAGE(row.a[1].s == expected, "name " << i);
        if (names[i] == "bad\xFF" "byte.bin") {
            std::string hex;
            for (const char c : d.str() + "/" + names[i]) {
                char buf[3];
                std::snprintf(buf, sizeof buf, "%02x", static_cast<unsigned char>(c));
                hex += buf;
            }
            BOOST_CHECK_EQUAL(row.a[2].s, hex);
        } else {
            BOOST_CHECK(row.a[2].s.empty());
        }
    }
}

BOOST_AUTO_TEST_CASE(python_json_name_round_trip_valid_utf8)
{
    if (!have_python()) {
        BOOST_TEST_MESSAGE("python3 not found: python_json_name_round_trip_valid_utf8 skipped");
        return;
    }
    Dir d, out_dir;
    const Strings names = make_nasty_dir(d);
    const auto json = run_cli("-q " + kFmtJson + " -f " + q(d.str()));
    BOOST_REQUIRE_MESSAGE(json.exit_code == 0, json.all());
    const std::string f = write_temp(out_dir, "o.json", json.out);
    // ensure_ascii output keeps the check independent of the terminal encoding.
    const std::string res = run_python(
        "import json,sys; d=json.load(open(sys.argv[1],encoding=\"utf-8\")); "
        "print(json.dumps([[x[\"path\"], x.get(\"path_b64\")] for x in d]))", f);
    const JV v = must_parse(res);
    BOOST_REQUIRE_EQUAL(v.a.size(), names.size());
    for (std::size_t i = 0; i < names.size(); ++i) {
        const std::string original = d.str() + "/" + names[i];
        bool valid = true;
        JsonReportRenderer::quote(original, &valid);
        if (valid) {
            BOOST_CHECK_EQUAL(v.a[i].a[0].s, original); // exact name recovered
            BOOST_CHECK(v.a[i].a[1].is_null());
        } else {
            BOOST_CHECK_EQUAL(v.a[i].a[0].s, batch_detail::replace_invalid_utf8(original)); // ruled: U+FFFD + path_b64
            BOOST_CHECK_EQUAL(base64_decode(v.a[i].a[1].s), original);
        }
    }
}

BOOST_AUTO_TEST_CASE(python_numbers_round_trip_exact)
{
    if (!have_python()) {
        BOOST_TEST_MESSAGE("python3 not found: python_numbers_round_trip_exact skipped");
        return;
    }
    Dir d, out_dir;
    d.file("n.bin", random_bytes(5000, kSeed + 99));
    const FileAnalysis a = analyze_file(d.path("n.bin"));
    BOOST_REQUIRE(a.status == ScanStatus::Ok);
    const Report rep = make_report(ReportSourceKind::File, d.path("n.bin"), classify(a.stats, a.format));
    const auto hex_of = [](double v) {
        std::uint64_t bits;
        std::memcpy(&bits, &v, sizeof bits);
        char buf[17];
        std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(bits));
        return std::string(buf);
    };
    // struct.pack("<d") of a little-endian host prints the bytes reversed relative to the integer hex: compare as ints.
    const std::string py = "import json,csv,struct,sys; p=sys.argv[1]; "
                           "bits=lambda x: format(struct.unpack(\"<Q\",struct.pack(\"<d\",x))[0],\"016x\"); ";
    const std::vector<double> expected = {rep.entropy, rep.chi_square, rep.chi_square_p_value, rep.mean, rep.serial_correlation, rep.confidence};
    const auto jsonl = run_cli("-q " + kFmtJsonl + " -f " + q(d.path("n.bin")));
    const auto csv = run_cli("-q " + kFmtCsv + " -f " + q(d.path("n.bin")));
    BOOST_REQUIRE_MESSAGE(jsonl.exit_code == 0 && csv.exit_code == 0, jsonl.all());
    const std::string jf = write_temp(out_dir, "n.jsonl", jsonl.out), cf = write_temp(out_dir, "n.csv", csv.out);
    const std::string j = run_python(py + "x=json.loads(open(p,encoding=\"utf-8\").readline()); "
                                          "print(\" \".join(bits(x[k]) for k in [\"entropy\",\"chi_square\",\"p_value\",\"mean\",\"serial_correlation\",\"confidence\"]))", jf);
    const std::string c = run_python(py + "r=list(csv.reader(open(p,newline=\"\",encoding=\"utf-8\")))[1]; "
                                          "print(\" \".join(bits(float(r[i])) for i in [8,9,10,11,12,14]))", cf);
    std::string want;
    for (const double v : expected) want += (want.empty() ? "" : " ") + hex_of(v);
    BOOST_CHECK_EQUAL(j, want + "\n");
    BOOST_CHECK_EQUAL(c, want + "\n");
}

#else // _WIN32

BOOST_AUTO_TEST_CASE(output_format_cli_tests_are_posix_only)
{
    BOOST_TEST_MESSAGE("05.2 process-level tests need POSIX (popen, special file names); skipped on Windows");
}

#endif // !_WIN32
