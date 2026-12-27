#pragma once
/// @file batch_render.h
/// @brief Stream-level renderers of a batch run (story 05.2): `begin()`, one `write()` per row in `seq`
///        order, `end()`. This is the interface 05.3 (parallel reorder buffer) and 05.4 (stdin) feed.
///
/// Contract:
///  - `write()` is called with rows in ascending `seq`, from one thread at a time;
///  - every `write()` leaves the row fully written *and flushed* on the sink (so `jsonl` survives a crash and a
///    pipe reader sees line N before row N+1 is scanned);
///  - `end(cancelled)` is always called once, also after Ctrl+C: `json` still closes its `]`; no format prints
///    a "cancelled" marker (stderr carries that, the exit code is 130);
///  - only data goes to the data sink. The text renderer sends `Error:`/`Skipped:` lines to the diagnostics sink
///    (stderr); `json`/`jsonl`/`csv` carry errors and skips *in their rows* and write nothing else.
/// Renderers are stateful (the `json` array needs to know whether it already wrote an element) and not
/// copyable.

#include <entropy_calculator/batch_format.h>
#include <entropy_calculator/batch_row.h>
#include <entropy_calculator/batch_text.h>
#include <entropy_calculator/report.h>

#include <memory>
#include <ostream>
#include <string>

namespace entropy {

/// Streaming renderer of `BatchRow`s for one `--format`.
class BatchRenderer {
public:
    virtual ~BatchRenderer() = default;
    /// The `--format` value this renderer serves.
    virtual const char* name() const noexcept = 0;
    /// Start of output: csv header record. Call once before the first row.
    virtual void begin() = 0;
    /// Write and flush one finished row.
    virtual void write(const BatchRow& row) = 0;
    /// End of output (`json`: the closing `]`). `cancelled` is informational; the output is complete either way.
    virtual void end(bool cancelled) = 0;
};

/// `--format text`: the 04.6 report per file (with `==> path <==` separators when `separators`), the 0003
/// table for `--blocks` rows; `Error:`/`Skipped:` lines on `diagnostics`.
class TextBatchRenderer final : public BatchRenderer {
public:
    TextBatchRenderer(std::ostream& out, std::ostream& diagnostics, bool separators)
        : printer_(out, diagnostics, ReportFormat::Text, separators)
    {}
    const char* name() const noexcept override { return "text"; }
    void begin() override {}
    void write(const BatchRow& row) override { printer_.print(row); }
    void end(bool) override {}

private:
    BatchTextPrinter printer_;
};

/// `--format json`: ALWAYS one array (`[]` for no rows); one row object per line inside it.
class JsonBatchRenderer final : public BatchRenderer {
public:
    explicit JsonBatchRenderer(std::ostream& out) : out_(out) {}
    const char* name() const noexcept override { return "json"; }
    void begin() override {}
    void write(const BatchRow& row) override
    {
        out_ << (count_ == 0 ? "[\n" : ",\n") << row_to_json(row);
        out_.flush();
        ++count_;
    }
    void end(bool) override
    {
        out_ << (count_ == 0 ? "[]\n" : "\n]\n");
        out_.flush();
    }

private:
    std::ostream& out_;
    std::size_t count_ = 0;
};

/// `--format jsonl`: one row object per line, `\n` terminated, flushed per row.
class JsonlBatchRenderer final : public BatchRenderer {
public:
    explicit JsonlBatchRenderer(std::ostream& out) : out_(out) {}
    const char* name() const noexcept override { return "jsonl"; }
    void begin() override {}
    void write(const BatchRow& row) override
    {
        out_ << row_to_json(row) << '\n';
        out_.flush();
    }
    void end(bool) override { out_.flush(); }

private:
    std::ostream& out_;
};

/// `--format csv`: header record, then one RFC 4180 record per row (CRLF), flushed per row.
class CsvBatchRenderer final : public BatchRenderer {
public:
    explicit CsvBatchRenderer(std::ostream& out) : out_(out) {}
    const char* name() const noexcept override { return "csv"; }
    void begin() override
    {
        out_ << csv_header();
        out_.flush();
    }
    void write(const BatchRow& row) override
    {
        out_ << row_to_csv(row);
        out_.flush();
    }
    void end(bool) override { out_.flush(); }

private:
    std::ostream& out_;
};

/// Create the batch renderer for `format` (never null).
/// @param out         data sink (stdout)
/// @param diagnostics sink of text-mode `Error:`/`Skipped:` lines (stderr)
/// @param separators  text only: print `==> path <==` headers (more than one row)
inline std::unique_ptr<BatchRenderer> make_batch_renderer(ReportFormat format, std::ostream& out,
                                                          std::ostream& diagnostics, bool separators = false)
{
    switch (format) {
    case ReportFormat::Json: return std::make_unique<JsonBatchRenderer>(out);
    case ReportFormat::Jsonl: return std::make_unique<JsonlBatchRenderer>(out);
    case ReportFormat::Csv: return std::make_unique<CsvBatchRenderer>(out);
    case ReportFormat::Text: break;
    }
    return std::make_unique<TextBatchRenderer>(out, diagnostics, separators);
}

} // namespace entropy
