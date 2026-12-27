#pragma once
/// @file glob.h
/// @brief Hand-written, Boost-free glob matcher for `--include` / `--exclude` (story 05.1, ruling A6).
///
/// Dialect (documented in `--help` and README):
///  - `*` matches any run of characters except `/` (possibly empty); `?` matches one character except `/`;
///  - `[abc]`, `[a-c]`, `[!abc]` (`[^abc]` too) match one character except `/`; a `]` directly after the
///    `[` / `[!` is a literal; `\x` matches `x` literally (also inside a class);
///  - `**` is special only as a whole path segment: `**/` matches zero or more directories, a trailing
///    `**` matches anything including `/`; `**` inside a segment (`a**b`) behaves like `*`;
///  - matching is byte-wise and case-sensitive on every platform; a leading dot is not special
///    (`*` matches `.hidden`); `?` and classes match one *byte*, not one UTF-8 character;
///  - a pattern without `/` is matched against the file or directory *basename*; a pattern containing `/`
///    is matched against the path relative to the scan root, written with `/` on every platform.
///
/// Compilation validates the pattern (unterminated `[`, trailing `\`, reversed range, empty pattern) and
/// throws `BatchOptionError`. Matching is a linear-space dynamic programme: no exponential backtracking.

#include <entropy_calculator/batch_options.h>

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace entropy {

/// One compiled glob pattern. Value type; matching is const and thread-safe.
class GlobPattern {
public:
    /// Compile `pattern`. @throws BatchOptionError for an invalid pattern.
    static GlobPattern compile(const std::string& pattern)
    {
        GlobPattern g;
        g.source_ = pattern;
        if (pattern.empty()) throw BatchOptionError("invalid glob pattern '': pattern is empty");
        const auto bad = [&](const char* why) { return BatchOptionError("invalid glob pattern '" + pattern + "': " + why); };
        std::size_t i = 0;
        while (i < pattern.size()) {
            const char c = pattern[i];
            const bool segment_start = i == 0 || pattern[i - 1] == '/';
            if (c == '\\') {
                if (i + 1 >= pattern.size()) throw bad("trailing backslash");
                if (pattern[i + 1] == '/') g.has_slash_ = true;
                g.tokens_.push_back(Token::literal(pattern[i + 1]));
                i += 2;
            } else if (c == '?') {
                g.tokens_.push_back(Token{Kind::Any, 0, {}, false});
                ++i;
            } else if (c == '*') {
                std::size_t j = i;
                while (j < pattern.size() && pattern[j] == '*') ++j;
                const bool whole_segment = j - i >= 2 && segment_start;
                if (whole_segment && j < pattern.size() && pattern[j] == '/') {
                    g.tokens_.push_back(Token{Kind::GlobSlash, 0, {}, false});
                    i = j + 1;
                    g.has_slash_ = true;
                } else if (whole_segment && j == pattern.size()) {
                    g.tokens_.push_back(Token{Kind::CrossStar, 0, {}, false});
                    i = j;
                } else {
                    g.tokens_.push_back(Token{Kind::Star, 0, {}, false});
                    i = j;
                }
            } else if (c == '[') {
                i = g.parse_class(pattern, i, bad);
            } else {
                if (c == '/') g.has_slash_ = true;
                g.tokens_.push_back(Token::literal(c));
                ++i;
            }
        }
        return g;
    }

    /// True when the pattern contains a `/` and therefore matches the relative path, not the basename.
    bool matches_path() const noexcept { return has_slash_; }

    /// The pattern text as given.
    const std::string& source() const noexcept { return source_; }

    /// Match `text` completely (the whole string, not a substring).
    bool matches(std::string_view text) const
    {
        const std::size_t n = text.size();
        std::vector<char> cur(n + 1, 0), next(n + 1, 0);
        cur[0] = 1;
        for (const Token& t : tokens_) {
            std::fill(next.begin(), next.end(), 0);
            switch (t.kind) {
            case Kind::Literal:
                for (std::size_t j = 0; j < n; ++j) {
                    if (cur[j] && text[j] == t.ch) next[j + 1] = 1;
                }
                break;
            case Kind::Any:
                for (std::size_t j = 0; j < n; ++j) {
                    if (cur[j] && text[j] != '/') next[j + 1] = 1;
                }
                break;
            case Kind::Class:
                for (std::size_t j = 0; j < n; ++j) {
                    if (cur[j] && text[j] != '/' && t.class_matches(static_cast<unsigned char>(text[j]))) next[j + 1] = 1;
                }
                break;
            case Kind::Star:
                for (std::size_t j = 0; j <= n; ++j) {
                    if (cur[j]) next[j] = 1;
                    if (next[j] && j < n && text[j] != '/') next[j + 1] = 1;
                }
                break;
            case Kind::CrossStar: {
                bool seen = false;
                for (std::size_t j = 0; j <= n; ++j) {
                    seen = seen || cur[j];
                    next[j] = seen ? 1 : 0;
                }
                break;
            }
            case Kind::GlobSlash: {
                bool seen = false;
                for (std::size_t j = 0; j <= n; ++j) {
                    if (cur[j]) next[j] = 1; // zero directories
                    seen = seen || cur[j];
                    if (seen && j < n && text[j] == '/') next[j + 1] = 1; // one or more, ending in '/'
                }
                break;
            }
            }
            cur.swap(next);
        }
        return cur[n] != 0;
    }

private:
    enum class Kind { Literal, Any, Star, CrossStar, GlobSlash, Class };

    struct Token {
        Kind kind;
        char ch;
        std::vector<std::pair<unsigned char, unsigned char>> ranges; ///< inclusive byte ranges (Class)
        bool negate;
        static Token literal(char c) { return Token{Kind::Literal, c, {}, false}; }
        bool class_matches(unsigned char c) const
        {
            bool in = false;
            for (const auto& r : ranges) {
                if (c >= r.first && c <= r.second) {
                    in = true;
                    break;
                }
            }
            return in != negate;
        }
    };

    /// Parse the class starting at `pattern[open] == '['`; returns the index after the closing `]`.
    template <class Bad>
    std::size_t parse_class(const std::string& pattern, std::size_t open, const Bad& bad)
    {
        Token t{Kind::Class, 0, {}, false};
        std::size_t i = open + 1;
        if (i < pattern.size() && (pattern[i] == '!' || pattern[i] == '^')) {
            t.negate = true;
            ++i;
        }
        bool first = true;
        while (true) {
            if (i >= pattern.size()) throw bad("unterminated '['");
            char c = pattern[i];
            if (c == ']' && !first) {
                ++i;
                break;
            }
            first = false;
            if (c == '\\') {
                if (i + 1 >= pattern.size()) throw bad("unterminated '['");
                c = pattern[++i];
            }
            ++i;
            const auto lo = static_cast<unsigned char>(c);
            auto hi = lo;
            if (i + 1 < pattern.size() && pattern[i] == '-' && pattern[i + 1] != ']') {
                char e = pattern[i + 1];
                i += 2;
                if (e == '\\') {
                    if (i >= pattern.size()) throw bad("unterminated '['");
                    e = pattern[i++];
                }
                hi = static_cast<unsigned char>(e);
                if (hi < lo) throw bad("reversed range in '[...]'");
            }
            t.ranges.emplace_back(lo, hi);
        }
        tokens_.push_back(std::move(t));
        return i;
    }

    std::string source_;
    std::vector<Token> tokens_;
    bool has_slash_ = false;
};

/// A set of patterns of one kind (include or exclude); a path is matched when any pattern matches (OR).
class GlobSet {
public:
    GlobSet() = default;

    /// Compile every pattern. @throws BatchOptionError on the first invalid one.
    explicit GlobSet(const std::vector<std::string>& patterns)
    {
        for (const std::string& p : patterns) patterns_.push_back(GlobPattern::compile(p));
    }

    bool empty() const noexcept { return patterns_.empty(); }

    /// True when any pattern matches: slash-free patterns against `basename`, others against `relative_path`.
    bool matches(std::string_view basename, std::string_view relative_path) const
    {
        for (const GlobPattern& p : patterns_) {
            if (p.matches(p.matches_path() ? relative_path : basename)) return true;
        }
        return false;
    }

private:
    std::vector<GlobPattern> patterns_;
};

} // namespace entropy
