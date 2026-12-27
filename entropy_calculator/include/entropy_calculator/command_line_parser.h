#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>
#include <boost/program_options.hpp>

#include <entropy/block_entropy.h>
#include <entropy/region_summary.h>
#include <entropy_calculator/batch_options.h>
#include <entropy_calculator/size_parser.h>
#include <entropy_calculator/report.h>

// The header contains command-line parser
// It uses Boost.ProgramOptions

namespace entropy {

/// @brief Storage for all passed and default command-line params
class CommandLineParams {
public:

    /**@brief Should have a constructor by default */
    CommandLineParams();

    /**@brief Parse raw command-line parameters */
    void read_params(int argc, char* argv[]);

    /**@brief Set some logical param */
    void set_flag(const boost::program_options::variables_map& vm, bool& flag, const char* str);

    /**@brief Parse and validate the --blocks option family (throws BlocksOptionError) */
    void read_blocks_params(const boost::program_options::variables_map& vm);

    /**@brief Parse and validate the batch options --max-size/--include/--exclude/-R/... (throws BatchOptionError) */
    void read_batch_params(const boost::program_options::variables_map& vm);

    /**@brief Get available options list*/
    boost::program_options::options_description& options_descript(){ return cmd_options_description; }

    // Accessors

    bool is_help() const{
        return _help;
    }

    bool is_version() const {
        return _version;
    }

    /// True when --quiet/-q was given (suppress progress output)
    bool is_quiet() const {
        return _quiet;
    }

    const std::string& read_from_file() const {
        return _from_file;
    }

    /// True when `-` (standard input) was given as the input path (05.4)
    bool read_stdin() const {
        return _stdin;
    }

    /// `--files-from <list>` value (`-` = standard input); empty when not given
    const std::string& files_from() const {
        return _files_from;
    }

    /// True when --recursive/-R was given
    bool is_recursive() const {
        return _recursive;
    }

    /// `--include` globs in command-line order
    const std::vector<std::string>& include_globs() const {
        return _include;
    }

    /// `--exclude` globs in command-line order
    const std::vector<std::string>& exclude_globs() const {
        return _exclude;
    }

    /// `--max-size` in bytes (inclusive limit), if given
    const std::optional<std::uint64_t>& max_size() const {
        return _max_size;
    }

    /// True when --follow-symlinks was given
    bool follow_symlinks() const {
        return _follow_symlinks;
    }

    /// `--jobs` value as parsed: 0 = automatic (also when the option is absent); clamped later by `resolve_jobs`
    std::uint64_t jobs() const {
        return _jobs;
    }

    /// True when --format was given explicitly (not the default)
    bool format_given() const {
        return _format_given;
    }

    const std::string& random_distribution() const {
        return _random_distribution;
    }

    double mean() const {
        return _mean;
    }

    double std_deviation() const {
        return _stddev;
    }

    size_t sequence_size() const {
        return _sequence_size;
    }

    /// True when --blocks was given (block-entropy mode; requires -f)
    bool is_blocks() const {
        return _blocks_size != 0;
    }

    /// Block/stride sizes for the library; stride defaults to the block size. Only meaningful if is_blocks().
    BlockOptions block_options() const {
        BlockOptions o;
        o.block_size = _blocks_size;
        o.stride = _stride_size != 0 ? _stride_size : _blocks_size;
        return o;
    }

    /// True when --raw was given (print every block instead of regions)
    bool is_raw() const {
        return _raw;
    }

    /// Region merge tolerance in bits (default 0.25)
    double tolerance() const {
        return _tolerance;
    }

    /// Report format selected with --format (default text)
    ReportFormat report_format() const {
        return _format;
    }

private:

    /// --files-from value
    std::string _files_from;

    /// `-` given as the input path
    bool _stdin = false;

    /// --recursive
    bool _recursive = false;

    /// --include / --exclude globs
    std::vector<std::string> _include, _exclude;

    /// Raw --max-size text and its parsed value
    std::string _max_size_text;
    std::optional<std::uint64_t> _max_size;

    /// Raw --jobs text and its parsed value (0 = automatic)
    std::string _jobs_text;
    std::uint64_t _jobs = 0;

    /// --follow-symlinks
    bool _follow_symlinks = false;

    /// --format was given on the command line
    bool _format_given = false;

    /// --format value
    ReportFormat _format = ReportFormat::Text;

    /// Raw --format text (default "text")
    std::string _format_text = "text";

    /// --blocks value in bytes; 0 = not given
    size_t _blocks_size = 0;

    /// --stride value in bytes; 0 = not given (defaults to the block size)
    size_t _stride_size = 0;

    /// --raw
    bool _raw = false;

    /// --tolerance value, bits
    double _tolerance = kDefaultRegionTolerance;

    /// Raw (unparsed) values of the size/tolerance options; parsed and validated in read_params()
    std::string _blocks_text, _stride_text, _tolerance_text;


    /// Show help
    bool _help = false;

    /// Show version
    bool _version = false;

    /// Suppress progress output
    bool _quiet = false;

    /// Read file
    std::string _from_file;

    /// Mean
    double _mean = 0.;

    /// Standard deviation
    double _stddev = 0.;

    /// Generates sequence size
    size_t _sequence_size = 0;

    /// Generate sequence from random generator with provided distribution
    std::string _random_distribution;

    /// Command-line params description
    boost::program_options::options_description cmd_options_description;
};

} // namespace entropy
