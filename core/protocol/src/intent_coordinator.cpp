// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/protocol/intent_coordinator.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace captraw::protocol {

namespace {

std::size_t kindIndex(StreamKind kind) noexcept {
    return static_cast<std::size_t>(kind);
}

TerminalStatus terminalStatusForLeaseAdd(LeaseAddStatus status) noexcept {
    switch (status) {
        case LeaseAddStatus::Ok:
            return TerminalStatus::Published;
        case LeaseAddStatus::InvalidSessionId:
            return TerminalStatus::InvalidSessionId;
        case LeaseAddStatus::InvalidGeneration:
            return TerminalStatus::InvalidGeneration;
        case LeaseAddStatus::InvalidKind:
            return TerminalStatus::InvalidKind;
        case LeaseAddStatus::InvalidRole:
            return TerminalStatus::InvalidRole;
        case LeaseAddStatus::InvalidMaskId:
            return TerminalStatus::InvalidMaskId;
        case LeaseAddStatus::EmptyPayload:
            return TerminalStatus::EmptyPayload;
        case LeaseAddStatus::SizeOverflow:
        case LeaseAddStatus::AllocationFailed:
            return TerminalStatus::AllocationFailed;
    }
    return TerminalStatus::AllocationFailed;
}

}  // namespace

SessionOpenStatus IntentCoordinator::openSession(const std::string& sessionId) {
    if (!isValidIdentifier(sessionId)) {
        return SessionOpenStatus::InvalidSessionId;
    }
    try {
        const auto inserted = sessions_.try_emplace(sessionId);
        if (!inserted.second) {
            return SessionOpenStatus::AlreadyOpen;
        }
    } catch (...) {
        return SessionOpenStatus::AllocationFailed;
    }
    return SessionOpenStatus::Opened;
}

SessionCloseResult IntentCoordinator::closeSession(const std::string& sessionId,
                                                   SessionCloseReason reason) noexcept {
    (void)reason;
    SessionCloseResult result;
    const auto it = sessions_.find(sessionId);
    if (it == sessions_.end()) {
        return result;
    }
    result.closed = true;
    // Reclaim payloads first, then drop the stream watermarks and runtime state.
    // Reset/release are noexcept, so the result reports the actual counts.
    result.releasedLeases = leases_.releaseSession(sessionId);
    result.removedWatermarks = watermarks_.resetSession(sessionId);
    sessions_.erase(it);
    return result;
}

bool IntentCoordinator::isSessionOpen(const std::string& sessionId) const noexcept {
    return sessions_.find(sessionId) != sessions_.end();
}

IntentSubmitResult IntentCoordinator::submitIntent(const std::string& sessionId,
                                                   StreamKind kind,
                                                   std::int64_t generation) {
    IntentSubmitResult result;
    if (!isValidIdentifier(sessionId)) {
        result.status = IntentSubmitStatus::InvalidSessionId;
        return result;
    }
    if (!isValidStreamKind(kind)) {
        result.status = IntentSubmitStatus::InvalidKind;
        return result;
    }
    if (!isValidGeneration(generation)) {
        result.status = IntentSubmitStatus::InvalidGeneration;
        return result;
    }
    const auto sessionIt = sessions_.find(sessionId);
    if (sessionIt == sessions_.end()) {
        result.status = IntentSubmitStatus::SessionNotOpen;
        return result;
    }

    std::int64_t oldWatermark = 0;
    const bool hadWatermark = watermarks_.watermark(sessionId, kind, oldWatermark);
    const IntentAcceptStatus accepted = watermarks_.acceptIntent(sessionId, kind, generation);
    switch (accepted) {
        case IntentAcceptStatus::Accepted:
            result.status = IntentSubmitStatus::Accepted;
            result.resultingWatermark = generation;
            if (hadWatermark) {
                result.previousWatermark = oldWatermark;
                result.cancelledLeases =
                    leases_.cancelGeneration(sessionId, kind, oldWatermark);
            }
            sessionIt->second.terminalDelivered[kindIndex(kind)] = false;
            return result;
        case IntentAcceptStatus::Stale:
            result.status = IntentSubmitStatus::Stale;
            if (hadWatermark) {
                result.resultingWatermark = oldWatermark;
            }
            return result;
        case IntentAcceptStatus::InvalidSessionId:
            result.status = IntentSubmitStatus::InvalidSessionId;
            return result;
        case IntentAcceptStatus::InvalidKind:
            result.status = IntentSubmitStatus::InvalidKind;
            return result;
        case IntentAcceptStatus::InvalidGeneration:
            result.status = IntentSubmitStatus::InvalidGeneration;
            return result;
        case IntentAcceptStatus::AllocationFailed:
            result.status = IntentSubmitStatus::AllocationFailed;
            return result;
    }
    result.status = IntentSubmitStatus::AllocationFailed;
    return result;
}

TerminalResult IntentCoordinator::submitTerminal(TerminalSubmission submission) {
    TerminalResult result;
    if (!isValidIdentifier(submission.sessionId)) {
        result.status = TerminalStatus::InvalidSessionId;
        return result;
    }
    if (!isValidStreamKind(submission.kind)) {
        result.status = TerminalStatus::InvalidKind;
        return result;
    }
    if (!isValidGeneration(submission.generation)) {
        result.status = TerminalStatus::InvalidGeneration;
        return result;
    }
    const auto sessionIt = sessions_.find(submission.sessionId);
    if (sessionIt == sessions_.end()) {
        result.status = TerminalStatus::SessionNotOpen;
        return result;
    }

    std::int64_t mark = 0;
    if (!watermarks_.watermark(submission.sessionId, submission.kind, mark)) {
        result.status = TerminalStatus::UnacceptedGeneration;
        return result;
    }
    if (submission.generation < mark) {
        result.status = TerminalStatus::StaleGeneration;
        return result;
    }
    if (submission.generation > mark) {
        result.status = TerminalStatus::UnacceptedGeneration;
        return result;
    }
    const std::size_t streamIndex = kindIndex(submission.kind);
    if (sessionIt->second.terminalDelivered[streamIndex]) {
        result.status = TerminalStatus::DuplicateTerminal;
        return result;
    }
    if (submission.attachments.empty()) {
        result.status = TerminalStatus::EmptyAttachments;
        return result;
    }

    // Validate every attachment before touching the LeaseTable.
    std::array<std::size_t, 4> roleCounts{{0, 0, 0, 0}};
    for (const LeaseAttachment& attachment : submission.attachments) {
        if (!isValidLeaseRole(attachment.role)) {
            result.status = TerminalStatus::InvalidRole;
            return result;
        }
        if (attachment.maskId.has_value() &&
            (attachment.role != LeaseRole::Mask ||
             !isValidIdentifier(*attachment.maskId))) {
            result.status = TerminalStatus::InvalidMaskId;
            return result;
        }
        if (attachment.payload.empty()) {
            result.status = TerminalStatus::EmptyPayload;
            return result;
        }
        ++roleCounts[static_cast<std::size_t>(attachment.role)];
    }
    const std::size_t baseCount =
        roleCounts[static_cast<std::size_t>(LeaseRole::Base)];
    if (baseCount == 0) {
        result.status = TerminalStatus::MissingBaseLease;
        return result;
    }
    if (baseCount > 1) {
        result.status = TerminalStatus::DuplicateBaseLease;
        return result;
    }
    if (roleCounts[static_cast<std::size_t>(LeaseRole::Mask)] > 1 ||
        roleCounts[static_cast<std::size_t>(LeaseRole::Luminance)] > 1 ||
        roleCounts[static_cast<std::size_t>(LeaseRole::Linear)] > 1) {
        result.status = TerminalStatus::DuplicateRole;
        return result;
    }

    try {
        std::vector<LeaseSpec> specs;
        specs.reserve(submission.attachments.size());
        result.leases.reserve(submission.attachments.size());
        for (LeaseAttachment& attachment : submission.attachments) {
            LeaseSpec spec;
            spec.sessionId = submission.sessionId;
            spec.generation = submission.generation;
            spec.kind = submission.kind;
            spec.role = attachment.role;
            spec.maskId = attachment.maskId;
            const std::uint64_t bytes =
                static_cast<std::uint64_t>(attachment.payload.size());
            spec.payload = std::move(attachment.payload);
            specs.push_back(std::move(spec));

            IssuedLease issued;
            issued.role = attachment.role;
            issued.maskId = attachment.maskId;
            issued.bytes = bytes;
            result.leases.push_back(std::move(issued));
        }

        // addBatch commits all leases or none. Any allocation failure while
        // building specs/result only destroys local payloads; the table stays
        // untouched and terminalDelivered remains false.
        LeaseBatchAddResult batch = leases_.addBatch(std::move(specs));
        if (batch.status != LeaseAddStatus::Ok) {
            result.leases.clear();
            result.status = terminalStatusForLeaseAdd(batch.status);
            return result;
        }
        for (std::size_t index = 0; index < result.leases.size(); ++index) {
            result.leases[index].leaseId = std::move(batch.leases[index].leaseId);
        }
    } catch (...) {
        result.leases.clear();
        result.status = TerminalStatus::AllocationFailed;
        return result;
    }

    sessionIt->second.terminalDelivered[streamIndex] = true;
    result.status = TerminalStatus::Published;
    return result;
}

AckResult IntentCoordinator::ackFrame(const FrameAck& ack) noexcept {
    AckResult result;
    if (!isValidIdentifier(ack.leaseId)) {
        result.status = AckStatus::InvalidLeaseId;
        return result;
    }
    if (!isValidIdentifier(ack.sessionId)) {
        result.status = AckStatus::InvalidSessionId;
        return result;
    }
    if (!isValidGeneration(ack.generation)) {
        result.status = AckStatus::InvalidGeneration;
        return result;
    }

    const LeaseReadResult read = leases_.read(ack.leaseId);
    if (read.status == LeaseReadStatus::InvalidLeaseId) {
        result.status = AckStatus::InvalidLeaseId;
        return result;
    }
    if (read.status == LeaseReadStatus::Ok) {
        if (read.view.sessionId != ack.sessionId ||
            read.view.generation != ack.generation) {
            result.status = AckStatus::IdentityMismatch;
            return result;
        }
        if (leases_.ack(ack.leaseId)) {
            result.status = AckStatus::Acknowledged;
            result.acknowledged = true;
        } else {
            result.status = AckStatus::AlreadyAcknowledged;
        }
        return result;
    }
    if (read.status == LeaseReadStatus::Expired) {
        // Well-formed late ack: keep LeaseTable's staleAck accounting without
        // freeing anything (the payload is already gone).
        (void)leases_.ack(ack.leaseId);
        result.status = AckStatus::Expired;
        return result;
    }

    // NotFound: the lease may be already acknowledged, expired/released/
    // cancelled/cleared, or never issued. Delegate the classification to
    // LeaseTable's ack() counters; no live lease is touched.
    const LeaseMetrics before = leases_.metrics();
    (void)leases_.ack(ack.leaseId);
    const LeaseMetrics after = leases_.metrics();
    if (after.doubleAck > before.doubleAck) {
        result.status = AckStatus::AlreadyAcknowledged;
    } else if (after.staleAck > before.staleAck) {
        result.status = AckStatus::Released;
    } else {
        result.status = AckStatus::UnknownLease;
    }
    return result;
}

ExpireStatus IntentCoordinator::expireLease(const std::string& leaseId,
                                            const std::string& sessionId,
                                            std::int64_t generation) noexcept {
    if (!isValidIdentifier(leaseId)) {
        return ExpireStatus::InvalidLeaseId;
    }
    if (!isValidIdentifier(sessionId)) {
        return ExpireStatus::InvalidSessionId;
    }
    if (!isValidGeneration(generation)) {
        return ExpireStatus::InvalidGeneration;
    }
    const LeaseReadResult read = leases_.read(leaseId);
    switch (read.status) {
        case LeaseReadStatus::InvalidLeaseId:
            return ExpireStatus::InvalidLeaseId;
        case LeaseReadStatus::NotFound:
            return ExpireStatus::NotFound;
        case LeaseReadStatus::Expired:
            return ExpireStatus::AlreadyExpired;
        case LeaseReadStatus::Ok:
            if (read.view.sessionId != sessionId ||
                read.view.generation != generation) {
                return ExpireStatus::IdentityMismatch;
            }
            return leases_.expire(leaseId) ? ExpireStatus::Expired
                                          : ExpireStatus::AlreadyExpired;
    }
    return ExpireStatus::NotFound;
}

LeaseReadResult IntentCoordinator::readLease(const std::string& leaseId) const noexcept {
    return leases_.read(leaseId);
}

bool IntentCoordinator::shouldPublish(const std::string& sessionId,
                                      StreamKind kind,
                                      std::int64_t generation) const noexcept {
    return watermarks_.shouldPublish(sessionId, kind, generation);
}

bool IntentCoordinator::watermark(const std::string& sessionId,
                                  StreamKind kind,
                                  std::int64_t& outGeneration) const noexcept {
    return watermarks_.watermark(sessionId, kind, outGeneration);
}

}  // namespace captraw::protocol
