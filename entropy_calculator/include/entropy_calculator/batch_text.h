#pragma once
/// @file batch_text.h
/// @brief Text/JSON presentation of batch rows on stdout/stderr (story 05.1). Header-only.
///
/// `Ok` rows print the 04.6 report on `out` unchanged; an `Ok` row with `regions` (text `--blocks`, 0003)
/// prints the 0003 table instead (regions, or raw blocks). When the run has more than one row
/// (`separators == true`) every report is preceded by a `==> <path> <==` line and reports are separated
/// by one blank line (like `head`/`tail`); a single-row run is byte-identical to the 04.6 output.
/// `Error` and `Skipped` rows never touch `out`: they print one line each on `err`
/// (`Error: <message>` / `Skipped: <path>: <reason>[ (<n> bytes)]`). Control characters in paths are
/// escaped (terminal-injection guard).

#include <entropy_calculator/batch_row.h>
#include <entropy_calculator/block_table.h>
#include <entropy_calculator/report.h>
#include <entropy_calculator/report_renderer.h>
#include <entropy_calculator/report_text.h>

#include <memory>
#include <ostream>
#include <string>
#include <vector>

namespace entropy {

class BatchTextPrinter {
public:
    /// @param out         receives reports (stdout)
    /// @param err         receives error/skipped lines (stderr)
    /// @param format      renderer for `Ok` rows
    /// @param separators  print `==> path <==` headers (more than one row)
    BatchTextPrinter(std::ostream& out, std::ostream& err, ReportFormat format, bool separators)
        : out_(out), err_(err), renderer_(make_report_renderer(format)), separators_(separators)
    {}

    /// Print one finished row.
    void print(const BatchRow& row)
    {
        switch (row.status) {
        case RowStatus::Ok: {
            if (separators_) {
                if (printed_ != 0) out_ << '\n';
                out_ << "==> " << TextReportRenderer::escape_for_terminal(row.path) << " <==\n";
            }
            std::string text;
            if (row.regions) {
                std::vector<TableRow> table;
                table.reserve(row.regions->size());
                for (const Region& g : *row.regions) table.push_back({g.offset, g.length, g.mean, g.partial});
                text = render_table(table);
            } else if (row.report) {
                text = renderer_->render(*row.report);
            }
            out_.write(text.data(), static_cast<std::streamsize>(text.size()));
            out_.flush();
            ++printed_;
            break;
        }
        case RowStatus::Error:
            err_ << "Error: " << TextReportRenderer::escape_for_terminal(row.error) << '\n';
            break;
        case RowStatus::Skipped:
            err_ << "Skipped: " << TextReportRenderer::escape_for_terminal(row.path) << ": " << row.reason;
            if (row.size_bytes) err_ << " (" << *row.size_bytes << " bytes)";
            err_ << '\n';
            break;
        }
    }

private:
    std::ostream& out_;
    std::ostream& err_;
    std::unique_ptr<ReportRenderer> renderer_;
    bool separators_;
    std::size_t printed_ = 0;
};

} // namespace entropy
