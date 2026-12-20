// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#ifndef CAPTRAW_PROTOCOL_INTENT_COORDINATOR_HPP
#define CAPTRAW_PROTOCOL_INTENT_COORDINATOR_HPP

#include "captraw/protocol/common.hpp"
#include "captraw/protocol/lease_table.hpp"
#include "captraw/protocol/stream_watermarks.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace captraw::protocol {

// Result of IntentCoordinator::openSession.
enum class SessionOpenStatus : std::uint8_t {
    Opened = 0,
    AlreadyOpen = 1,
    InvalidSessionId = 2,
    // A standard container allocation failed; no session was opened.
    AllocationFailed = 3
};

// Informational reason supplied by the caller when closing a session. The
// coordinator only needs the identity to reclaim leases/watermarks; future
// session/runtime layers map this to their own shutdown handling.
enum class SessionCloseReason : std::uint8_t {
    Explicit = 0,
    Disconnected = 1,
    Shutdown = 2
};

// Result of IntentCoordinator::closeSession. Unknown, empty or whitespace-only
// sessionIds return closed == false with zero counts. Closing releases every
// live lease of the session (LeaseTable::releaseSession), drops both stream
// watermarks and removes the runtime state.
struct SessionCloseResult {
    bool closed = false;
    std::size_t releasedLeases = 0;
    std::size_t removedWatermarks = 0;
};

// Result of IntentCoordinator::submitIntent.
enum class IntentSubmitStatus : std::uint8_t {
    // Strictly newer generation for this (sessionId, kind) stream.
    Accepted = 0,
    // Candidate generation is <= the stream's current watermark.
    Stale = 1,
    SessionNotOpen = 2,
    InvalidSessionId = 3,
    InvalidKind = 4,
    InvalidGeneration = 5,
    // StreamWatermarkTable failed to allocate; nothing changed.
    AllocationFailed = 6
};

struct IntentSubmitResult {
    IntentSubmitStatus status = IntentSubmitStatus::Stale;
    // Previous and resulting watermark are set for Accepted/Stale as far as
    // the stream exists: previousWatermark is set only when an accepted intent
    // replaced an older watermark; resultingWatermark is the stream mark after
    // the call. Rejected errors leave both empty.
    std::optional<std::int64_t> previousWatermark;
    std::optional<std::int64_t> resultingWatermark;
    // Live leases of the replaced generation reclaimed by cancelGeneration.
    std::size_t cancelledLeases = 0;

    [[nodiscard]] bool accepted() const noexcept {
        return status == IntentSubmitStatus::Accepted;
    }
};

// One attachment of a render.terminal submission. The JSON/RPC layer has
// already validated geometry/encoding/color-space/histogram fields; this
// state machine owns only role/maskId/payload identity and LeaseTable storage.
struct LeaseAttachment {
    LeaseRole role = LeaseRole::Base;
    std::optional<std::string> maskId;
    std::vector<std::uint8_t> payload;
};

// Input to IntentCoordinator::submitTerminal. Payloads are moved into the
// LeaseTable only when the terminal is published; on every rejection the
// payloads are discarded without creating or mutating any lease.
struct TerminalSubmission {
    std::string sessionId;
    StreamKind kind = StreamKind::Fit;
    std::int64_t generation = 0;
    std::vector<LeaseAttachment> attachments;
};

// One lease issued by a published terminal, in attachment order.
struct IssuedLease {
    std::string leaseId;
    LeaseRole role = LeaseRole::Base;
    std::optional<std::string> maskId;
    std::uint64_t bytes = 0;
};

// Result of IntentCoordinator::submitTerminal.
enum class TerminalStatus : std::uint8_t {
    Published = 0,
    // Candidate generation is behind the stream watermark: superseded or
    // already replaced by a newer accepted intent.
    StaleGeneration = 1,
    // Stream has no accepted intent at this generation (including a stream
    // that never accepted an intent, closed/reopened sessions and generations
    // ahead of the watermark).
    UnacceptedGeneration = 2,
    // The current accepted generation already delivered its terminal event.
    DuplicateTerminal = 3,
    SessionNotOpen = 4,
    InvalidSessionId = 5,
    InvalidKind = 6,
    InvalidGeneration = 7,
    EmptyAttachments = 8,
    InvalidRole = 9,
    // maskId is set but invalid, or is set on a role other than Mask.
    InvalidMaskId = 10,
    EmptyPayload = 11,
    MissingBaseLease = 12,
    DuplicateBaseLease = 13,
    // More than one mask, luminance or linear attachment.
    DuplicateRole = 14,
    // LeaseTable::addBatch failed (allocation/byte overflow); no lease added.
    AllocationFailed = 15
};

struct TerminalResult {
    TerminalStatus status = TerminalStatus::StaleGeneration;
    // Populated only for Published, one entry per attachment in input order.
    std::vector<IssuedLease> leases;

    [[nodiscard]] bool published() const noexcept {
        return status == TerminalStatus::Published;
    }
};

// frame.ack request shape from docs/PROTOCOL-V2.md. All three fields must be
// present and valid: leaseId/sessionId non-empty identifiers and generation a
// positive safe integer. The coordinator checks the live lease identity
// (leaseId, sessionId, generation) before reclaiming it.
struct FrameAck {
    std::string leaseId;
    std::string sessionId;
    std::int64_t generation = 0;
};

// Result of IntentCoordinator::ackFrame. Maps to FrameAckResultV2:
// Acknowledged -> {acknowledged:true}; AlreadyAcknowledged/Expired/Released/
// UnknownLease/IdentityMismatch -> {acknowledged:false} without touching any
// live lease; Invalid* -> invalid_request at the RPC boundary.
enum class AckStatus : std::uint8_t {
    Acknowledged = 0,
    AlreadyAcknowledged = 1,
    Expired = 2,
    Released = 3,
    UnknownLease = 4,
    IdentityMismatch = 5,
    InvalidLeaseId = 6,
    InvalidSessionId = 7,
    InvalidGeneration = 8
};

struct AckResult {
    AckStatus status = AckStatus::UnknownLease;
    bool acknowledged = false;
};

// Result of IntentCoordinator::expireLease (explicit timeout hook; no clock).
enum class ExpireStatus : std::uint8_t {
    Expired = 0,
    NotFound = 1,
    AlreadyExpired = 2,
    IdentityMismatch = 3,
    InvalidLeaseId = 4,
    InvalidSessionId = 5,
    InvalidGeneration = 6
};

// Single-threaded, pure in-memory v2 control-plane state machine. It combines
// StreamWatermarkTable (per-(sessionId, kind) accepted generation), a small
// open-session/terminal-delivered map, and LeaseTable (real payload storage and
// reclamation). No JSON, transport, timers, threads, globals or pixel work.
//
// Lifecycle summary:
//  - openSession registers a session; closeSession releases all of its leases,
//    resets both watermarks and forgets its terminal state. Reopening the same
//    id starts a fresh lifetime, but old leases remain released tombstones.
//  - submitIntent validates shape, requires an open session and delegates the
//    strictly-increasing per-stream rule to StreamWatermarkTable. Accepting a
//    newer generation immediately cancels live leases of the replaced
//    generation for that session/kind only. fit and detail never affect each
//    other.
//  - submitTerminal only publishes the current accepted generation when that
//    stream has not yet delivered a terminal. Attachments (exactly one Base,
//    at most one each Mask/Luminance/Linear, valid maskId rule, non-empty
//    payloads) are added atomically through LeaseTable::addBatch; otherwise no
//    lease or terminal state changes.
//  - ackFrame verifies live ownership and calls LeaseTable::ack once; duplicate,
//    expired, released, unknown and mismatched acks return acknowledged:false
//    and never reclaim another live lease. expireLease is the explicit timeout
//    hook and checks the same identity before LeaseTable::expire.
class IntentCoordinator {
public:
    [[nodiscard]] SessionOpenStatus openSession(const std::string& sessionId);

    SessionCloseResult closeSession(const std::string& sessionId,
                                    SessionCloseReason reason =
                                        SessionCloseReason::Explicit) noexcept;

    [[nodiscard]] bool isSessionOpen(const std::string& sessionId) const noexcept;
    [[nodiscard]] std::size_t openSessionCount() const noexcept {
        return sessions_.size();
    }

    // Validates sessionId -> kind -> generation, then session open, then uses
    // StreamWatermarkTable::acceptIntent. Accepted replaces a prior pending
    // terminal or delivered terminal for this stream and cancels that stream's
    // previous-generation live leases. Stale/error paths change nothing.
    [[nodiscard]] IntentSubmitResult submitIntent(const std::string& sessionId,
                                                  StreamKind kind,
                                                  std::int64_t generation);

    // Validation order: sessionId -> kind -> generation -> session open ->
    // stream watermark/current terminal state -> attachments. See README for
    // the complete error table. On Published, terminal state flips to delivered
    // and every attachment gets a live lease. On any failure nothing changes.
    [[nodiscard]] TerminalResult submitTerminal(TerminalSubmission submission);

    // Validates leaseId -> sessionId -> generation. A live lease is reclaimed
    // only when sessionId and generation match it; otherwise the lease stays
    // live and IdentityMismatch is returned. Well-formed acks for expired,
    // already-acked, released or unknown leases return the matching failure
    // status and update LeaseTable's failure counters without freeing bytes.
    [[nodiscard]] AckResult ackFrame(const FrameAck& ack) noexcept;

    // Explicit timeout hook. Checks leaseId -> sessionId -> generation and
    // live ownership before calling LeaseTable::expire(leaseId). Expired
    // leases remain tombstones (read -> Expired, late ack -> acknowledged:false).
    [[nodiscard]] ExpireStatus expireLease(const std::string& leaseId,
                                           const std::string& sessionId,
                                           std::int64_t generation) noexcept;

    // Non-owning read through LeaseTable::read. On failure the view exposes no
    // payload pointer or metadata (LeaseTable contract).
    [[nodiscard]] LeaseReadResult readLease(const std::string& leaseId) const noexcept;

    // Direct watermark queries delegated to StreamWatermarkTable.
    [[nodiscard]] bool shouldPublish(const std::string& sessionId,
                                     StreamKind kind,
                                     std::int64_t generation) const noexcept;
    [[nodiscard]] bool watermark(const std::string& sessionId,
                                 StreamKind kind,
                                 std::int64_t& outGeneration) const noexcept;

    // Cumulative LeaseTable metrics (live/peak payload bytes, ack/expiry/
    // release counters). Not wire fields.
    [[nodiscard]] LeaseMetrics metrics() const noexcept {
        return leases_.metrics();
    }

private:
    struct SessionRuntime {
        std::array<bool, 2> terminalDelivered{{false, false}};
    };

    std::map<std::string, SessionRuntime> sessions_;
    StreamWatermarkTable watermarks_;
    LeaseTable leases_;
};

}  // namespace captraw::protocol

#endif  // CAPTRAW_PROTOCOL_INTENT_COORDINATOR_HPP
