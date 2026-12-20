// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// TerminalEventBridge: pre-validates caller-prepared render.terminal metadata
// and per-attachment FrameLeaseV2 layouts, submits the attachments to
// IntentCoordinator::submitTerminal, and only on Published builds the typed
// RenderTerminalV2 event plus its compact JSON line using the actually issued
// leaseIds. See README.md "终态桥接层（TerminalEventBridge）".
#ifndef CAPTRAW_RPC_TERMINAL_BRIDGE_HPP
#define CAPTRAW_RPC_TERMINAL_BRIDGE_HPP

#include "captraw/protocol/intent_coordinator.hpp"
#include "captraw/rpc/terminal_codec.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace captraw::rpc {

// Geometry/encoding/color/optional fields for the FrameLeaseV2 at the same
// index as the TerminalSubmission attachment. role and maskId come from that
// attachment; leaseId/sessionId/generation/kind come from the submission or
// the lease issued by IntentCoordinator.
struct TerminalLeaseLayout {
    std::int64_t x = 0;
    std::int64_t y = 0;
    std::int64_t width = 0;
    std::int64_t height = 0;
    std::int64_t rowBytes = 0;
    FrameEncodingV2 encoding = FrameEncodingV2::Rgba8;
    FrameColorSpaceV2 colorSpace = FrameColorSpaceV2::Srgb;
    std::optional<HistogramV2> histogram;
    std::optional<OutputPreviewColorSpaceV2> outputProfile;
};

// Event-level fields other than the identity taken from the submission.
// curveHistogram keeps the codec's three-state optional nesting: nullopt =
// omitted, engaged + nullopt = explicit JSON null, engaged + vector = array.
struct TerminalEventMetadata {
    std::string jobId;
    std::int64_t fullWidth = 0;
    std::int64_t fullHeight = 0;
    std::optional<double> elapsedMs;
    std::optional<CurveHistogramV2> curveHistogram;
    std::optional<PreviewTraceV2> trace;
};

enum class TerminalBridgeStatus : std::uint8_t {
    // IntentCoordinator published the terminal; event and eventLine are set.
    Published = 0,
    // Layout/metadata validation failed before submitTerminal was called;
    // coordinatorStatus/event/eventLine are unset and nothing was consumed.
    InvalidInput = 1,
    // submitTerminal returned a non-Published status; coordinatorStatus says
    // which one, event/eventLine are unset and the coordinator state is
    // untouched.
    CoordinatorRejected = 2,
    // Unexpected allocation/encode failure. Before submission coordinatorStatus
    // is unset (coordinator untouched). After a Published result,
    // coordinatorStatus is Published and event carries the issued leaseIds
    // whenever they could be applied; eventLine is unset.
    InternalError = 3
};

struct TerminalBridgeResult {
    TerminalBridgeStatus status = TerminalBridgeStatus::InvalidInput;
    // Set whenever submitTerminal was called (Published or CoordinatorRejected,
    // and for a post-publication InternalError).
    std::optional<protocol::TerminalStatus> coordinatorStatus;
    // Typed event with the issued leaseIds. raw is not populated (the encoder
    // rebuilds the wire object from the typed fields).
    std::optional<RenderTerminalV2> event;
    // Compact single-line JSON from encodeRenderTerminalV2; set iff Published.
    std::optional<std::string> eventLine;
    // Empty iff Published; diagnostic otherwise.
    std::string error;

    [[nodiscard]] bool published() const noexcept {
        return status == TerminalBridgeStatus::Published;
    }
    [[nodiscard]] bool invalidInput() const noexcept {
        return status == TerminalBridgeStatus::InvalidInput;
    }
    [[nodiscard]] bool coordinatorRejected() const noexcept {
        return status == TerminalBridgeStatus::CoordinatorRejected;
    }
};

// Stateless bridge between caller-prepared terminal attachments/layouts and
// the coordinator + terminal codec. Single-threaded, no I/O, no transport, no
// event delivery, no session management and no timers.
//
// Validation/submit order:
//  1. layouts.size() must equal submission.attachments.size().
//  2. Build a candidate RenderTerminalV2 with placeholder leaseIds and encode
//     it with encodeRenderTerminalV2 (which re-validates through the decoder).
//     Any codec rejection (ids, kinds, roles, maskId, outputProfile, geometry,
//     rowBytes/overflow, encoding/colorSpace, histogram, elapsedMs,
//     curveHistogram, trace, invalid UTF-8) returns InvalidInput without
//     calling the coordinator, consuming lease IDs or touching watermarks.
//  3. Call coordinator.submitTerminal(std::move(submission)).
//  4. Non-Published -> CoordinatorRejected with no event; coordinator state is
//     whatever the coordinator's own no-change guarantee says.
//  5. Published -> replace placeholder leaseIds with the issued ones, encode
//     the final event and return it as both typed event and eventLine.
//
// The submission is taken by value so payloads are moved into the coordinator
// on submission without copies. Callers should pass std::move(submission);
// on InvalidInput/CoordinatorRejected the passed submission is discarded.
class TerminalEventBridge {
public:
    [[nodiscard]] static TerminalBridgeResult publish(
        protocol::IntentCoordinator& coordinator,
        protocol::TerminalSubmission submission,
        const std::vector<TerminalLeaseLayout>& layouts,
        const TerminalEventMetadata& metadata);
};

} // namespace captraw::rpc

#endif // CAPTRAW_RPC_TERMINAL_BRIDGE_HPP
