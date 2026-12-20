// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/rpc/jsonl_transport.hpp"

#include <limits>

namespace captraw::rpc {

JsonlReadResult JsonlLineReader::readLine(std::istream& input) {
    JsonlReadResult result;
    bool exceeded = false;
    std::size_t seen = 0;
    char ch = 0;
    while (input.get(ch)) {
        if (ch == '\n') {
            result.lineBytes = seen;
            if (exceeded) {
                result.line.clear();
                result.status = JsonlReadStatus::TooLong;
            } else {
                result.status = JsonlReadStatus::Line;
            }
            return result;
        }
        ++seen;
        if (exceeded) {
            continue;
        }
        if (result.line.size() >= maxLineBytes_) {
            exceeded = true;
            result.line.clear();
            continue;
        }
        result.line.push_back(ch);
    }

    result.lineBytes = seen;
    result.line.clear();
    if (input.bad()) {
        result.status = JsonlReadStatus::IoError;
    } else if (input.fail() && !input.eof()) {
        // failbit without eof/bad (for example a host-preset failbit) is not a
        // clean end of input; never silently treat pending bytes as Eof.
        result.status = JsonlReadStatus::IoError;
    } else if (exceeded) {
        result.status = JsonlReadStatus::TooLong;
    } else if (seen != 0) {
        result.status = JsonlReadStatus::Unterminated;
    } else {
        result.status = JsonlReadStatus::Eof;
    }
    return result;
}

bool writeJsonlLine(std::ostream& output, std::string_view line) {
    if (line.find_first_of("\n\r") != std::string_view::npos) {
        return false;
    }
    if (line.size() > static_cast<std::size_t>(std::numeric_limits<std::streamsize>::max())) {
        return false;
    }
    output.write(line.data(), static_cast<std::streamsize>(line.size()));
    if (!output) {
        return false;
    }
    output.put('\n');
    return static_cast<bool>(output);
}

} // namespace captraw::rpc
