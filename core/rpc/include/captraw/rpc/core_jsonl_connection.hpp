// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Stepwise JSON Lines connection over caller-owned streams. It binds the
// bounded framing helpers to a CoreControlPlane: each call consumes at most
// one input line and writes at most one response line. The host can publish
// terminal event lines between calls through writeEvent().
#ifndef CAPTRAW_RPC_CORE_JSONL_CONNECTION_HPP
#define CAPTRAW_RPC_CORE_JSONL_CONNECTION_HPP

#include "captraw/rpc/core_control_plane.hpp"
#include "captraw/rpc/jsonl_transport.hpp"

#include <cstddef>
#include <cstdint>
#include <istream>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace captraw::rpc {

enum class JsonlConnectionStatus : std::uint8_t {
    ResponseWritten = 0,  // Complete request line handled; one response written.
    TooLongRejected = 1,   // Overlong line drained; parse_error envelope written.
    Unterminated = 2,      // EOF after partial bytes; nothing written or dispatched.
    IoError = 3,           // Input stream bad state; nothing written or dispatched.
    Eof = 4,               // Clean end of input; nothing written.
    WriteFailed = 5        // Output stream failed; no further status detail.
};

struct JsonlStepResult {
    JsonlConnectionStatus status = JsonlConnectionStatus::Eof;
    // Bytes observed for the attempted line (same meaning as JsonlReadResult;
    // 0 for clean Eof / immediate IoError).
    std::size_t lineBytes = 0;
};

struct JsonlEventFlushResult {
    std::size_t eventsWritten = 0;
    bool writeFailed = false;
};

class CoreJsonlConnection {
public:
    CoreJsonlConnection(CoreControlPlane& plane, std::istream& input, std::ostream& output,
                        std::size_t maxLineBytes = kDefaultMaxJsonLineBytes)
        : plane_(plane), input_(input), output_(output), reader_(maxLineBytes) {}
    ~CoreJsonlConnection() = default;
    CoreJsonlConnection(const CoreJsonlConnection&) = delete;
    CoreJsonlConnection& operator=(const CoreJsonlConnection&) = delete;
    CoreJsonlConnection(CoreJsonlConnection&&) = delete;
    CoreJsonlConnection& operator=(CoreJsonlConnection&&) = delete;

    [[nodiscard]] CoreControlPlane& plane() noexcept {
        return plane_;
    }
    [[nodiscard]] std::istream& input() noexcept {
        return input_;
    }
    [[nodiscard]] std::ostream& output() noexcept {
        return output_;
    }

    // Reads one bounded line:
    //  - Line: forwards plane.handleLine(line, accepted), writes the response
    //    line (id echoes from the codec/dispatcher) or returns WriteFailed.
    //    An empty line is still a line and is handled/answered as parse_error.
    //  - TooLong: drains through LF (already done by reader) and writes a
    //    fixed parse_error envelope {"id":null,...}; returns TooLongRejected
    //    or WriteFailed. The next call starts after the drained LF.
    //  - Unterminated/IoError/Eof: writes nothing and dispatches nothing.
    // If the response write fails after an accepted request, coordinator state
    // may already have advanced; this connection does not roll it back. A
    // WriteFailed result is not sticky (a caller can retry the next read), but
    // the failed write may have emitted partial bytes; hosts should stop driving
    // the connection on WriteFailed and treat the output stream as broken.
    // Streams with an exception mask may throw ios_base::failure instead of
    // returning WriteFailed.
    [[nodiscard]] JsonlStepResult serveNextLine(
        const AcceptedIntentResponse* accepted = nullptr);

    // Convenience: serveNextLine(accepted), then (only if that returned
    // ResponseWritten or TooLongRejected) flushRenderEvents(). `eventsWritten`
    // receives the number of event lines flushed (0 when not applicable).
    // If flushing fails the returned status is WriteFailed; the response may
    // already have been written. If the response write fails, events are not
    // flushed and remain queued for a later explicit flush.
    [[nodiscard]] JsonlStepResult serveNextLineAndFlushEvents(
        const AcceptedIntentResponse* accepted = nullptr,
        std::size_t* eventsWritten = nullptr);

    // Writes one already-encoded compact event line (for example
    // TerminalBridgeResult::eventLine) plus LF. Returns false without writing
    // when the payload contains raw LF/CR; returns false on a stream failure
    // (which may have written partial bytes). No JSON validation or event-state
    // bookkeeping is performed here.
    [[nodiscard]] bool writeEvent(std::string_view eventLine);

    // Drains plane_.takeRenderEvents() and writes each compact JSON event as
    // its own LF-terminated line. Stops at the first stream write failure
    // (events taken but not yet written are discarded by this call). Callers
    // typically call this after serveNextLine(); it never reads input and
    // never modifies coordinator/scheduler state.
    [[nodiscard]] JsonlEventFlushResult flushRenderEvents();

    // Events taken from the plane whose preceding line failed to write.
    // The failed line itself is never retried (it may have partially reached
    // the output); only the unwritten tail is retained, in order. A later
    // flush after the caller clears/repairs the stream retries the tail first.
    [[nodiscard]] std::size_t deferredRenderEventCount() const noexcept {
        return deferredEvents_.size();
    }

private:
    CoreControlPlane& plane_;
    std::istream& input_;
    std::ostream& output_;
    JsonlLineReader reader_;
    std::vector<std::string> deferredEvents_;
};

} // namespace captraw::rpc

#endif // CAPTRAW_RPC_CORE_JSONL_CONNECTION_HPP
