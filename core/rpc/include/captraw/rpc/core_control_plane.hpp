// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// In-process Core v2 control plane facade. It owns one IntentCoordinator and
// combines the JSON Lines request dispatcher with the terminal event bridge so
// a caller can exercise the complete accepted-intent -> terminal event ->
// frame.ack cycle without a transport, renderer or scheduler.
#ifndef CAPTRAW_RPC_CORE_CONTROL_PLANE_HPP
#define CAPTRAW_RPC_CORE_CONTROL_PLANE_HPP

#include "captraw/protocol/intent_coordinator.hpp"
#include "captraw/protocol/job_scheduler.hpp"
#include "captraw/rpc/core_dispatcher.hpp"
#include "captraw/rpc/terminal_bridge.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace captraw::rpc {

enum class JobCompletionStatus : std::uint8_t {
    PublishedAndCompleted = 0,
    InvalidJobState = 1,     // no scheduler, unknown or non-running job
    InvalidInput = 2,        // job identity mismatch or terminal pre-validation failed
    CoordinatorRejected = 3, // coordinator refused terminal; job remains running
    InternalError = 4,
};

struct JobCompletionResult {
    JobCompletionStatus status = JobCompletionStatus::InternalError;
    TerminalBridgeResult terminal;
};

// Single-threaded, in-memory control-plane service. It performs no I/O, has no
// timers, threads, renderer or pixel work, and does not deliver events: the
// caller feeds request lines to handleLine(), publishes terminal events with
// publishTerminal(), reads lease bytes through readLease()/coordinator(), and
// writes returned response/event strings to its chosen transport.
class CoreControlPlane {
public:
    // Owns both the IntentCoordinator and the preview JobScheduler; accepted
    // render.intent requests are queued in the scheduler with their effective
    // priority. openSession/closeSession keep both mirrors in sync. Hosts must
    // not open/close coordinator() directly while using handleLine().
    // Default 2 running slots allow fit and detail to run concurrently.
    // maxRunningJobs is normalized to at least 1 by JobScheduler.
    explicit CoreControlPlane(std::size_t maxRunningJobs = 2u)
        : coordinator_(),
          scheduler_(maxRunningJobs),
          dispatcher_(coordinator_, &scheduler_) {}
    ~CoreControlPlane() = default;
    CoreControlPlane(const CoreControlPlane&) = delete;
    CoreControlPlane& operator=(const CoreControlPlane&) = delete;
    CoreControlPlane(CoreControlPlane&&) = delete;
    CoreControlPlane& operator=(CoreControlPlane&&) = delete;

    // v2 wire requests handled by handleLine(): render.intent and frame.ack.
    // The optional AcceptedIntentResponse is forwarded to the dispatcher for
    // an accepted render.intent (same placeholder/pr-evalidation semantics as
    // CoreRpcDispatcher; invalid context returns internal_error before state
    // changes). Session open/close are host calls, not JSON RPCs in this scope.
    [[nodiscard]] protocol::SessionOpenStatus openSession(const std::string& sessionId);
    [[nodiscard]] protocol::SessionCloseResult closeSession(
        const std::string& sessionId,
        protocol::SessionCloseReason reason = protocol::SessionCloseReason::Explicit) noexcept;
    [[nodiscard]] bool isSessionOpen(const std::string& sessionId) const noexcept;

    [[nodiscard]] std::string handleLine(
        std::string_view line,
        const AcceptedIntentResponse* accepted = nullptr);

    // Publish one terminal for the current accepted generation using the same
    // pre-validation/atomic bridge contract as TerminalEventBridge::publish().
    [[nodiscard]] TerminalBridgeResult publishTerminal(
        protocol::TerminalSubmission submission,
        const std::vector<TerminalLeaseLayout>& layouts,
        const TerminalEventMetadata& metadata);

    // Explicit timeout hook delegated to the coordinator.
    [[nodiscard]] protocol::ExpireStatus expireLease(const std::string& leaseId,
                                                     const std::string& sessionId,
                                                     std::int64_t generation) noexcept;
    [[nodiscard]] protocol::LeaseReadResult readLease(const std::string& leaseId) const noexcept;
    [[nodiscard]] protocol::LeaseMetrics metrics() const noexcept {
        return coordinator_.metrics();
    }

    [[nodiscard]] protocol::IntentCoordinator& coordinator() noexcept {
        return coordinator_;
    }
    [[nodiscard]] const protocol::IntentCoordinator& coordinator() const noexcept {
        return coordinator_;
    }
    // Preview job state machine populated by Accepted render.intent requests.
    // Callers execute accepted jobs: acquireNext/completeJob/acknowledgeCancel.
    [[nodiscard]] protocol::JobScheduler& jobScheduler() noexcept {
        return scheduler_;
    }
    [[nodiscard]] const protocol::JobScheduler& jobScheduler() const noexcept {
        return scheduler_;
    }
    // Compact wire-encoded render.superseded events produced by Accepted
    // render.intent requests. Caller writes them to its event transport.
    [[nodiscard]] std::vector<std::string> takeRenderEvents();
    [[nodiscard]] std::size_t pendingRenderEventCount() const noexcept {
        return dispatcher_.pendingRenderEventCount();
    }
    [[nodiscard]] JobFailureStatus failRenderJob(
        std::uint64_t jobId, std::string_view code, std::string_view message,
        std::optional<bool> retryable = std::nullopt) {
        return dispatcher_.failJob(jobId, code, message, retryable);
    }

    // Success path tied to a Running scheduler job. Requires submission
    // sessionId/kind/generation and metadata.jobId ("core-job-"+id) to match
    // the running job. Publishes through TerminalEventBridge; only Published
    // completes the job (freeing its scheduler slot). CoordinatorRejected and
    // pre-validation failures leave the job Running. An InternalError that
    // carries a published event means the terminal/leases were issued but the
    // job was not automatically completed; the caller can complete it later.
    [[nodiscard]] JobCompletionResult completeRenderJob(
        std::uint64_t jobId, protocol::TerminalSubmission submission,
        const std::vector<TerminalLeaseLayout>& layouts,
        const TerminalEventMetadata& metadata);

private:
    protocol::IntentCoordinator coordinator_;
    protocol::JobScheduler scheduler_;
    CoreRpcDispatcher dispatcher_;
};

} // namespace captraw::rpc

#endif // CAPTRAW_RPC_CORE_CONTROL_PLANE_HPP
