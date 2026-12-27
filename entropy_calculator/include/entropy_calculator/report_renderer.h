#pragma once
/// @file report_renderer.h
/// @brief Factory from `ReportFormat` to its `ReportRenderer`. `Json` is the 04.6 per-report
///        object; `Jsonl`/`Csv` (05.2) render one report as a batch row. The CLI itself prints through
///        `make_batch_renderer` (batch_render.h).

#include <entropy_calculator/batch_format.h>
#include <entropy_calculator/report.h>
#include <entropy_calculator/report_json.h>
#include <entropy_calculator/report_text.h>

#include <memory>

namespace entropy {

/// Create the renderer for `format` (never null).
inline std::unique_ptr<ReportRenderer> make_report_renderer(ReportFormat format)
{
    switch (format) {
    case ReportFormat::Json: return std::make_unique<JsonReportRenderer>();
    case ReportFormat::Jsonl: return std::make_unique<JsonlReportRenderer>();
    case ReportFormat::Csv: return std::make_unique<CsvReportRenderer>();
    case ReportFormat::Text: break;
    }
    return std::make_unique<TextReportRenderer>();
}

} // namespace entropy
