// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Bounded JSON Lines framing helpers for the Core v2 control plane. The
// transport contract is one UTF-8 JSON object per LF-terminated line; this
// layer only frames bytes and never parses JSON or performs I/O side effects
// beyond the caller-supplied std::istream / std::ostream.
#ifndef CAPTRAW_RPC_JSONL_TRANSPORT_HPP
#define CAPTRAW_RPC_JSONL_TRANSPORT_HPP

#include <cstddef>
#include <cstdint>
#include <istream>
#include <ostream>
#include <string>
#include <string_view>

namespace captraw::rpc {

// 16 MiB of payload bytes per line (the terminating LF is not counted). This
// is a transport safety limit, not a PROTOCOL-V2 schema limit; configure a
// smaller bound only when the embedding transport has stricter limits.
inline constexpr std::size_t kDefaultMaxJsonLineBytes = 16u * 1024u * 1024u;

enum class JsonlReadStatus : std::uint8_t {
    Line,        // Complete LF-terminated line in line (LF stripped; CR kept).
    TooLong,     // Line exceeded max bytes; bytes drained through LF (or EOF).
    Unterminated, // EOF with trailing bytes and no terminating LF; dropped.
    IoError,     // Stream bad(), or fail() without eof() (e.g. host failbit).
    Eof          // Clean end of stream with no pending bytes.
};

struct JsonlReadResult {
    JsonlReadStatus status = JsonlReadStatus::Eof;
    // Non-empty payload only for status == Line. Empty for all other statuses,
    // including a truncated tail (callers must never dispatch a partial line).
    // After TooLong/Unterminated/IoError the string is empty but may retain
    // its allocated capacity until this result is destroyed or reassigned.
    std::string line;
    // Payload bytes observed before LF (or before EOF for Unterminated/Eof).
    // For Line this equals line.size().
    std::size_t lineBytes = 0;
};

class JsonlLineReader {
public:
    explicit JsonlLineReader(std::size_t maxLineBytes = kDefaultMaxJsonLineBytes) noexcept
        : maxLineBytes_(maxLineBytes) {}

    [[nodiscard]] std::size_t maxLineBytes() const noexcept {
        return maxLineBytes_;
    }

    // Reads one logical line. LF is the only delimiter and is stripped; a CR
    // before LF remains part of line so the JSON codec (which accepts JSON
    // whitespace) can decide whether CRLF is valid. An overlong line is drained
    // through its LF and reported as TooLong; bytes after that LF belong to the
    // next read. EOF without LF never yields a Line.
    [[nodiscard]] JsonlReadResult readLine(std::istream& input);

private:
    std::size_t maxLineBytes_;
};

// Writes one compact line followed by LF. Rejects a payload containing raw LF
// or CR (returns false without writing anything); JSON strings must escape
// them. Does not flush. A write failure can occur after a partial payload (or
// after the payload but before LF); returns false then and does not retry.
// Streams with an exception mask may throw ios_base::failure instead.
[[nodiscard]] bool writeJsonlLine(std::ostream& output, std::string_view line);

} // namespace captraw::rpc

#endif // CAPTRAW_RPC_JSONL_TRANSPORT_HPP
