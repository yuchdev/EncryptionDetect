#pragma once
/// @file file_list.h
/// @brief Reader of `--files-from` path lists (story 05.1). Header-only, no Boost.
///
/// Format: one path per line, `\n` terminated (a missing final newline is fine). A single trailing `\r`
/// is stripped (CRLF lists); lines that are empty or contain only spaces/tabs are skipped; every other
/// byte of a line - including leading and trailing spaces - is part of the path and is passed to the
/// operating system unchanged (no UTF-8 requirement). A NUL byte anywhere is a usage error (there is no
/// `-z` mode); a path that contains a newline cannot be expressed and is read as two paths.

#include <entropy_calculator/batch_options.h>

#include <istream>
#include <iterator>
#include <string>
#include <vector>

namespace entropy {

/// Read all paths from `in`, in input order, duplicates kept.
/// @throws BatchOptionError when the stream contains a NUL byte.
inline std::vector<std::string> read_file_list(std::istream& in)
{
    const std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (data.find('\0') != std::string::npos) {
        throw BatchOptionError("--files-from: the list contains a NUL byte (NUL-separated lists are not supported)");
    }
    std::vector<std::string> paths;
    std::size_t pos = 0;
    while (pos < data.size()) {
        std::size_t eol = data.find('\n', pos);
        if (eol == std::string::npos) eol = data.size();
        std::string line = data.substr(pos, eol - pos);
        pos = eol + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.find_first_not_of(" \t") == std::string::npos) continue;
        paths.push_back(std::move(line));
    }
    return paths;
}

} // namespace entropy
