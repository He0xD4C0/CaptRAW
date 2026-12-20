// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/protocol/job_scheduler.hpp"

#include <cstdio>
#include <cstdint>
#include <cstring>

namespace {

using namespace captraw::protocol;

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                        \
    do {                                                                        \
        ++g_checks;                                                             \
        if (!(condition)) {                                                     \
            ++g_failures;                                                       \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,        \
                         #condition);                                           \
        }                                                                       \
    } while (false)

JobSubmitResult submit(JobScheduler& scheduler, const char* session,
                       StreamKind kind, std::int64_t generation,
                       std::optional<JobPriority> priority = std::nullopt) {
    return scheduler.submit(session, kind, generation, priority);
}

void testValidationAndMetadata() {
    CHECK(JobScheduler().maxRunning() == 1u);
    CHECK(JobScheduler(0u).maxRunning() == 1u);
    JobScheduler scheduler(2u);
    CHECK(scheduler.maxRunning() == 2u);
    CHECK(scheduler.queuedCount() == 0u && scheduler.runningCount() == 0u);
    CHECK(defaultJobPriority(StreamKind::Fit) == JobPriority::Interactive);
    CHECK(defaultJobPriority(StreamKind::Detail) == JobPriority::Detail);
    CHECK(std::strcmp(jobPriorityName(JobPriority::Interactive), "interactive") == 0);
    CHECK(std::strcmp(jobPriorityName(JobPriority::Detail), "detail") == 0);
    CHECK(std::strcmp(jobPriorityName(JobPriority::Background), "background") == 0);
    CHECK(std::strcmp(cancelReasonName(CancelReason::Superseded), "Superseded") == 0);
    CHECK(std::strcmp(cancelReasonName(CancelReason::Preempted), "Preempted") == 0);
    CHECK(std::strcmp(cancelReasonName(CancelReason::SessionClosed), "SessionClosed") == 0);
    CHECK(scheduler.openSession("") == SessionStatus::InvalidSessionId);
    CHECK(scheduler.openSession(" \t") == SessionStatus::InvalidSessionId);
    CHECK(scheduler.openSession("s1") == SessionStatus::Opened);
    CHECK(scheduler.openSession("s1") == SessionStatus::AlreadyOpen);
    CHECK(scheduler.isSessionOpen("s1"));
    CHECK(!scheduler.isSessionOpen("s2"));

    CHECK(submit(scheduler, "", StreamKind::Fit, 1).status ==
          JobSubmitStatus::InvalidSessionId);
    CHECK(submit(scheduler, "s1", static_cast<StreamKind>(9), 1).status ==
          JobSubmitStatus::InvalidKind);
    CHECK(submit(scheduler, "s1", StreamKind::Fit, 0).status ==
          JobSubmitStatus::InvalidGeneration);
    CHECK(submit(scheduler, "s1", StreamKind::Fit, -1).status ==
          JobSubmitStatus::InvalidGeneration);
    CHECK(submit(scheduler, "s1", StreamKind::Fit, kMaxGeneration + 1).status ==
          JobSubmitStatus::InvalidGeneration);
    CHECK(submit(scheduler, "s1", StreamKind::Fit, 1,
                 static_cast<JobPriority>(9)).status ==
          JobSubmitStatus::InvalidPriority);
    CHECK(submit(scheduler, "missing", StreamKind::Fit, 1).status ==
          JobSubmitStatus::SessionNotOpen);
    CHECK(scheduler.queuedCount() == 0u);
    RenderJob out;
    CHECK(scheduler.acquireNext(out) == JobAcquireStatus::Idle);
    CHECK(scheduler.completeJob(99u) == JobCompleteStatus::NotFound);
    CHECK(scheduler.acknowledgeCancel(99u) == JobAckStatus::NotFound);
    CHECK(!scheduler.cancelRequested(99u));
    CHECK(!scheduler.cancelReason(99u).has_value());
    CHECK(!scheduler.watermark("s1", StreamKind::Fit).has_value());
    CHECK(!scheduler.watermark("missing", StreamKind::Fit).has_value());
    CHECK(!scheduler.watermark("s1", static_cast<StreamKind>(8)).has_value());
    const SchedulerCloseResult closeInvalid = scheduler.closeSession("missing");
    CHECK(!closeInvalid.closed && closeInvalid.canceledQueued == 0u &&
          closeInvalid.cancellations.empty() &&
          closeInvalid.runningAwaitingAck == 0u);
    CHECK(!scheduler.closeSession("").closed);
}

void testLatestWinsAndIndependentStreams() {
    JobScheduler scheduler(2u);
    CHECK(scheduler.openSession("s") == SessionStatus::Opened);
    const JobSubmitResult first =
        submit(scheduler, "s", StreamKind::Fit, 1);
    CHECK(first.status == JobSubmitStatus::Accepted && first.job &&
          first.job->id == 1u && first.job->priority == JobPriority::Interactive &&
          !first.cancellation && !first.replacedQueued);
    const JobSubmitResult stale = submit(scheduler, "s", StreamKind::Fit, 1);
    CHECK(stale.status == JobSubmitStatus::Stale && !stale.job);
    CHECK(scheduler.watermark("s", StreamKind::Fit) ==
          std::optional<std::int64_t>(1));
    CHECK(!scheduler.watermark("s", StreamKind::Detail).has_value());

    const JobSubmitResult replaced =
        submit(scheduler, "s", StreamKind::Fit, 2);
    CHECK(replaced.status == JobSubmitStatus::Accepted && replaced.job &&
          replaced.job->id == 2u && replaced.replacedQueued &&
          !replaced.cancellation);
    CHECK(scheduler.queuedCount() == 1u);
    RenderJob out;
    CHECK(scheduler.acquireNext(out) == JobAcquireStatus::Started);
    CHECK(out.id == 2u && out.generation == 2 &&
          out.priority == JobPriority::Interactive);
    CHECK(scheduler.runningCount() == 1u && scheduler.queuedCount() == 0u);
    CHECK(scheduler.completeJob(1u) == JobCompleteStatus::NotFound);

    // A fit revision supersedes the running fit job; new fit waits for ack.
    const JobSubmitResult third =
        submit(scheduler, "s", StreamKind::Fit, 3);
    CHECK(third.status == JobSubmitStatus::Accepted && third.job &&
          third.cancellation && third.cancellation->job.id == 2u &&
          third.cancellation->reason == CancelReason::Superseded);
    CHECK(scheduler.cancelRequested(2u));
    CHECK(scheduler.cancelReason(2u) ==
          std::optional<CancelReason>(CancelReason::Superseded));
    CHECK(scheduler.acquireNext(out) == JobAcquireStatus::Idle);

    // detail is an independent stream and may start while fit is draining.
    const JobSubmitResult detail =
        submit(scheduler, "s", StreamKind::Detail, 1);
    CHECK(detail.status == JobSubmitStatus::Accepted && detail.job &&
          detail.job->priority == JobPriority::Detail);
    CHECK(scheduler.acquireNext(out) == JobAcquireStatus::Started);
    CHECK(out.kind == StreamKind::Detail && out.id == detail.job->id);
    CHECK(scheduler.runningCount() == 2u && scheduler.queuedCount() == 1u);
    CHECK(scheduler.acquireNext(out) == JobAcquireStatus::CapacityFull);
    CHECK(scheduler.acknowledgeCancel(3u) == JobAckStatus::InvalidState);
    CHECK(scheduler.completeJob(2u) == JobCompleteStatus::Completed);
    CHECK(scheduler.acquireNext(out) == JobAcquireStatus::Started);
    CHECK(out.kind == StreamKind::Fit && out.id == 3u &&
          out.generation == 3);
    CHECK(scheduler.runningCount() == 2u);
    CHECK(scheduler.completeJob(3u) == JobCompleteStatus::Completed);
    CHECK(scheduler.completeJob(detail.job->id) ==
          JobCompleteStatus::Completed);
    CHECK(scheduler.runningCount() == 0u && scheduler.queuedCount() == 0u);
    CHECK(scheduler.watermark("s", StreamKind::Fit) ==
          std::optional<std::int64_t>(3));
}

void testPriorityAndPreemption() {
    JobScheduler scheduler(2u);
    CHECK(scheduler.openSession("bg") == SessionStatus::Opened);
    CHECK(scheduler.openSession("detail") == SessionStatus::Opened);
    CHECK(scheduler.openSession("int") == SessionStatus::Opened);
    const JobSubmitResult bg = submit(scheduler, "bg", StreamKind::Fit, 1,
                                      JobPriority::Background);
    const JobSubmitResult detail = submit(scheduler, "detail", StreamKind::Fit,
                                          1, JobPriority::Detail);
    const JobSubmitResult anim = submit(scheduler, "int", StreamKind::Fit, 1,
                                        JobPriority::Interactive);
    CHECK(bg.job && detail.job && anim.job);
    CHECK(scheduler.queuedCount() == 3u && scheduler.runningCount() == 0u);
    RenderJob out;
    CHECK(scheduler.acquireNext(out) == JobAcquireStatus::Started);
    CHECK(out.id == anim.job->id);
    CHECK(scheduler.acquireNext(out) == JobAcquireStatus::Started);
    CHECK(out.id == detail.job->id);
    CHECK(scheduler.acquireNext(out) == JobAcquireStatus::CapacityFull);
    // Equal priority background FIFO: bg is last because lower priority.
    CHECK(scheduler.completeJob(detail.job->id) ==
          JobCompleteStatus::Completed);
    CHECK(scheduler.acquireNext(out) == JobAcquireStatus::Started);
    CHECK(out.id == bg.job->id);
    CHECK(scheduler.completeJob(bg.job->id) == JobCompleteStatus::Completed);
    CHECK(scheduler.completeJob(anim.job->id) ==
          JobCompleteStatus::Completed);

    // Capacity one: interactive preempts detail at safe cancel point.
    JobScheduler preemptive(1u);
    CHECK(preemptive.openSession("d") == SessionStatus::Opened);
    CHECK(preemptive.openSession("i") == SessionStatus::Opened);
    CHECK(preemptive.openSession("b") == SessionStatus::Opened);
    const JobSubmitResult d = submit(preemptive, "d", StreamKind::Detail, 1);
    CHECK(d.job && d.job->priority == JobPriority::Detail);
    CHECK(preemptive.acquireNext(out) == JobAcquireStatus::Started &&
          out.id == d.job->id);
    const JobSubmitResult b = submit(preemptive, "b", StreamKind::Fit, 1,
                                     JobPriority::Background);
    CHECK(b.status == JobSubmitStatus::Accepted && !b.cancellation);
    CHECK(preemptive.acquireNext(out) == JobAcquireStatus::CapacityFull);
    const JobSubmitResult i = submit(preemptive, "i", StreamKind::Fit, 1);
    CHECK(i.status == JobSubmitStatus::Accepted && i.cancellation &&
          i.cancellation->job.id == d.job->id &&
          i.cancellation->reason == CancelReason::Preempted);
    CHECK(preemptive.cancelRequested(d.job->id));
    CHECK(preemptive.cancelReason(d.job->id) ==
          std::optional<CancelReason>(CancelReason::Preempted));
    const JobSubmitResult i2 = submit(preemptive, "i", StreamKind::Detail, 1);
    CHECK(i2.status == JobSubmitStatus::Accepted && !i2.cancellation);
    CHECK(preemptive.acquireNext(out) == JobAcquireStatus::CapacityFull);
    CHECK(preemptive.acknowledgeCancel(d.job->id) ==
          JobAckStatus::Acknowledged);
    CHECK(preemptive.acknowledgeCancel(d.job->id) == JobAckStatus::NotFound);
    CHECK(preemptive.acquireNext(out) == JobAcquireStatus::Started);
    CHECK(out.id == i.job->id);
    CHECK(preemptive.completeJob(d.job->id) == JobCompleteStatus::NotFound);
    CHECK(preemptive.completeJob(out.id) == JobCompleteStatus::Completed);
    CHECK(preemptive.acquireNext(out) == JobAcquireStatus::Started &&
          out.id == i2.job->id);
    CHECK(preemptive.completeJob(i2.job->id) == JobCompleteStatus::Completed);
    CHECK(preemptive.acquireNext(out) == JobAcquireStatus::Started &&
          out.id == b.job->id);
    CHECK(preemptive.completeJob(b.job->id) == JobCompleteStatus::Completed);
}

void testCloseCancelAndCompletion() {
    JobScheduler scheduler(1u);
    CHECK(scheduler.openSession("s") == SessionStatus::Opened);
    const JobSubmitResult fit = submit(scheduler, "s", StreamKind::Fit, 1);
    RenderJob out;
    CHECK(scheduler.acquireNext(out) == JobAcquireStatus::Started &&
          out.id == fit.job->id);
    const JobSubmitResult detail =
        submit(scheduler, "s", StreamKind::Detail, 1);
    CHECK(scheduler.queuedCount() == 1u && scheduler.runningCount() == 1u);
    const SchedulerCloseResult closed = scheduler.closeSession("s");
    CHECK(closed.closed && closed.canceledQueued == 1u &&
          closed.runningAwaitingAck == 1u && closed.cancellations.size() == 1u &&
          closed.cancellations[0].job.id == fit.job->id &&
          closed.cancellations[0].reason == CancelReason::SessionClosed);
    CHECK(!scheduler.isSessionOpen("s"));
    CHECK(scheduler.queuedCount() == 0u && scheduler.runningCount() == 1u);
    CHECK(!scheduler.watermark("s", StreamKind::Fit).has_value());
    CHECK(submit(scheduler, "s", StreamKind::Fit, 2).status ==
          JobSubmitStatus::SessionNotOpen);
    CHECK(scheduler.acquireNext(out) == JobAcquireStatus::CapacityFull);
    CHECK(scheduler.acknowledgeCancel(fit.job->id) ==
          JobAckStatus::Acknowledged);
    CHECK(scheduler.runningCount() == 0u);
    CHECK(scheduler.openSession("s") == SessionStatus::Opened);
    const JobSubmitResult reopened = submit(scheduler, "s", StreamKind::Fit, 1);
    CHECK(reopened.status == JobSubmitStatus::Accepted && reopened.job &&
          reopened.job->id != fit.job->id);
    CHECK(scheduler.acquireNext(out) == JobAcquireStatus::Started);
    CHECK(scheduler.completeJob(out.id) == JobCompleteStatus::Completed);

    // Already-cancelled job closed before ack: no duplicate cancellation.
    const JobSubmitResult first = submit(scheduler, "s", StreamKind::Fit, 2);
    CHECK(first.status == JobSubmitStatus::Accepted);
    CHECK(scheduler.acquireNext(out) == JobAcquireStatus::Started);
    const JobSubmitResult second = submit(scheduler, "s", StreamKind::Fit, 3);
    CHECK(second.cancellation &&
          second.cancellation->reason == CancelReason::Superseded);
    const SchedulerCloseResult closed2 = scheduler.closeSession("s");
    CHECK(closed2.closed && closed2.canceledQueued == 1u &&
          closed2.cancellations.empty() && closed2.runningAwaitingAck == 1u);
    CHECK(scheduler.cancelReason(first.job->id) ==
          std::optional<CancelReason>(CancelReason::Superseded));
    CHECK(scheduler.acknowledgeCancel(first.job->id) ==
          JobAckStatus::Acknowledged);

    // Normal completion may win the race against an acknowledged cancel.
    JobScheduler race(1u);
    CHECK(race.openSession("r") == SessionStatus::Opened);
    const JobSubmitResult gen1 = submit(race, "r", StreamKind::Fit, 1);
    CHECK(race.acquireNext(out) == JobAcquireStatus::Started);
    const JobSubmitResult gen2 = submit(race, "r", StreamKind::Fit, 2);
    CHECK(gen2.cancellation && gen2.cancellation->reason ==
          CancelReason::Superseded);
    CHECK(race.completeJob(gen1.job->id) == JobCompleteStatus::Completed);
    CHECK(race.acknowledgeCancel(gen1.job->id) == JobAckStatus::NotFound);
    CHECK(race.acquireNext(out) == JobAcquireStatus::Started &&
          out.id == gen2.job->id);
    CHECK(race.completeJob(gen2.job->id) == JobCompleteStatus::Completed);

    // Queued job id cannot be completed/acknowledged before it starts.
    JobScheduler waiting(1u);
    CHECK(waiting.openSession("q") == SessionStatus::Opened);
    const JobSubmitResult q = submit(waiting, "q", StreamKind::Fit, 1);
    CHECK(waiting.completeJob(q.job->id) == JobCompleteStatus::InvalidState);
    CHECK(waiting.acknowledgeCancel(q.job->id) ==
          JobAckStatus::InvalidState);
    CHECK(!waiting.cancelRequested(q.job->id));
    CHECK(waiting.acquireNext(out) == JobAcquireStatus::Started);
    CHECK(waiting.acknowledgeCancel(q.job->id) ==
          JobAckStatus::InvalidState);
    CHECK(waiting.completeJob(q.job->id) == JobCompleteStatus::Completed);
}

}  // namespace

int main() {
    testValidationAndMetadata();
    testLatestWinsAndIndependentStreams();
    testPriorityAndPreemption();
    testCloseCancelAndCompletion();
    std::printf("captraw_protocol_job_scheduler_test: %d checks, %d failures\n",
                g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
