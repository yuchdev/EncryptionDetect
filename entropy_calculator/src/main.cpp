#include <entropy/shannon_entropy.h>
#include <entropy/file_scanner.h>
#include <entropy/block_entropy.h>
#include <entropy/region_summary.h>
#include <entropy_calculator/block_table.h>
#include <entropy_calculator/random_distributions.h>
#include <entropy_calculator/command_line_parser.h>
#include <entropy_calculator/progress.h>
#include <entropy_calculator/cancel_handler.h>
#include <entropy_calculator/report.h>
#include <entropy_calculator/report_renderer.h>
#include <entropy_calculator/report_scan.h>
#include <entropy_calculator/batch_fs.h>
#include <entropy_calculator/batch_options.h>
#include <entropy_calculator/batch_render.h>
#include <entropy_calculator/batch_row.h>
#include <entropy_calculator/batch_scan.h>
#include <entropy_calculator/batch_text.h>
#include <entropy_calculator/batch_walker.h>
#include <entropy_calculator/file_list.h>
#include <entropy_calculator/glob.h>
#include <entropy_calculator/report_text.h>
#include <entropy_calculator/stdin_scan.h>
#include <entropy/classifier.h>
#include <entropy/statistics.h>

#include <fstream>

#include <iostream>
#include <string>
#include <atomic>
#include <charconv>
#include <optional>
#include <vector>
#include <chrono>
#include <cmath>
#include <memory>
#include <utility>

using namespace std;
using namespace entropy;

namespace {
constexpr const char* VERSION = "0.0.3";
}

namespace {
/// Exit status after SIGINT/Ctrl+C (128 + SIGINT).
constexpr int EXIT_CANCELLED = 130;
}

static CommandLineParams& get_params()
{
    static CommandLineParams p;
    return p;
}

void usage_exit()
{
    cout << get_params().options_descript() << endl;
    exit(EXIT_SUCCESS);
}


void print_version_exit()
{
    cout << VERSION << endl;
    exit(EXIT_SUCCESS);
}

/// Write a finished report to stdout.
void print_report(const Report& report, ReportFormat format)
{
    const std::unique_ptr<ReportRenderer> renderer = make_report_renderer(format);
    const std::string text = renderer->render(report);
    std::cout.write(text.data(), static_cast<std::streamsize>(text.size()));
    std::cout.flush();
}

/// Exit status when at least one input item failed (ruling A2); usage errors are 1, cancel is 130.
constexpr int EXIT_ITEM_FAILED = 2;

/// `-f <file|directory>` and `--files-from <list>` (with or without `--blocks`): collect the work items, scan
/// them, render one row each in the selected `--format`.
/// Exit code: 130 cancelled, 2 when any row is an error, 0 otherwise. Usage errors throw `BatchOptionError`
/// / `ReportFormatError` (exit 1) before anything is scanned.
int run_file_sources(const CommandLineParams& params)
{
    const bool quiet = params.is_quiet();
    const std::unique_ptr<FileSystem> fs = make_boost_file_system();

    WalkOptions walk;
    walk.recursive = params.is_recursive();
    walk.include = GlobSet(params.include_globs());
    walk.exclude = GlobSet(params.exclude_globs());
    walk.max_size = params.max_size();
    walk.follow_symlinks = params.follow_symlinks();
    const WalkWarning warn = [](const std::string& message) {
        std::cerr << "Warning: " << TextReportRenderer::escape_for_terminal(message) << '\n';
    };

    std::vector<WorkItem> items;
    bool batch_source = false; // a directory or a list: results are rows, not a single report
    if (params.read_stdin()) {
        items.push_back(stdin_item()); // the stdin row always comes first (ruling A10)
    }
    if (!params.files_from().empty()) {
        batch_source = true;
        std::vector<std::string> paths;
        if (params.files_from() == "-") {
            std::cin.sync_with_stdio(false);
            paths = read_file_list(std::cin);
        } else {
            std::ifstream list(params.files_from(), std::ios::in | std::ios::binary);
            if (!list) {
                throw BatchOptionError("--files-from: cannot open list file '" + params.files_from() + "'");
            }
            paths = read_file_list(list);
        }
        if (paths.empty()) {
            std::cerr << "note: no input paths found in " << (params.files_from() == "-" ? "standard input" : "the list")
                      << '\n';
        }
        items.reserve(items.size() + paths.size());
        for (const std::string& p : paths) {
            items.push_back(classify_explicit_path(p, walk, *fs));
        }
    } else if (!params.read_stdin()) {
        const std::string& path = params.read_from_file();
        std::string ignored;
        if (fs->kind(path, true, ignored) == FileKind::Directory) {
            batch_source = true;
        } else if (params.is_recursive() || !params.include_globs().empty() || !params.exclude_globs().empty()) {
            throw BatchOptionError("--recursive, --include and --exclude need a directory, but '" +
                                   TextReportRenderer::escape_for_terminal(path) + "' is not a directory");
        }
    }
    const ReportFormat format = params.report_format();
    if (params.files_from().empty() && !params.read_stdin()) {
        if (batch_source) {
            items = walk_directory(params.read_from_file(), walk, *fs, warn);
        } else {
            items.push_back(classify_explicit_path(params.read_from_file(), walk, *fs));
        }
    }

    // Banner on stderr: stdout carries only the report(s).
    if (!quiet) {
        std::cerr << "Please patience, entropy calculation on big files takes a while...\n";
    }

    auto cancel = std::make_shared<std::atomic<bool>>(false);
    CancelHandler cancel_handler(*cancel);

    ConsoleProgress::Options progress_options;
    progress_options.quiet = quiet;
    std::unique_ptr<ConsoleProgress> progress;

    BatchScanConfig config;
    config.fs = fs.get();
    config.scan.cancel = cancel;
    config.jobs = params.jobs();
    if (items.size() == 1) {
        // Called once per chunk; the total is only known once the file is open (0 = a stream of unknown
        // length, e.g. stdin: bytes are shown instead of a percentage). A bar per file would only be noise
        // in a batch, so batches have none.
        config.scan.progress = [&](uint64_t done, uint64_t total) {
            if (!progress) {
                ConsoleProgress::Options o = progress_options;
                o.bytes_only = total == 0;
                progress = std::make_unique<ConsoleProgress>(total, std::cerr, o);
            }
            progress->update(done);
        };
    }

    if (params.is_blocks()) {
        BlocksScanConfig blocks;
        blocks.block = params.block_options();
        blocks.raw = params.is_raw();
        blocks.tolerance = params.tolerance();
        // json/jsonl rows carry the full report and classified regions; the text table needs neither.
        blocks.with_report = format != ReportFormat::Text;
        blocks.classify = format != ReportFormat::Text;
        config.blocks = blocks;
    }

    if (params.read_stdin()) {
        // One stream, read on this thread: the reader polls the cancel flag so Ctrl+C interrupts a blocked read.
        auto reader = std::make_shared<FdReader>(0, cancel);
        config.stdin_scan = [&config, &params, reader](bool& was_cancelled) {
            StdinScanSettings s;
            s.read = [reader](uint8_t* b, size_t n) { return (*reader)(b, n); };
            s.error_text = [reader] { return reader->last_error_text(); };
            s.scan = config.scan;
            s.max_size = params.max_size();
            s.blocks = config.blocks;
            return scan_stdin_row(s, was_cancelled);
        };
    }
    // stdout carries only the renderer's data; text-mode Error:/Skipped: lines go to stderr.
    const std::unique_ptr<BatchRenderer> renderer = make_batch_renderer(format, std::cout, std::cerr, items.size() > 1);
    renderer->begin();
    const BatchOutcome outcome = run_batch(items, config, [&](const BatchRow& row) { renderer->write(row); });
    renderer->end(outcome.cancelled);
    if (progress) {
        progress->finish();
    }
    if (outcome.cancelled) {
        std::cerr << "cancelled\n";
    }
    return batch_exit_code(outcome);
}

void calculate_sequence_entropy(const std::vector<uint8_t>& sequence, const std::string& description,
                                bool quiet, ReportFormat format)
{
    if (!quiet) {
        std::cerr << "Please patience, entropy calculation on big files takes a while...\n";
    }
    StatisticsAccumulator accumulator;
    accumulator.update(sequence.data(), sequence.size());
    // A generator has no file format; the hint lets a uniform source be called Random, not Encrypted.
    ClassifierOptions classifier_options;
    classifier_options.source = SourceHint::Generator;
    const Verdict verdict = classify(accumulator.finish(), std::nullopt, classifier_options);
    const Report report = make_report(ReportSourceKind::Generator, description, verdict);
    if (format == ReportFormat::Text) {
        print_report(report, format);
        return;
    }
    // Machine formats: the generator is a one-row batch (path = the description).
    const std::unique_ptr<BatchRenderer> renderer = make_batch_renderer(format, std::cout, std::cerr);
    renderer->begin();
    renderer->write(row_from_report(report));
    renderer->end(false);
}

/// Final stdout check: flush `std::cout` and, when it is in a failed/bad state (disk full, closed pipe, ...),
/// report it on stderr. Returns `code` unchanged for 1 (usage) and 130 (cancelled), otherwise 2 on failure.
int finish_stdout(int code)
{
    std::cout.flush();
    if (std::cout.fail()) {
        std::cerr << "Error: cannot write results\n";
        if (code == 1 || code == EXIT_CANCELLED) {
            return code;
        }
        return EXIT_ITEM_FAILED;
    }
    return code;
}

/// `0.5`, `128`, `1e-05`: shortest locale-independent text of a number for the Source line.
std::string plain_number(double v)
{
    char buf[64];
    const auto res = std::to_chars(buf, buf + sizeof buf, v);
    return std::string(buf, res.ptr);
}

int main(int argc, char* argv[]) {

    setlocale(0, "");

    if (argc == 1) {
        usage_exit();
    }

    try {
        get_params().read_params(argc, argv);
        const CommandLineParams& cmd_line_params = get_params();

        if (cmd_line_params.is_help()) {
            usage_exit();
        }

        if (cmd_line_params.is_version()) {
            print_version_exit();
        }

        if (!cmd_line_params.read_from_file().empty() || !cmd_line_params.files_from().empty() ||
            cmd_line_params.read_stdin()) {
            return finish_stdout(run_file_sources(cmd_line_params));
        }

        if (!cmd_line_params.random_distribution().empty()) {
            std::string distr = cmd_line_params.random_distribution();
            if (distr == "uniform" || distr == "linear") {
                if (distr == "linear") {
                    std::cerr << "Warning: 'linear' is deprecated, use 'uniform'\n";
                }
                size_t sequence_size = cmd_line_params.sequence_size();
                std::vector<uint8_t> random_sequence = generate_uniform_distribution(sequence_size);
                calculate_sequence_entropy(random_sequence, "uniform random generator", cmd_line_params.is_quiet(),
                                           cmd_line_params.report_format());
            }
            else if (distr == "normal") {
                size_t sequence_size = cmd_line_params.sequence_size();
                double mean = cmd_line_params.mean();
                double std_dev = cmd_line_params.std_deviation();
                if (!std::isfinite(mean) || !std::isfinite(std_dev) || !(std_dev > 0.0)) {
                    std::cerr << "Error: normal distribution needs a finite mean and a finite std-dev > 0\n";
                    return EXIT_FAILURE;
                }
                std::vector<uint8_t> random_sequence = entropy::generate_normal_distribution(sequence_size, mean, std_dev);
                calculate_sequence_entropy(random_sequence,
                                           "normal random generator (mean " + plain_number(mean) + ", std-dev " +
                                               plain_number(std_dev) + ")",
                                           cmd_line_params.is_quiet(), cmd_line_params.report_format());
            }
            else {
                usage_exit();
            }
            return finish_stdout(EXIT_SUCCESS);
        }

    }
    // boost::program_options exception reports
    // about wrong command line parameters usage
    catch (const boost::program_options::error& e) {
        cout << "Program option error: " << e.what() << endl;
        cout << get_params().options_descript() << endl;
        return EXIT_FAILURE; // usage error
    }
    catch (const entropy::scan_cancelled&) {
        std::cerr << "cancelled\n";
        return EXIT_CANCELLED;
    }
    catch (const entropy::BatchOptionError& e) {
        std::cerr << "Error: " << e.what() << '\n';
        return EXIT_FAILURE;
    }
    catch (const entropy::ReportFormatError& e) {
        std::cerr << "Error: " << e.what() << '\n';
        return EXIT_FAILURE;
    }
    catch (const entropy::BlocksOptionError& e) {
        std::cerr << "Error: " << e.what() << '\n';
        return EXIT_FAILURE;
    }
    catch (const std::exception& e) {
        cout << "General exception: " << e.what() << endl;
        return EXIT_FAILURE;
    }

    // Note: there is intentionally no bare-filename shortcut (`prog <file>`).
    // A lone positional argument is rejected by the option parser; use `-f`.
    return EXIT_SUCCESS;
}
