#pragma once

// Header-only console progress indicator for the CLI.
// Writes to a caller-supplied stream (stderr in production) so stdout stays
// clean for machine-readable output. No Boost dependency.

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <ostream>
#include <string>
#include <utility>

#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif

namespace entropy {

/// @brief True when the process' stderr is attached to an interactive terminal.
inline bool stderr_is_tty()
{
#if defined(_WIN32)
    return _isatty(_fileno(stderr)) != 0;
#else
    return ::isatty(fileno(stderr)) != 0;
#endif
}

/**
 * @brief Throttled percentage progress printer.
 *
 * Progress is shown only when not `quiet` and the injected TTY predicate
 * returns true; otherwise every call is a no-op. Output is rewritten in place
 * with '\r' at most once per `interval` (default 100 ms), plus a final 100%
 * emission when `current >= total`. The clock, stream and TTY predicate are
 * injectable so behaviour is testable without real time or a real terminal.
 * The stream is only observed and must outlive this object.
 */
class ConsoleProgress {
public:
    using steady_clock_t = std::chrono::steady_clock;
    using time_point = steady_clock_t::time_point;

    /// Construction options; every member has a production default.
    struct Options {
        bool quiet = false;                                      ///< --quiet: never print
        std::function<bool()> is_tty = &stderr_is_tty;           ///< TTY predicate for the target stream
        std::function<time_point()> now = [] { return steady_clock_t::now(); }; ///< time source
        std::chrono::milliseconds interval{100};                 ///< minimum gap between emissions
        /// Unknown total (streams, 05.4): show `Progress: 1,048,576 bytes` instead of a percentage; the
        /// `total` constructor argument is ignored (conventionally 0) and a final line is printed by finish().
        bool bytes_only = false;
    };

    /// @param total number of work units (0 disables output)
    /// @param out   stream receiving progress text (non-owning)
    ConsoleProgress(std::uintmax_t total, std::ostream& out)
        : ConsoleProgress(total, out, Options())
    {}

    /// @param options quiet flag, TTY predicate, clock and interval
    ConsoleProgress(std::uintmax_t total, std::ostream& out, Options options)
        : total_(total), out_(out), opts_(std::move(options))
    {
        enabled_ = !opts_.quiet && (total_ != 0 || opts_.bytes_only) && opts_.is_tty && opts_.is_tty();
    }

    ConsoleProgress(const ConsoleProgress&) = delete;
    ConsoleProgress& operator=(const ConsoleProgress&) = delete;

    /// @brief True when output is actually produced.
    bool enabled() const { return enabled_; }

    /// @brief Report absolute progress (0..total). Emits at most once per interval.
    void update(std::uintmax_t current)
    {
        if (!enabled_ || finished_) {
            return;
        }
        if (opts_.bytes_only) {
            last_bytes_ = current;
            const time_point t = opts_.now();
            if (emitted_ && (t - last_emit_) < opts_.interval) {
                return;
            }
            emit_bytes(current, t);
            return;
        }
        if (current >= total_) {
            emit(100);
            finished_ = true;
            return;
        }
        const time_point t = opts_.now();
        if (emitted_ && (t - last_emit_) < opts_.interval) {
            return;
        }
        const int percent = static_cast<int>(static_cast<long double>(current) * 100.0L / total_);
        if (emitted_ && percent == last_percent_) {
            return;
        }
        emit(percent, t);
    }

    /// @brief Terminate the progress line (newline) if anything was printed. Idempotent.
    void finish()
    {
        if (enabled_ && opts_.bytes_only && emitted_ && last_bytes_ != emitted_bytes_) {
            emit_bytes(last_bytes_, opts_.now()); // the throttle may have swallowed the final value
        }
        if (enabled_ && emitted_ && !newline_written_) {
            out_ << '\n';
            out_.flush();
            newline_written_ = true;
        }
    }

private:
    /// `1048576` -> `1,048,576` (fixed separator, independent of the locale).
    static std::string group_digits(std::uintmax_t v)
    {
        std::string s = std::to_string(v);
        for (std::size_t i = s.size(); i > 3; i -= 3) {
            s.insert(i - 3, ",");
        }
        return s;
    }

    void emit_bytes(std::uintmax_t bytes, time_point t)
    {
        out_ << "\rProgress: " << group_digits(bytes) << " bytes";
        out_.flush();
        emitted_ = true;
        last_emit_ = t;
        emitted_bytes_ = bytes;
    }

    void emit(int percent) { emit(percent, opts_.now()); }

    void emit(int percent, time_point t)
    {
        out_ << "\rProgress: " << percent << '%';
        out_.flush();
        emitted_ = true;
        last_emit_ = t;
        last_percent_ = percent;
    }

    std::uintmax_t total_;
    std::ostream& out_;
    Options opts_;
    bool enabled_ = false;
    bool emitted_ = false;
    bool finished_ = false;
    bool newline_written_ = false;
    int last_percent_ = -1;
    std::uintmax_t last_bytes_ = 0;      ///< bytes mode: latest value seen
    std::uintmax_t emitted_bytes_ = 0;   ///< bytes mode: latest value printed
    time_point last_emit_{};
};

} // namespace entropy
