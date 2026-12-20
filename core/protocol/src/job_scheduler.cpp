// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors

#include "captraw/protocol/job_scheduler.hpp"

#include <new>
#include <utility>

namespace captraw::protocol {

const char* jobPriorityName(JobPriority priority) noexcept {
    switch (priority) {
        case JobPriority::Interactive: return "interactive";
        case JobPriority::Detail: return "detail";
        case JobPriority::Background: return "background";
    }
    return "unknown";
}

const char* cancelReasonName(CancelReason reason) noexcept {
    switch (reason) {
        case CancelReason::Superseded: return "Superseded";
        case CancelReason::Preempted: return "Preempted";
        case CancelReason::SessionClosed: return "SessionClosed";
    }
    return "unknown";
}

JobScheduler::JobScheduler(std::size_t maxRunning) noexcept
    : maxRunning_(maxRunning == 0u ? 1u : maxRunning) {}

SessionStatus JobScheduler::openSession(const std::string& sessionId) {
    if (!isValidIdentifier(sessionId)) return SessionStatus::InvalidSessionId;
    if (sessions_.find(sessionId) != sessions_.end()) {
        return SessionStatus::AlreadyOpen;
    }
    try {
        sessions_.emplace(sessionId, SessionState{});
    } catch (const std::bad_alloc&) {
        return SessionStatus::AllocationFailed;
    }
    return SessionStatus::Opened;
}

SchedulerCloseResult JobScheduler::closeSession(const std::string& sessionId) {
    SchedulerCloseResult result;
    if (!isValidIdentifier(sessionId) || sessions_.find(sessionId) == sessions_.end()) {
        return result;
    }
    try {
        for (const auto& item : jobs_) {
            const JobRecord& record = item.second;
            if (record.job.sessionId != sessionId) continue;
            if (record.state == JobState::Queued) {
                ++result.canceledQueued;
            } else {
                ++result.runningAwaitingAck;
                if (!record.cancelRequested) {
                    result.cancellations.push_back(
                        CancelRequest{record.job, CancelReason::SessionClosed});
                }
            }
        }
    } catch (const std::bad_alloc&) {
        return SchedulerCloseResult{};
    }
    sessions_.erase(sessionId);
    for (auto it = jobs_.begin(); it != jobs_.end();) {
        JobRecord& record = it->second;
        if (record.job.sessionId != sessionId) {
            ++it;
            continue;
        }
        if (record.state == JobState::Queued) {
            it = jobs_.erase(it);
            continue;
        }
        if (!record.cancelRequested) {
            record.cancelRequested = true;
            record.cancelReason = CancelReason::SessionClosed;
        }
        ++it;
    }
    result.closed = true;
    return result;
}

bool JobScheduler::isSessionOpen(const std::string& sessionId) const noexcept {
    return isValidIdentifier(sessionId) &&
           sessions_.find(sessionId) != sessions_.end();
}

JobSubmitResult JobScheduler::submit(std::string sessionId, StreamKind kind,
                                     std::int64_t generation,
                                     std::optional<JobPriority> priority) {
    JobSubmitResult result;
    if (!isValidIdentifier(sessionId)) {
        result.status = JobSubmitStatus::InvalidSessionId;
        return result;
    }
    if (!isValidStreamKind(kind)) {
        result.status = JobSubmitStatus::InvalidKind;
        return result;
    }
    if (!isValidGeneration(generation)) {
        result.status = JobSubmitStatus::InvalidGeneration;
        return result;
    }
    const JobPriority effective =
        priority.has_value() ? *priority : defaultJobPriority(kind);
    if (!isValidJobPriority(effective)) {
        result.status = JobSubmitStatus::InvalidPriority;
        return result;
    }
    auto sessionIt = sessions_.find(sessionId);
    if (sessionIt == sessions_.end()) {
        result.status = JobSubmitStatus::SessionNotOpen;
        return result;
    }
    StreamState& stream =
        sessionIt->second.streams[static_cast<std::size_t>(kind)];
    if (generation <= stream.watermark) {
        result.status = JobSubmitStatus::Stale;
        return result;
    }

    RenderJob newJob;
    newJob.id = nextJobId_;
    newJob.sessionId = sessionId;
    newJob.kind = kind;
    newJob.generation = generation;
    newJob.priority = effective;

    // Decide which existing running job, if any, receives a new request.
    std::optional<CancelRequest> cancellation;
    std::uint64_t cancellationId = 0;
    CancelReason cancellationReason = CancelReason::Superseded;
    if (stream.runningId != 0u) {
        auto running = jobs_.find(stream.runningId);
        if (running != jobs_.end() && running->second.state == JobState::Running &&
            !running->second.cancelRequested) {
            cancellationId = running->first;
        }
    } else if (runningCount() >= maxRunning_) {
        std::uint64_t victimId = 0;
        JobPriority worst = JobPriority::Interactive;
        std::uint64_t victimSequence = 0;
        for (const auto& item : jobs_) {
            const JobRecord& candidate = item.second;
            if (candidate.state != JobState::Running ||
                candidate.cancelRequested) {
                continue;
            }
            if (static_cast<std::uint8_t>(candidate.job.priority) <=
                static_cast<std::uint8_t>(effective)) {
                continue;
            }
            if (victimId == 0u ||
                static_cast<std::uint8_t>(candidate.job.priority) >
                    static_cast<std::uint8_t>(worst) ||
                (candidate.job.priority == worst &&
                 candidate.sequence < victimSequence)) {
                victimId = item.first;
                worst = candidate.job.priority;
                victimSequence = candidate.sequence;
            }
        }
        cancellationId = victimId;
        cancellationReason = CancelReason::Preempted;
    }
    try {
        result.job = newJob;
        if (cancellationId != 0u) {
            cancellation = CancelRequest{
                jobs_.at(cancellationId).job, cancellationReason};
        }
    } catch (const std::bad_alloc&) {
        result = JobSubmitResult{};
        result.status = JobSubmitStatus::AllocationFailed;
        return result;
    }

    JobRecord record;
    record.job = std::move(newJob);
    record.sequence = nextSequence_;
    record.state = JobState::Queued;
    try {
        const auto inserted = jobs_.emplace(nextJobId_, std::move(record));
        if (!inserted.second) {
            result = JobSubmitResult{};
            result.status = JobSubmitStatus::AllocationFailed;
            return result;
        }
    } catch (const std::bad_alloc&) {
        result = JobSubmitResult{};
        result.status = JobSubmitStatus::AllocationFailed;
        return result;
    }

    const std::uint64_t oldQueuedId = stream.queuedId;
    if (oldQueuedId != 0u) {
        jobs_.erase(oldQueuedId);
        result.replacedQueued = true;
    }
    if (cancellationId != 0u) {
        auto it = jobs_.find(cancellationId);
        if (it != jobs_.end() && it->second.state == JobState::Running &&
            !it->second.cancelRequested) {
            it->second.cancelRequested = true;
            it->second.cancelReason = cancellationReason;
            result.cancellation = std::move(cancellation);
        }
    }
    stream.queuedId = nextJobId_;
    stream.watermark = generation;
    ++nextJobId_;
    ++nextSequence_;
    result.status = JobSubmitStatus::Accepted;
    return result;
}

JobAcquireStatus JobScheduler::acquireNext(RenderJob& out) {
    if (runningCount() >= maxRunning_) {
        return JobAcquireStatus::CapacityFull;
    }
    std::uint64_t selectedId = 0;
    JobPriority selectedPriority = JobPriority::Background;
    std::uint64_t selectedSequence = 0;
    for (const auto& item : jobs_) {
        const JobRecord& candidate = item.second;
        if (candidate.state != JobState::Queued) continue;
        // Same-stream latest-wins: never start a new generation while an older
        // same-stream job still occupies the stream's running slot (including
        // one whose cancellation has only been requested, not acknowledged).
        const auto sessionIt = sessions_.find(candidate.job.sessionId);
        if (sessionIt == sessions_.end() ||
            sessionIt->second.streams[static_cast<std::size_t>(
                candidate.job.kind)].runningId != 0u) {
            continue;
        }
        if (selectedId == 0u ||
            static_cast<std::uint8_t>(candidate.job.priority) <
                static_cast<std::uint8_t>(selectedPriority) ||
            (candidate.job.priority == selectedPriority &&
             candidate.sequence < selectedSequence)) {
            selectedId = item.first;
            selectedPriority = candidate.job.priority;
            selectedSequence = candidate.sequence;
        }
    }
    if (selectedId == 0u) return JobAcquireStatus::Idle;
    try {
        RenderJob copy = jobs_.at(selectedId).job;
        out = std::move(copy);
    } catch (const std::bad_alloc&) {
        return JobAcquireStatus::AllocationFailed;
    }
    JobRecord& record = jobs_.at(selectedId);
    const std::string& sessionId = record.job.sessionId;
    const StreamKind kind = record.job.kind;
    record.state = JobState::Running;
    auto sessionIt = sessions_.find(sessionId);
    if (sessionIt != sessions_.end()) {
        StreamState& stream =
            sessionIt->second.streams[static_cast<std::size_t>(kind)];
        if (stream.queuedId == selectedId) stream.queuedId = 0u;
        stream.runningId = selectedId;
    }
    return JobAcquireStatus::Started;
}

JobCompleteStatus JobScheduler::completeJob(std::uint64_t jobId) noexcept {
    auto it = jobs_.find(jobId);
    if (it == jobs_.end()) return JobCompleteStatus::NotFound;
    if (it->second.state != JobState::Running) {
        return JobCompleteStatus::InvalidState;
    }
    const std::string& sessionId = it->second.job.sessionId;
    const StreamKind kind = it->second.job.kind;
    auto sessionIt = sessions_.find(sessionId);
    if (sessionIt != sessions_.end()) {
        StreamState& stream =
            sessionIt->second.streams[static_cast<std::size_t>(kind)];
        if (stream.runningId == jobId) stream.runningId = 0u;
    }
    jobs_.erase(it);
    return JobCompleteStatus::Completed;
}

JobAckStatus JobScheduler::acknowledgeCancel(std::uint64_t jobId) noexcept {
    auto it = jobs_.find(jobId);
    if (it == jobs_.end()) return JobAckStatus::NotFound;
    if (it->second.state != JobState::Running ||
        !it->second.cancelRequested) {
        return JobAckStatus::InvalidState;
    }
    const std::string& sessionId = it->second.job.sessionId;
    const StreamKind kind = it->second.job.kind;
    auto sessionIt = sessions_.find(sessionId);
    if (sessionIt != sessions_.end()) {
        StreamState& stream =
            sessionIt->second.streams[static_cast<std::size_t>(kind)];
        if (stream.runningId == jobId) stream.runningId = 0u;
    }
    jobs_.erase(it);
    return JobAckStatus::Acknowledged;
}

std::size_t JobScheduler::queuedCount() const noexcept {
    std::size_t count = 0u;
    for (const auto& item : jobs_) {
        if (item.second.state == JobState::Queued) ++count;
    }
    return count;
}

std::size_t JobScheduler::runningCount() const noexcept {
    std::size_t count = 0u;
    for (const auto& item : jobs_) {
        if (item.second.state == JobState::Running) ++count;
    }
    return count;
}

bool JobScheduler::cancelRequested(std::uint64_t jobId) const noexcept {
    const auto it = jobs_.find(jobId);
    return it != jobs_.end() && it->second.cancelRequested;
}

std::optional<CancelReason> JobScheduler::cancelReason(
    std::uint64_t jobId) const noexcept {
    const auto it = jobs_.find(jobId);
    if (it == jobs_.end() || !it->second.cancelRequested) {
        return std::nullopt;
    }
    return it->second.cancelReason;
}

const RenderJob* JobScheduler::job(std::uint64_t jobId) const noexcept {
    const auto it = jobs_.find(jobId);
    return it == jobs_.end() ? nullptr : &it->second.job;
}

bool JobScheduler::isRunning(std::uint64_t jobId) const noexcept {
    const auto it = jobs_.find(jobId);
    return it != jobs_.end() && it->second.state == JobState::Running;
}

std::optional<std::int64_t> JobScheduler::watermark(
    const std::string& sessionId, StreamKind kind) const noexcept {
    if (!isValidIdentifier(sessionId) || !isValidStreamKind(kind)) {
        return std::nullopt;
    }
    const auto sessionIt = sessions_.find(sessionId);
    if (sessionIt == sessions_.end()) return std::nullopt;
    const StreamState& stream =
        sessionIt->second.streams[static_cast<std::size_t>(kind)];
    if (stream.watermark == 0) return std::nullopt;
    return stream.watermark;
}

void JobScheduler::swap(JobScheduler& other) noexcept {
    using std::swap;
    swap(maxRunning_, other.maxRunning_);
    swap(nextJobId_, other.nextJobId_);
    swap(nextSequence_, other.nextSequence_);
    sessions_.swap(other.sessions_);
    jobs_.swap(other.jobs_);
}

}  // namespace captraw::protocol
