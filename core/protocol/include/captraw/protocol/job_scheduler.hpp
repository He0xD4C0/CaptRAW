// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#ifndef CAPTRAW_PROTOCOL_JOB_SCHEDULER_HPP
#define CAPTRAW_PROTOCOL_JOB_SCHEDULER_HPP

#include "captraw/protocol/common.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace captraw::protocol {

// Preview priorities from docs/PROTOCOL-V2.md. Export is deliberately not a
// job here: it runs in its own job process and is neither preempted nor
// cancelled by preview work.
enum class JobPriority : std::uint8_t {
    Interactive = 0,
    Detail = 1,
    Background = 2,
};

inline constexpr bool isValidJobPriority(JobPriority priority) noexcept {
    return priority == JobPriority::Interactive ||
           priority == JobPriority::Detail ||
           priority == JobPriority::Background;
}

inline constexpr JobPriority defaultJobPriority(StreamKind kind) noexcept {
    return kind == StreamKind::Detail ? JobPriority::Detail
                                      : JobPriority::Interactive;
}

const char* jobPriorityName(JobPriority priority) noexcept;

enum class CancelReason : std::uint8_t {
    Superseded = 0,   // newer generation accepted for the same session/kind
    Preempted = 1,    // higher-priority job needs this running slot
    SessionClosed = 2 // session closed while job was queued/running
};

const char* cancelReasonName(CancelReason reason) noexcept;

enum class SessionStatus : std::uint8_t {
    Opened = 0,
    AlreadyOpen = 1,
    InvalidSessionId = 2,
    AllocationFailed = 3,
};

enum class JobSubmitStatus : std::uint8_t {
    Accepted = 0,
    Stale = 1,
    SessionNotOpen = 2,
    InvalidSessionId = 3,
    InvalidKind = 4,
    InvalidGeneration = 5,
    InvalidPriority = 6,
    AllocationFailed = 7,
};

enum class JobAcquireStatus : std::uint8_t {
    Started = 0,
    Idle = 1,
    CapacityFull = 2,
    AllocationFailed = 3,
};

enum class JobCompleteStatus : std::uint8_t {
    Completed = 0,
    NotFound = 1,
    InvalidState = 2,
};

enum class JobAckStatus : std::uint8_t {
    Acknowledged = 0,
    NotFound = 1,
    InvalidState = 2,
};

struct RenderJob {
    std::uint64_t id = 0;
    std::string sessionId;
    StreamKind kind = StreamKind::Fit;
    std::int64_t generation = 0;
    JobPriority priority = JobPriority::Interactive;
};

struct CancelRequest {
    RenderJob job;
    CancelReason reason = CancelReason::Superseded;
};

struct JobSubmitResult {
    JobSubmitStatus status = JobSubmitStatus::Stale;
    std::optional<RenderJob> job;           // populated when Accepted
    std::optional<CancelRequest> cancellation; // newly requested cancellation
    bool replacedQueued = false;            // older same-stream queued removed
};

struct SchedulerCloseResult {
    bool closed = false;
    std::size_t canceledQueued = 0;
    std::vector<CancelRequest> cancellations; // newly requested running cancels
    std::size_t runningAwaitingAck = 0;       // running jobs still in scheduler
};

// Single-threaded deterministic preview scheduler state machine.
//
// Semantics (see docs/PROTOCOL-V2.md §优先级、调度与取消):
//  - A stream is (sessionId, StreamKind). Accepted generations are strictly
//    increasing per stream; fit and detail are independent.
//  - A newer accepted generation replaces the queued same-stream job without
//    cancellation and requests cancellation of the running same-stream job
//    (reason Superseded). The new job waits until that job reaches a safe
//    cancel point and acknowledgeCancel() frees the slot; the old job never
//    frees the slot merely because cancellation was requested.
//  - Up to maxRunning jobs are running. acquireNext() picks the highest
//    priority queued job, FIFO by submission sequence among equal priorities.
//  - When a submit finds no free slot and a lower-priority, not-yet-cancelled
//    job is running (worse numeric priority), the lowest-priority oldest such
//    job gets one Preempted cancellation request. No further victim is chosen
//    for that submit; acknowledgements/free slots are driven by the caller.
//  - closeSession removes queued jobs and requests SessionClosed for every
//    running non-cancelled job; already-cancelled jobs remain until ack or
//    complete. Sessions can be reopened; old running job ids never affect the
//    reopened session's streams.
//  - The scheduler never calls a renderer, touches pixels/leases/buffers or
//    measures time. Callers execute a job after acquireNext() and must call
//    completeJob() (normal finish) or acknowledgeCancel() (safe cancel point).
class JobScheduler {
public:
    explicit JobScheduler(std::size_t maxRunning = 1u) noexcept;

    [[nodiscard]] SessionStatus openSession(const std::string& sessionId);
    [[nodiscard]] SchedulerCloseResult closeSession(
        const std::string& sessionId);
    [[nodiscard]] bool isSessionOpen(const std::string& sessionId) const noexcept;

    [[nodiscard]] JobSubmitResult submit(std::string sessionId,
                                         StreamKind kind,
                                         std::int64_t generation,
                                         std::optional<JobPriority> priority =
                                             std::nullopt);

    // Transitions the best queued job to Running. Output is assigned only on
    // Started; Idle/CapacityFull/AllocationFailed leave it unchanged.
    [[nodiscard]] JobAcquireStatus acquireNext(RenderJob& out);

    // Normal completion of a running job (frees its slot). Completed also when
    // cancellation had been requested but the renderer finished first.
    [[nodiscard]] JobCompleteStatus completeJob(std::uint64_t jobId) noexcept;

    // Safe cancellation point acknowledged: removes a running job that has a
    // pending cancellation request and frees its slot. Other running jobs are
    // InvalidState.
    [[nodiscard]] JobAckStatus acknowledgeCancel(std::uint64_t jobId) noexcept;

    // Observability (no mutation, no allocation).
    [[nodiscard]] std::size_t maxRunning() const noexcept { return maxRunning_; }
    [[nodiscard]] std::size_t queuedCount() const noexcept;
    [[nodiscard]] std::size_t runningCount() const noexcept;
    [[nodiscard]] bool cancelRequested(std::uint64_t jobId) const noexcept;
    [[nodiscard]] std::optional<CancelReason> cancelReason(
        std::uint64_t jobId) const noexcept;
    // Non-owning pointer to the job record, valid until the next scheduler
    // mutation or destruction. Used by hosts that must pre-validate a running
    // job before allocating/preparing a terminal or error event.
    [[nodiscard]] const RenderJob* job(std::uint64_t jobId) const noexcept;
    [[nodiscard]] bool isRunning(std::uint64_t jobId) const noexcept;
    [[nodiscard]] std::optional<std::int64_t> watermark(
        const std::string& sessionId, StreamKind kind) const noexcept;

    // Constant-time state exchange used by transactional callers (for
    // example CoreRpcDispatcher rollback). Does not allocate or throw.
    void swap(JobScheduler& other) noexcept;

private:
    enum class JobState : std::uint8_t { Queued = 0, Running = 1 };

    struct StreamState {
        std::int64_t watermark = 0;
        std::uint64_t queuedId = 0;  // 0 = none
        std::uint64_t runningId = 0; // 0 = none
    };

    struct SessionState {
        std::array<StreamState, 2> streams{};
    };

    struct JobRecord {
        RenderJob job;
        std::uint64_t sequence = 0;
        JobState state = JobState::Queued;
        bool cancelRequested = false;
        CancelReason cancelReason = CancelReason::Superseded;
    };

    std::size_t maxRunning_ = 1u;
    std::uint64_t nextJobId_ = 1u;
    std::uint64_t nextSequence_ = 1u;
    std::map<std::string, SessionState, std::less<>> sessions_;
    std::map<std::uint64_t, JobRecord> jobs_;
};

}  // namespace captraw::protocol

#endif  // CAPTRAW_PROTOCOL_JOB_SCHEDULER_HPP
