// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/rpc/core_control_plane.hpp"

#include <new>
#include <utility>
#include <variant>

namespace captraw::rpc {

protocol::SessionOpenStatus CoreControlPlane::openSession(const std::string& sessionId) {
    const auto status = coordinator_.openSession(sessionId);
    if (status == protocol::SessionOpenStatus::InvalidSessionId ||
        status == protocol::SessionOpenStatus::AllocationFailed) {
        return status;
    }
    const auto scheduled = scheduler_.openSession(sessionId);
    if (scheduled == protocol::SessionStatus::AllocationFailed) {
        if (status == protocol::SessionOpenStatus::Opened) {
            (void)coordinator_.closeSession(sessionId);
        }
        return protocol::SessionOpenStatus::AllocationFailed;
    }
    return status;
}

protocol::SessionCloseResult CoreControlPlane::closeSession(
    const std::string& sessionId, protocol::SessionCloseReason reason) noexcept {
    if (scheduler_.isSessionOpen(sessionId)) {
        const protocol::SchedulerCloseResult scheduled =
            scheduler_.closeSession(sessionId);
        if (!scheduled.closed) {
            // Scheduler allocation failure: leave the coordinator open too so
            // both mirrors remain consistent and the caller can retry.
            return protocol::SessionCloseResult{};
        }
    }
    return coordinator_.closeSession(sessionId, reason);
}

bool CoreControlPlane::isSessionOpen(const std::string& sessionId) const noexcept {
    return coordinator_.isSessionOpen(sessionId);
}

std::string CoreControlPlane::handleLine(std::string_view line,
                                         const AcceptedIntentResponse* accepted) {
    const auto decoded = decodeRequestLine(line);
    if (const auto* error = std::get_if<CodecError>(&decoded)) {
        return encodeError(*error);
    }
    return dispatcher_.handleDecoded(std::get<DecodedRequestV2>(decoded), accepted);
}

TerminalBridgeResult CoreControlPlane::publishTerminal(
    protocol::TerminalSubmission submission,
    const std::vector<TerminalLeaseLayout>& layouts,
    const TerminalEventMetadata& metadata) {
    return TerminalEventBridge::publish(coordinator_, std::move(submission), layouts,
                                        metadata);
}

protocol::ExpireStatus CoreControlPlane::expireLease(const std::string& leaseId,
                                                     const std::string& sessionId,
                                                     std::int64_t generation) noexcept {
    return coordinator_.expireLease(leaseId, sessionId, generation);
}

protocol::LeaseReadResult CoreControlPlane::readLease(
    const std::string& leaseId) const noexcept {
    return coordinator_.readLease(leaseId);
}

std::vector<std::string> CoreControlPlane::takeRenderEvents() {
    return dispatcher_.takeRenderEvents();
}

JobCompletionResult CoreControlPlane::completeRenderJob(
    std::uint64_t jobId, protocol::TerminalSubmission submission,
    const std::vector<TerminalLeaseLayout>& layouts,
    const TerminalEventMetadata& metadata) {
    JobCompletionResult result;
    const protocol::RenderJob* job = scheduler_.job(jobId);
    if (job == nullptr || !scheduler_.isRunning(jobId)) {
        result.status = JobCompletionStatus::InvalidJobState;
        result.terminal.error = "completeRenderJob: scheduler job is not running";
        return result;
    }
    std::string expectedJobId;
    try {
        expectedJobId = "core-job-" + std::to_string(job->id);
    } catch (const std::bad_alloc&) {
        result.status = JobCompletionStatus::InternalError;
        result.terminal.error = "completeRenderJob: jobId allocation failed";
        return result;
    }
    if (submission.sessionId != job->sessionId ||
        submission.kind != job->kind ||
        submission.generation != job->generation ||
        metadata.jobId != expectedJobId) {
        result.status = JobCompletionStatus::InvalidInput;
        result.terminal.error =
            "completeRenderJob: terminal identity does not match running job";
        return result;
    }
    result.terminal = TerminalEventBridge::publish(
        coordinator_, std::move(submission), layouts, metadata);
    switch (result.terminal.status) {
    case TerminalBridgeStatus::Published:
        if (scheduler_.completeJob(jobId) ==
            protocol::JobCompleteStatus::Completed) {
            result.status = JobCompletionStatus::PublishedAndCompleted;
        } else {
            result.status = JobCompletionStatus::InternalError;
            result.terminal.error =
                "completeRenderJob: terminal published but scheduler job was "
                "not running";
        }
        break;
    case TerminalBridgeStatus::InvalidInput:
        result.status = JobCompletionStatus::InvalidInput;
        break;
    case TerminalBridgeStatus::CoordinatorRejected:
        result.status = JobCompletionStatus::CoordinatorRejected;
        break;
    case TerminalBridgeStatus::InternalError:
        result.status = JobCompletionStatus::InternalError;
        break;
    }
    return result;
}

} // namespace captraw::rpc
