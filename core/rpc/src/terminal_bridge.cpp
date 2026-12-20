// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/rpc/terminal_bridge.hpp"

#include <cstddef>
#include <exception>
#include <new>
#include <string>
#include <utility>

namespace captraw::rpc {
namespace {

constexpr const char* kPlaceholderLeaseId = "captraw-bridge-pending-lease";

const char* terminalStatusName(protocol::TerminalStatus status) noexcept {
    switch (status) {
        case protocol::TerminalStatus::Published: return "Published";
        case protocol::TerminalStatus::StaleGeneration: return "StaleGeneration";
        case protocol::TerminalStatus::UnacceptedGeneration: return "UnacceptedGeneration";
        case protocol::TerminalStatus::DuplicateTerminal: return "DuplicateTerminal";
        case protocol::TerminalStatus::SessionNotOpen: return "SessionNotOpen";
        case protocol::TerminalStatus::InvalidSessionId: return "InvalidSessionId";
        case protocol::TerminalStatus::InvalidKind: return "InvalidKind";
        case protocol::TerminalStatus::InvalidGeneration: return "InvalidGeneration";
        case protocol::TerminalStatus::EmptyAttachments: return "EmptyAttachments";
        case protocol::TerminalStatus::InvalidRole: return "InvalidRole";
        case protocol::TerminalStatus::InvalidMaskId: return "InvalidMaskId";
        case protocol::TerminalStatus::EmptyPayload: return "EmptyPayload";
        case protocol::TerminalStatus::MissingBaseLease: return "MissingBaseLease";
        case protocol::TerminalStatus::DuplicateBaseLease: return "DuplicateBaseLease";
        case protocol::TerminalStatus::DuplicateRole: return "DuplicateRole";
        case protocol::TerminalStatus::AllocationFailed: return "AllocationFailed";
    }
    return "Unknown";
}

TerminalBridgeResult invalidInput(std::string message) {
    TerminalBridgeResult result;
    result.status = TerminalBridgeStatus::InvalidInput;
    result.error = std::move(message);
    return result;
}

TerminalBridgeResult internalError(std::string message) {
    TerminalBridgeResult result;
    result.status = TerminalBridgeStatus::InternalError;
    result.error = std::move(message);
    return result;
}

TerminalBridgeResult coordinatorRejected(protocol::TerminalStatus status) {
    TerminalBridgeResult result;
    result.status = TerminalBridgeStatus::CoordinatorRejected;
    result.coordinatorStatus = status;
    result.error = std::string("terminal_bridge: coordinator rejected terminal (") +
                   terminalStatusName(status) + ")";
    return result;
}

} // namespace

TerminalBridgeResult TerminalEventBridge::publish(
    protocol::IntentCoordinator& coordinator,
    protocol::TerminalSubmission submission,
    const std::vector<TerminalLeaseLayout>& layouts,
    const TerminalEventMetadata& metadata) {
    if (submission.attachments.size() != layouts.size()) {
        return invalidInput(
            "terminal_bridge: layouts size (" + std::to_string(layouts.size()) +
            ") does not match attachments size (" +
            std::to_string(submission.attachments.size()) + ")");
    }

    // Candidate carries placeholder leaseIds during pre-validation. Payloads
    // stay in the submission and are never copied here.
    RenderTerminalV2 candidate;
    try {
        candidate.sessionId = submission.sessionId;
        candidate.generation = submission.generation;
        candidate.jobId = metadata.jobId;
        candidate.kind = submission.kind;
        candidate.fullWidth = metadata.fullWidth;
        candidate.fullHeight = metadata.fullHeight;
        candidate.elapsedMs = metadata.elapsedMs;
        candidate.curveHistogram = metadata.curveHistogram;
        candidate.trace = metadata.trace;
        candidate.leases.reserve(submission.attachments.size());
        for (std::size_t index = 0; index < submission.attachments.size(); ++index) {
            const protocol::LeaseAttachment& attachment = submission.attachments[index];
            const TerminalLeaseLayout& layout = layouts[index];
            FrameLeaseV2 lease;
            lease.leaseId = kPlaceholderLeaseId;
            lease.sessionId = submission.sessionId;
            lease.generation = submission.generation;
            lease.kind = submission.kind;
            lease.role = attachment.role;
            lease.x = layout.x;
            lease.y = layout.y;
            lease.width = layout.width;
            lease.height = layout.height;
            lease.rowBytes = layout.rowBytes;
            lease.encoding = layout.encoding;
            lease.colorSpace = layout.colorSpace;
            lease.maskId = attachment.maskId;
            lease.outputProfile = layout.outputProfile;
            lease.histogram = layout.histogram;
            candidate.leases.push_back(std::move(lease));
        }
        // encodeRenderTerminalV2 rebuilds the wire object and checks it with
        // the terminal decoder, so every layout/metadata/role rule is enforced
        // before the coordinator can consume payloads, IDs or watermarks.
        (void)encodeRenderTerminalV2(candidate);
    } catch (const std::bad_alloc&) {
        return internalError(
            "terminal_bridge: allocation failed during pre-validation; "
            "coordinator was not called");
    } catch (const std::invalid_argument& error) {
        return invalidInput(error.what());
    } catch (const std::exception& error) {
        // e.g. nlohmann type_error for invalid UTF-8 in hand-built strings.
        return invalidInput(std::string("terminal_bridge: terminal_codec rejected input: ") +
                            error.what());
    } catch (...) {
        return invalidInput("terminal_bridge: terminal_codec rejected input");
    }

    protocol::TerminalResult terminal = coordinator.submitTerminal(std::move(submission));
    if (terminal.status != protocol::TerminalStatus::Published) {
        return coordinatorRejected(terminal.status);
    }

    if (terminal.leases.size() != candidate.leases.size()) {
        TerminalBridgeResult result =
            internalError("terminal_bridge: coordinator published an unexpected lease count");
        result.coordinatorStatus = terminal.status;
        return result;
    }

    // Move string assignments are noexcept; the issued leaseIds replace the
    // placeholders in attachment order.
    for (std::size_t index = 0; index < candidate.leases.size(); ++index) {
        candidate.leases[index].leaseId = std::move(terminal.leases[index].leaseId);
    }

    // The terminal is now published. Any failure below must not escape as
    // invalid_argument; report InternalError and still return the typed event
    // with the issued leaseIds so the caller can read/ack/reclaim them.
    try {
        std::string line = encodeRenderTerminalV2(candidate);
        TerminalBridgeResult result;
        result.status = TerminalBridgeStatus::Published;
        result.coordinatorStatus = terminal.status;
        result.event = std::move(candidate);
        result.eventLine = std::move(line);
        return result;
    } catch (const std::exception& error) {
        TerminalBridgeResult result = internalError(
            std::string("terminal_bridge: terminal was published but final event encoding "
                        "failed: ") +
            error.what());
        result.coordinatorStatus = terminal.status;
        result.event = std::move(candidate);
        return result;
    } catch (...) {
        TerminalBridgeResult result = internalError(
            "terminal_bridge: terminal was published but final event encoding failed");
        result.coordinatorStatus = terminal.status;
        result.event = std::move(candidate);
        return result;
    }
}

} // namespace captraw::rpc
