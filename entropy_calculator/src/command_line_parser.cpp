#include <entropy_calculator/command_line_parser.h>
#include <entropy_calculator/glob.h>

#include <string>
#include <list>
#include <iostream>
#include <algorithm>

using namespace entropy;
namespace po = boost::program_options;
using std::string;

CommandLineParams::CommandLineParams() : cmd_options_description(
    "Shannon-entropy utility console has the following options\n"
    "  -                      (argument, not an option) read standard input in binary mode, streamed without a temporary file;\n"
    "                         the row path is '-' (a file named '-' is written ./-). Works with --blocks and every output format;\n"
    "                         progress shows bytes processed (no percentage, total unknown) on stderr unless --quiet;\n"
    "                         --max-size stops after N+1 bytes (skipped row); combines only with --files-from <list>\n"
    "                         (stdin row first), not with -f, -r, -R, --include, --exclude, --files-from - or a second '-'")
{}

void CommandLineParams::read_params(int argc, char* argv[])
{
    cmd_options_description.add_options()
        ("help,h", "Print usage")
        ("version,v", "Print version")
        ("quiet,q", "Suppress progress output (progress is also hidden when stderr is not a terminal)")
        ("from-file,f", po::value<string>(&_from_file), "Get a file or a directory as an information source (default option); a directory scans its direct files, add -R for the whole tree")
        ("files-from", po::value<string>(&_files_from), "Read newline-separated file paths from <list> ('-' = standard input), one result per line in input order (CRLF accepted, blank lines skipped, no NUL/newline in names)")
        ("recursive,R", "Descend into sub-directories of the directory given with -f")
        ("include", po::value<std::vector<string>>(&_include), "Scan only files matching <glob> (repeatable, OR-ed; with -f <directory>). Glob: * ? [a-c] [!a] \\x, ** as a whole path segment; a pattern without / matches the file name, one with / the path relative to the directory; case-sensitive")
        ("exclude", po::value<std::vector<string>>(&_exclude), "Skip files and directories matching <glob> (repeatable; same syntax; wins over --include; a matching directory is not entered)")
        ("max-size", po::value<string>(&_max_size_text), "Do not scan files larger than <bytes> (inclusive; optional k/m/g suffix, powers of 1024); they get a 'skipped' result (reason exceeds-max-size)")
        ("follow-symlinks", "Follow symbolic links while walking a directory (default: links are skipped); loops are detected")
        ("jobs,j", po::value<string>(&_jobs_text), "Worker threads for scanning many files in parallel (default and 0: number of CPU cores; at most 256 and at most one per file); a file is never split; output is identical for every value")
        ("random-distribution,r", po::value<string>(&_random_distribution), "Get a random distribution as information source [uniform|normal] (linear is a deprecated alias of uniform)")
        ("sequence-size,s", po::value<size_t>(&_sequence_size), "Size of the generated sequence (only if --random-distribution selected)")
        ("mean,m", po::value<double>(&_mean)->default_value(0.), "Mean for distribution, in byte units 0..255 (only for normal)")
        ("std-dev,d", po::value<double>(&_stddev)->default_value(1.0), "Standard deviation for distribution, in byte units (only for normal)")
        ("blocks", po::value<string>(&_blocks_text), "Block-entropy mode (requires -f): print entropy per region of similar blocks; <size> is bytes with optional k/m suffix (powers of 1024), e.g. 4096 or 64k")
        ("stride", po::value<string>(&_stride_text), "Distance between block starts, same size syntax (only with --blocks; default: the block size)")
        ("raw", "Print every block instead of merged regions (only with --blocks)")
        ("format", po::value<string>(&_format_text)->default_value("text"), "Output format: text, json (always one array, even for one file), jsonl (one object per line) or csv (RFC 4180, CRLF); schema in docs/output_schema.md. json/jsonl nest 'regions' with --blocks; csv cannot be combined with --blocks")
        ("tolerance", po::value<string>(&_tolerance_text), "Region merge tolerance in bits, finite and >= 0 (only with --blocks; default 0.25; not with --raw)");

    // command line params processing
    po::variables_map cmd_variables_map;
    // Stray positional arguments (e.g. a bare filename) are not silently
    // ignored: there is no bare-filename shortcut, use -f.
    po::parsed_options parsed = po::command_line_parser(argc, argv).options(cmd_options_description).run();
    bool files_from_stdin = false;
    for (const auto& opt : parsed.options) {
        if (opt.string_key == "files-from" && !opt.value.empty() && opt.value.front() == "-") files_from_stdin = true;
    }
    for (const auto& opt : parsed.options) {
        if (opt.string_key.empty() && !opt.value.empty() && opt.value.front() == "-") {
            if (files_from_stdin) {
                throw BatchOptionError("'-' (standard input) cannot be combined with --files-from -: both would read standard input");
            }
            if (_stdin) {
                throw BatchOptionError("'-' (standard input) given twice: both would read standard input");
            }
            _stdin = true;
            continue;
        }
        if (opt.string_key.empty()) {
            throw po::invalid_command_line_syntax(po::invalid_command_line_syntax::extra_parameter,
                opt.value.empty() ? std::string() : opt.value.front());
        }
    }
    // The `-` argument is handled here, not by boost's store().
    parsed.options.erase(std::remove_if(parsed.options.begin(), parsed.options.end(),
        [](const po::option& o) { return o.string_key.empty(); }), parsed.options.end());
    po::store(parsed, cmd_variables_map);
    po::notify(cmd_variables_map);

    set_flag(cmd_variables_map, _help, "help");
    set_flag(cmd_variables_map, _version, "version");
    set_flag(cmd_variables_map, _quiet, "quiet");
    set_flag(cmd_variables_map, _recursive, "recursive");
    set_flag(cmd_variables_map, _follow_symlinks, "follow-symlinks");
    _format_given = !cmd_variables_map["format"].defaulted();

    if (_stdin && !_help && !_version) {
        // '-' is one input source; it only combines with --files-from <list> (stdin row first).
        if (!_from_file.empty()) {
            throw BatchOptionError("'-' (standard input) cannot be combined with -f: choose one input (a file named '-' is written ./-)");
        }
        if (!_random_distribution.empty()) {
            throw BatchOptionError("'-' (standard input) cannot be combined with --random-distribution");
        }
        if (_recursive || !_include.empty() || !_exclude.empty() || _follow_symlinks) {
            throw BatchOptionError("--recursive, --include, --exclude and --follow-symlinks need a directory and cannot be used with '-' (standard input)");
        }
    }

    // do not check debug flags! --quiet is a modifier, not a mode: it is
    // deliberately absent from this list so it combines with any mode.
    std::list<bool> mutually_exclusives = { _help, _version, !_from_file.empty(), !_random_distribution.empty(),
                                            !_files_from.empty() };
    size_t options_count = std::count(mutually_exclusives.begin(), mutually_exclusives.end(), true);
    if (options_count > 1) {
        throw std::logic_error("Incompatible command line parameters set, use only one");
    }

    _format = parse_report_format(_format_text);
    read_batch_params(cmd_variables_map);
    read_blocks_params(cmd_variables_map);
    if (is_blocks() && !_help && !_version && _format == ReportFormat::Csv) {
        throw ReportFormatError("--format csv cannot be combined with --blocks (regions do not fit a flat table; use json or jsonl)");
    }
    std::list<bool> must_be_together = { !_random_distribution.empty(), _sequence_size ? true : false };
    options_count = std::count(must_be_together.begin(), must_be_together.end(), true);
    if ((options_count) && (options_count != 2)) {
        throw std::logic_error("Sequence size required: --random-distribution and --sequence-size must be used together");
    }
}

/**@brief Parse and validate the batch options (story 05.1) */
void CommandLineParams::read_batch_params(const po::variables_map& vm)
{
    // Values are parsed first so malformed sizes and globs are always reported.
    if (vm.count("max-size")) {
        _max_size = parse_max_size(_max_size_text);
    }
    (void)GlobSet(_include);
    (void)GlobSet(_exclude);
    if (vm.count("jobs")) {
        _jobs = parse_jobs(_jobs_text);
    }
    if (_help || _version) {
        return;
    }
    if ((_recursive || !_include.empty() || !_exclude.empty()) && _from_file.empty()) {
        throw BatchOptionError("--recursive, --include and --exclude need a directory given with -f <directory>");
    }
    if ((_max_size || _follow_symlinks) && _from_file.empty() && _files_from.empty() && !_stdin) {
        throw BatchOptionError("--max-size and --follow-symlinks need -f <file|directory>, --files-from <list> or '-' (standard input; --max-size only)");
    }
}

/**@brief Parse and validate --blocks/--stride/--raw/--tolerance */
void CommandLineParams::read_blocks_params(const po::variables_map& cmd_variables_map)
{
    // --blocks family (story 03.3). Values are parsed first so malformed sizes are always reported.
    const bool has_blocks = cmd_variables_map.count("blocks") != 0;
    const bool has_stride = cmd_variables_map.count("stride") != 0;
    const bool has_tolerance = cmd_variables_map.count("tolerance") != 0;
    const bool has_raw = cmd_variables_map.count("raw") != 0;
    if (has_blocks) {
        _blocks_size = parse_size(_blocks_text, "--blocks");
    }
    if (has_stride) {
        _stride_size = parse_size(_stride_text, "--stride");
    }
    if (has_tolerance) {
        _tolerance = parse_tolerance(_tolerance_text);
    }
    _raw = has_raw;

    if (_help || _version) {
        return;
    }
    if (!has_blocks) {
        if (has_stride || has_raw || has_tolerance) {
            throw BlocksOptionError("--stride, --raw and --tolerance require --blocks");
        }
        return;
    }
    if (!_random_distribution.empty()) {
        throw BlocksOptionError("--blocks requires -f <file> and cannot be combined with --random-distribution");
    }
    if (_from_file.empty() && _files_from.empty() && !_stdin) {
        throw BlocksOptionError("--blocks requires -f <file>, - (standard input) or --files-from <list>");
    }
    if (_stdin && _format != ReportFormat::Text && _format != ReportFormat::Csv && _stride_size != 0 &&
        _stride_size != _blocks_size) {
        throw BlocksOptionError("--blocks on standard input with --format json/jsonl needs --stride equal to the block size "
                                "(regions are classified in the single pass over the stream)");
    }
    if (has_raw && has_tolerance) {
        throw BlocksOptionError("--raw prints every block and cannot be combined with --tolerance");
    }
}

/**@brief Set some logical param */
void CommandLineParams::set_flag(const po::variables_map& vm, bool& flag, const char* str)
{
    if (vm.count(str)) {
        flag = true;
    }
}
