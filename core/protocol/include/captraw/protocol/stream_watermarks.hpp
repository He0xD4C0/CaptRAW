// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#ifndef CAPTRAW_PROTOCOL_STREAM_WATERMARKS_HPP
#define CAPTRAW_PROTOCOL_STREAM_WATERMARKS_HPP

#include "captraw/protocol/common.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>

namespace captraw::protocol {

// Result of StreamWatermarkTable::acceptIntent. Rejected calls never change
// the table and never throw; see docs/PROTOCOL-V2.md (stream watermarks).
enum class IntentAcceptStatus : std::uint8_t {
    Accepted = 0,
    // Candidate generation is <= the stream's current watermark. The watermark
    // is kept as is (an older/equal intent can never lower or replace it).
    Stale = 1,
    InvalidSessionId = 2,
    InvalidKind = 3,
    InvalidGeneration = 4,
    // Standard container allocation failed; no stream was modified.
    AllocationFailed = 5
};

// Shell/Core control-plane state for the per-(sessionId, kind) accepted
// generation watermark. Single-threaded, in-memory, no JSON and no I/O.
//
// Invariants:
//  - Every stored watermark is a valid generation (1 .. kMaxGeneration).
//  - acceptIntent succeeds iff the stream is new or candidate > watermark;
//    on success the watermark becomes candidate. It never decreases.
//  - shouldPublish is true iff the stream exists and watermark == generation.
//    Unknown session, unknown stream, stale/never-accepted generation and any
//    invalid argument return false.
class StreamWatermarkTable {
public:
    // Validates in this order: sessionId, kind, generation. Only a valid
    // candidate strictly greater than the stream's watermark (or the first
    // candidate of a new stream) is accepted. Otherwise Stale / Invalid* is
    // returned and the table is unchanged.
    [[nodiscard]] IntentAcceptStatus acceptIntent(const std::string& sessionId,
                                                  StreamKind kind,
                                                  std::int64_t generation);

    // true iff (sessionId, kind) has a watermark and it equals generation.
    // fit and detail are independent streams, so both can publish for the same
    // generation of one edit. Never throws.
    [[nodiscard]] bool shouldPublish(const std::string& sessionId,
                                     StreamKind kind,
                                     std::int64_t generation) const noexcept;

    // Writes the current watermark of (sessionId, kind) to outGeneration and
    // returns true when the stream exists. Returns false and leaves
    // outGeneration untouched for unknown/invalid stream or invalid kind.
    [[nodiscard]] bool watermark(const std::string& sessionId,
                                 StreamKind kind,
                                 std::int64_t& outGeneration) const noexcept;

    // Removes both streams (fit and detail) of sessionId. Returns the number of
    // removed watermarks: 0, 1 or 2. Unknown, empty or whitespace-only
    // sessionId removes nothing and returns 0. After a reset, the next valid
    // generation of either stream is accepted again as a first candidate.
    std::size_t resetSession(const std::string& sessionId) noexcept;

    // Removes every session and stream watermark.
    void clear() noexcept;

    // Number of sessions that currently have at least one stream watermark.
    [[nodiscard]] std::size_t sessionCount() const noexcept {
        return streams_.size();
    }

    // Number of existing (sessionId, kind) watermarks.
    [[nodiscard]] std::size_t streamCount() const noexcept;

private:
    struct SessionWatermarks {
        // Indexed by static_cast<std::size_t>(StreamKind). 0 means "this stream
        // has no accepted generation yet"; valid generations are always >= 1.
        std::array<std::int64_t, 2> byKind{{0, 0}};
    };

    std::map<std::string, SessionWatermarks> streams_;
};

}  // namespace captraw::protocol

#endif  // CAPTRAW_PROTOCOL_STREAM_WATERMARKS_HPP
