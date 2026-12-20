// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/rpc/core_control_plane.hpp"
#include "captraw/rpc/terminal_codec.hpp"

#include "test_support.hpp"

#include <nlohmann/json.hpp>

#include <optional>
#include <string>

namespace {

using captraw::protocol::CancelReason;
using captraw::protocol::JobAcquireStatus;
using captraw::protocol::JobAckStatus;
using captraw::protocol::JobCompleteStatus;
using captraw::protocol::JobPriority;
using captraw::protocol::RenderJob;
using captraw::protocol::SessionOpenStatus;
using captraw::protocol::SessionStatus;
using captraw::protocol::StreamKind;
using captraw::rpc::CoreControlPlane;

std::string intentLine(const char* id, const char* session, long long generation,
                       const char* kind,
                       std::optional<const char*> priority = std::nullopt) {
    nlohmann::json params = {
        {"sessionId", session},
        {"generation", generation},
        {"adjustments", {{"exposure", 0.35}, {"curve", nlohmann::json::array()}}},
        {"artProfile", "Adobe Standard"},
        {"view", {{"kind", kind}}},
        {"displayColorSpace", "display-p3"},
    };
    if (std::string(kind) == "detail") {
        params["view"].update({{"x", 1}, {"y", 2}, {"width", 4}, {"height", 3}});
    }
    if (priority.has_value()) {
        params["priority"] = *priority;
    }
    return nlohmann::json{{"id", id},
                          {"method", "render.intent"},
                          {"params", std::move(params)}}
        .dump();
}

nlohmann::json parse(const std::string& text) {
    return nlohmann::json::parse(text);
}

bool hasError(const nlohmann::json& response, const char* code) {
    return response.contains("error") &&
           response["error"].value("code", "") == code;
}

void testAcceptancePriorityAndLifecycle() {
    CoreControlPlane plane(1u);
    auto& scheduler = plane.jobScheduler();
    CAPTRAW_CHECK(plane.openSession("s") == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(plane.openSession("s") == SessionOpenStatus::AlreadyOpen);
    CAPTRAW_CHECK(scheduler.isSessionOpen("s"));
    CAPTRAW_CHECK(scheduler.queuedCount() == 0u && scheduler.runningCount() == 0u);
    CAPTRAW_CHECK(!scheduler.watermark("s", StreamKind::Fit).has_value());

    const auto first = parse(plane.handleLine(
        intentLine("a", "s", 1, "fit", "background")));
    CAPTRAW_CHECK(!first.contains("error"));
    CAPTRAW_CHECK(first.value("result", nlohmann::json::object())
                      .value("generation", -1LL) == 1LL);
    CAPTRAW_CHECK(scheduler.queuedCount() == 1u && scheduler.runningCount() == 0u);
    CAPTRAW_CHECK(scheduler.watermark("s", StreamKind::Fit) ==
                  std::optional<std::int64_t>(1));
    CAPTRAW_CHECK(!scheduler.watermark("s", StreamKind::Detail).has_value());
    RenderJob out;
    CAPTRAW_CHECK(scheduler.acquireNext(out) == JobAcquireStatus::Started);
    CAPTRAW_CHECK(out.sessionId == "s" && out.kind == StreamKind::Fit &&
                  out.generation == 1 &&
                  out.priority == JobPriority::Background);
    const auto firstId = out.id;
    CAPTRAW_CHECK(scheduler.runningCount() == 1u &&
                  scheduler.queuedCount() == 0u);

    // Explicit interactive priority supersedes running fit generation 1.
    const auto second = parse(plane.handleLine(
        intentLine("b", "s", 2, "fit", "interactive")));
    CAPTRAW_CHECK(!second.contains("error"));
    CAPTRAW_CHECK(scheduler.watermark("s", StreamKind::Fit) ==
                  std::optional<std::int64_t>(2));
    CAPTRAW_CHECK(scheduler.queuedCount() == 1u && scheduler.runningCount() == 1u);
    CAPTRAW_CHECK(scheduler.cancelRequested(firstId));
    CAPTRAW_CHECK(scheduler.cancelReason(firstId) ==
                  std::optional<CancelReason>(CancelReason::Superseded));
    const auto events = plane.takeRenderEvents();
    CAPTRAW_CHECK(events.size() == 1u);
    CAPTRAW_CHECK(plane.takeRenderEvents().empty());
    if (events.size() == 1u) {
        const auto event = parse(events[0]);
        CAPTRAW_CHECK(event.value("event", "") == "render.superseded");
        CAPTRAW_CHECK(event.value("sessionId", "") == "s");
        CAPTRAW_CHECK(event.value("generation", -1LL) == 1LL);
        CAPTRAW_CHECK(event.value("supersededBy", -1LL) == 2LL);
        CAPTRAW_CHECK(event.value("kind", "") == "fit");
        CAPTRAW_CHECK(event.value("jobId", "") ==
                      "core-job-" + std::to_string(firstId));
    }

    // Stale requests are rejected before either state machine changes.
    const auto staleSame = parse(plane.handleLine(
        intentLine("c", "s", 2, "fit", "interactive")));
    CAPTRAW_CHECK(hasError(staleSame, "stale_generation"));
    const auto staleOld = parse(plane.handleLine(
        intentLine("d", "s", 1, "fit", "background")));
    CAPTRAW_CHECK(hasError(staleOld, "stale_generation"));
    CAPTRAW_CHECK(plane.takeRenderEvents().empty());
    CAPTRAW_CHECK(scheduler.queuedCount() == 1u && scheduler.runningCount() == 1u);
    CAPTRAW_CHECK(scheduler.watermark("s", StreamKind::Fit) ==
                  std::optional<std::int64_t>(2));

    // Detail defaults to Detail priority and is an independent stream.
    const auto detail = parse(plane.handleLine(intentLine("e", "s", 1, "detail")));
    CAPTRAW_CHECK(!detail.contains("error"));
    CAPTRAW_CHECK(plane.takeRenderEvents().empty());
    CAPTRAW_CHECK(scheduler.watermark("s", StreamKind::Detail) ==
                  std::optional<std::int64_t>(1));
    CAPTRAW_CHECK(scheduler.queuedCount() == 2u && scheduler.runningCount() == 1u);
    CAPTRAW_CHECK(scheduler.acquireNext(out) == JobAcquireStatus::CapacityFull);

    // New fit generation 2 only starts after old generation 1 is acked.
    CAPTRAW_CHECK(scheduler.acknowledgeCancel(firstId) ==
                  JobAckStatus::Acknowledged);
    CAPTRAW_CHECK(scheduler.acquireNext(out) == JobAcquireStatus::Started);
    CAPTRAW_CHECK(out.kind == StreamKind::Fit && out.generation == 2 &&
                  out.priority == JobPriority::Interactive &&
                  out.id != firstId);
    CAPTRAW_CHECK(scheduler.runningCount() == 1u && scheduler.queuedCount() == 1u);
    CAPTRAW_CHECK(scheduler.completeJob(out.id) ==
                  JobCompleteStatus::Completed);
    CAPTRAW_CHECK(scheduler.acquireNext(out) == JobAcquireStatus::Started);
    CAPTRAW_CHECK(out.kind == StreamKind::Detail && out.generation == 1 &&
                  out.priority == JobPriority::Detail);
    CAPTRAW_CHECK(scheduler.completeJob(out.id) ==
                  JobCompleteStatus::Completed);

    // Close mirrors both machines and marks a running job SessionClosed.
    const auto third = parse(plane.handleLine(
        intentLine("f", "s", 3, "fit", "interactive")));
    CAPTRAW_CHECK(!third.contains("error"));
    CAPTRAW_CHECK(scheduler.acquireNext(out) == JobAcquireStatus::Started);
    const auto runningId = out.id;
    CAPTRAW_CHECK(out.generation == 3);
    const auto detail2 = parse(plane.handleLine(
        intentLine("g", "s", 2, "detail", "background")));
    CAPTRAW_CHECK(!detail2.contains("error"));
    CAPTRAW_CHECK(scheduler.queuedCount() == 1u && scheduler.runningCount() == 1u);
    const auto closed = plane.closeSession("s");
    CAPTRAW_CHECK(closed.closed);
    CAPTRAW_CHECK(plane.takeRenderEvents().empty());
    CAPTRAW_CHECK(!plane.isSessionOpen("s"));
    CAPTRAW_CHECK(!scheduler.isSessionOpen("s"));
    CAPTRAW_CHECK(scheduler.queuedCount() == 0u && scheduler.runningCount() == 1u);
    CAPTRAW_CHECK(scheduler.cancelRequested(runningId));
    CAPTRAW_CHECK(scheduler.cancelReason(runningId) ==
                  std::optional<CancelReason>(CancelReason::SessionClosed));
    CAPTRAW_CHECK(!scheduler.watermark("s", StreamKind::Fit).has_value());
    CAPTRAW_CHECK(!scheduler.watermark("s", StreamKind::Detail).has_value());
    CAPTRAW_CHECK(scheduler.acquireNext(out) == JobAcquireStatus::CapacityFull);
    CAPTRAW_CHECK(scheduler.acknowledgeCancel(runningId) ==
                  JobAckStatus::Acknowledged);

    // Reopen starts fresh generations; old acked jobs no longer block.
    CAPTRAW_CHECK(plane.openSession("s") == SessionOpenStatus::Opened);
    const auto reopened = parse(plane.handleLine(
        intentLine("h", "s", 1, "fit", "background")));
    CAPTRAW_CHECK(!reopened.contains("error"));
    CAPTRAW_CHECK(scheduler.acquireNext(out) == JobAcquireStatus::Started);
    CAPTRAW_CHECK(out.generation == 1 && out.kind == StreamKind::Fit &&
                  out.priority == JobPriority::Background &&
                  out.id != runningId);
    CAPTRAW_CHECK(scheduler.completeJob(out.id) ==
                  JobCompleteStatus::Completed);
}

void testCoordinatorRejectionRestoresSchedulerSnapshot() {
    CoreControlPlane plane(1u);
    auto& scheduler = plane.jobScheduler();
    CAPTRAW_CHECK(plane.openSession("s") == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(scheduler.isSessionOpen("s"));
    // Deliberately close only the coordinator to force a post-snapshot
    // rejection after the scheduler has accepted the queued job.
    const auto forced = plane.coordinator().closeSession("s");
    CAPTRAW_CHECK(forced.closed);
    CAPTRAW_CHECK(!plane.coordinator().isSessionOpen("s"));
    CAPTRAW_CHECK(scheduler.isSessionOpen("s"));
    const auto rejected = parse(plane.handleLine(
        intentLine("x", "s", 5, "fit", "background")));
    CAPTRAW_CHECK(hasError(rejected, "invalid_request"));
    CAPTRAW_CHECK(plane.takeRenderEvents().empty());
    CAPTRAW_CHECK(scheduler.queuedCount() == 0u &&
                  scheduler.runningCount() == 0u);
    CAPTRAW_CHECK(!scheduler.watermark("s", StreamKind::Fit).has_value());
    CAPTRAW_CHECK(scheduler.isSessionOpen("s"));

    // Reopening through the control plane re-synchronizes the mirrors.
    CAPTRAW_CHECK(plane.openSession("s") == SessionOpenStatus::Opened);
    const auto accepted = parse(plane.handleLine(
        intentLine("y", "s", 1, "fit")));
    CAPTRAW_CHECK(!accepted.contains("error"));
    CAPTRAW_CHECK(scheduler.queuedCount() == 1u);
    CAPTRAW_CHECK(scheduler.watermark("s", StreamKind::Fit) ==
                  std::optional<std::int64_t>(1));
    RenderJob out;
    CAPTRAW_CHECK(scheduler.acquireNext(out) == JobAcquireStatus::Started);
    CAPTRAW_CHECK(out.generation == 1 &&
                  out.priority == JobPriority::Interactive);
    CAPTRAW_CHECK(scheduler.completeJob(out.id) ==
                  JobCompleteStatus::Completed);
}

void testPreemptionDoesNotEmitSupersession() {
    CoreControlPlane plane(1u);
    auto& scheduler = plane.jobScheduler();
    CAPTRAW_CHECK(plane.openSession("a") == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(plane.openSession("b") == SessionOpenStatus::Opened);
    const auto low = parse(plane.handleLine(
        intentLine("l", "a", 1, "fit", "background")));
    CAPTRAW_CHECK(!low.contains("error"));
    RenderJob out;
    CAPTRAW_CHECK(scheduler.acquireNext(out) == JobAcquireStatus::Started);
    const auto lowId = out.id;
    const auto high = parse(plane.handleLine(
        intentLine("h", "b", 1, "fit", "interactive")));
    CAPTRAW_CHECK(!high.contains("error"));
    CAPTRAW_CHECK(scheduler.cancelRequested(lowId));
    CAPTRAW_CHECK(scheduler.cancelReason(lowId) ==
                  std::optional<CancelReason>(CancelReason::Preempted));
    // Preemption is not a same-stream generation supersession.
    CAPTRAW_CHECK(plane.takeRenderEvents().empty());
    CAPTRAW_CHECK(scheduler.acknowledgeCancel(lowId) ==
                  JobAckStatus::Acknowledged);
    CAPTRAW_CHECK(scheduler.acquireNext(out) == JobAcquireStatus::Started);
    CAPTRAW_CHECK(out.sessionId == "b" && out.generation == 1 &&
                  out.priority == JobPriority::Interactive);
}

void testRenderFailureQueuesErrorAndCompletesRunningJob() {
    CoreControlPlane plane(1u);
    auto& scheduler = plane.jobScheduler();
    CAPTRAW_CHECK(plane.openSession("s") == SessionOpenStatus::Opened);
    const auto accepted = parse(plane.handleLine(
        intentLine("f1", "s", 1, "fit", "interactive")));
    CAPTRAW_CHECK(!accepted.contains("error"));
    RenderJob out;
    CAPTRAW_CHECK(scheduler.acquireNext(out) == JobAcquireStatus::Started);
    const auto jobId = out.id;
    CAPTRAW_CHECK(plane.failRenderJob(jobId, "", "renderer failed") ==
                  captraw::rpc::JobFailureStatus::InvalidArgument);
    CAPTRAW_CHECK(plane.failRenderJob(jobId, "render_failed", "") ==
                  captraw::rpc::JobFailureStatus::InvalidArgument);
    CAPTRAW_CHECK(scheduler.isRunning(jobId));
    CAPTRAW_CHECK(scheduler.runningCount() == 1u);
    CAPTRAW_CHECK(plane.takeRenderEvents().empty());

    CAPTRAW_CHECK(plane.failRenderJob(jobId, "render_failed",
                                      "renderer failed", true) ==
                  captraw::rpc::JobFailureStatus::Queued);
    CAPTRAW_CHECK(scheduler.runningCount() == 0u);
    CAPTRAW_CHECK(scheduler.job(jobId) == nullptr);
    const auto events = plane.takeRenderEvents();
    CAPTRAW_CHECK(events.size() == 1u);
    CAPTRAW_CHECK(plane.takeRenderEvents().empty());
    if (events.size() != 1u) return;
    const auto event = parse(events[0]);
    CAPTRAW_CHECK(event.value("event", "") == "render.error");
    CAPTRAW_CHECK(event.value("sessionId", "") == "s");
    CAPTRAW_CHECK(event.value("generation", -1LL) == 1LL);
    CAPTRAW_CHECK(event.value("jobId", "") ==
                  "core-job-" + std::to_string(jobId));
    CAPTRAW_CHECK(event.value("kind", "") == "fit");
    CAPTRAW_CHECK(event.value("code", "") == "render_failed");
    CAPTRAW_CHECK(event.value("message", "") == "renderer failed");
    CAPTRAW_CHECK(event.value("retryable", false) == true);
    CAPTRAW_CHECK(std::holds_alternative<captraw::rpc::RenderErrorV2>(
        captraw::rpc::decodeRenderErrorV2(event)));
    CAPTRAW_CHECK(plane.failRenderJob(jobId, "render_failed",
                                      "renderer failed") ==
                  captraw::rpc::JobFailureStatus::NotFound);

    const auto next = parse(plane.handleLine(
        intentLine("f2", "s", 2, "fit", "interactive")));
    CAPTRAW_CHECK(!next.contains("error"));
    CAPTRAW_CHECK(scheduler.queuedCount() == 1u);
    // A queued (not yet running) job cannot be failed.
    CAPTRAW_CHECK(plane.failRenderJob(jobId + 1u, "render_failed",
                                      "renderer failed") ==
                  captraw::rpc::JobFailureStatus::InvalidState);
    CAPTRAW_CHECK(scheduler.queuedCount() == 1u);
    CAPTRAW_CHECK(scheduler.acquireNext(out) == JobAcquireStatus::Started);
    CAPTRAW_CHECK(out.id == jobId + 1u && out.generation == 2);
    CAPTRAW_CHECK(scheduler.completeJob(out.id) ==
                  JobCompleteStatus::Completed);
    CAPTRAW_CHECK(plane.takeRenderEvents().empty());
}

void testDefaultFitAndDetailConcurrency() {
    CoreControlPlane plane;
    auto& scheduler = plane.jobScheduler();
    CAPTRAW_CHECK(scheduler.maxRunning() == 2u);
    CAPTRAW_CHECK(plane.openSession("s") == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(!parse(plane.handleLine(
        intentLine("fit-1", "s", 1, "fit", "interactive"))).contains("error"));
    CAPTRAW_CHECK(!parse(plane.handleLine(
        intentLine("detail-1", "s", 1, "detail"))).contains("error"));
    CAPTRAW_CHECK(scheduler.queuedCount() == 2u && scheduler.runningCount() == 0u);
    RenderJob first;
    RenderJob second;
    CAPTRAW_CHECK(scheduler.acquireNext(first) == JobAcquireStatus::Started);
    CAPTRAW_CHECK(scheduler.acquireNext(second) == JobAcquireStatus::Started);
    CAPTRAW_CHECK(scheduler.runningCount() == 2u && scheduler.queuedCount() == 0u);
    CAPTRAW_CHECK(first.kind == StreamKind::Fit &&
                  first.priority == JobPriority::Interactive);
    CAPTRAW_CHECK(second.kind == StreamKind::Detail &&
                  second.priority == JobPriority::Detail);
    CAPTRAW_CHECK(first.id != second.id);
    RenderJob extra;
    CAPTRAW_CHECK(scheduler.acquireNext(extra) == JobAcquireStatus::CapacityFull);
    CAPTRAW_CHECK(scheduler.completeJob(first.id) ==
                  JobCompleteStatus::Completed);
    CAPTRAW_CHECK(scheduler.completeJob(second.id) ==
                  JobCompleteStatus::Completed);
    CAPTRAW_CHECK(scheduler.runningCount() == 0u);

    CoreControlPlane normalized(0u);
    CAPTRAW_CHECK(normalized.jobScheduler().maxRunning() == 1u);
}

void testFailureWinsRaceAgainstCancelRequest() {
    CoreControlPlane plane(1u);
    auto& scheduler = plane.jobScheduler();
    RenderJob out;
    CAPTRAW_CHECK(plane.openSession("s") == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(!parse(plane.handleLine(
        intentLine("r1", "s", 1, "fit", "interactive"))).contains("error"));
    CAPTRAW_CHECK(scheduler.acquireNext(out) == JobAcquireStatus::Started);
    const auto oldId = out.id;
    CAPTRAW_CHECK(!parse(plane.handleLine(
        intentLine("r2", "s", 2, "fit", "interactive"))).contains("error"));
    CAPTRAW_CHECK(scheduler.cancelRequested(oldId));
    CAPTRAW_CHECK(scheduler.cancelReason(oldId) ==
                  std::optional<CancelReason>(CancelReason::Superseded));
    CAPTRAW_CHECK(scheduler.queuedCount() == 1u && scheduler.runningCount() == 1u);

    // The renderer reports failure before acknowledging cancellation.
    CAPTRAW_CHECK(plane.failRenderJob(oldId, "render_failed",
                                      "renderer failed before cancel ack",
                                      false) ==
                  captraw::rpc::JobFailureStatus::Queued);
    CAPTRAW_CHECK(!scheduler.cancelRequested(oldId));
    CAPTRAW_CHECK(scheduler.job(oldId) == nullptr &&
                  scheduler.runningCount() == 0u &&
                  scheduler.queuedCount() == 1u);
    const auto events = plane.takeRenderEvents();
    CAPTRAW_CHECK(events.size() == 2u);
    CAPTRAW_CHECK(plane.takeRenderEvents().empty());
    if (events.size() == 2u) {
        const auto superseded = parse(events[0]);
        const auto failed = parse(events[1]);
        CAPTRAW_CHECK(superseded.value("event", "") == "render.superseded");
        CAPTRAW_CHECK(superseded.value("generation", -1LL) == 1LL);
        CAPTRAW_CHECK(superseded.value("supersededBy", -1LL) == 2LL);
        CAPTRAW_CHECK(failed.value("event", "") == "render.error");
        CAPTRAW_CHECK(failed.value("generation", -1LL) == 1LL);
        CAPTRAW_CHECK(failed.value("jobId", "") ==
                      "core-job-" + std::to_string(oldId));
        CAPTRAW_CHECK(failed.value("code", "") == "render_failed");
        CAPTRAW_CHECK(failed.value("message", "") ==
                      "renderer failed before cancel ack");
        CAPTRAW_CHECK(failed.value("retryable", true) == false);
    }
    // Late cancel acknowledgement finds no job; generation 2 still starts.
    CAPTRAW_CHECK(scheduler.acknowledgeCancel(oldId) ==
                  JobAckStatus::NotFound);
    CAPTRAW_CHECK(plane.failRenderJob(oldId, "late", "late") ==
                  captraw::rpc::JobFailureStatus::NotFound);
    CAPTRAW_CHECK(scheduler.acquireNext(out) == JobAcquireStatus::Started);
    CAPTRAW_CHECK(out.generation == 2);
    CAPTRAW_CHECK(scheduler.completeJob(out.id) ==
                  JobCompleteStatus::Completed);
    CAPTRAW_CHECK(plane.takeRenderEvents().empty());
}

void testCloseUnknownAndMirrorRecovery() {
    CoreControlPlane plane(1u);
    auto& scheduler = plane.jobScheduler();
    CAPTRAW_CHECK(plane.openSession("s") == SessionOpenStatus::Opened);
    const auto unknown = plane.closeSession("missing");
    CAPTRAW_CHECK(!unknown.closed);
    CAPTRAW_CHECK(scheduler.isSessionOpen("s") && plane.isSessionOpen("s"));
    const auto closed = plane.closeSession("s");
    CAPTRAW_CHECK(closed.closed);
    CAPTRAW_CHECK(!scheduler.isSessionOpen("s") && !plane.isSessionOpen("s"));
    const auto again = plane.closeSession("s");
    CAPTRAW_CHECK(!again.closed);
    CAPTRAW_CHECK(!scheduler.isSessionOpen("s") && !plane.isSessionOpen("s"));
    // If only the scheduler was closed out-of-band, closing the plane still
    // reaches and closes the coordinator without reopening the scheduler.
    CAPTRAW_CHECK(plane.openSession("s") == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(scheduler.closeSession("s").closed);
    CAPTRAW_CHECK(!scheduler.isSessionOpen("s") && plane.isSessionOpen("s"));
    const auto coordinatorOnly = plane.closeSession("s");
    CAPTRAW_CHECK(coordinatorOnly.closed);
    CAPTRAW_CHECK(!scheduler.isSessionOpen("s") && !plane.isSessionOpen("s"));
}

void testRenderEventQueueBackpressure() {
    CoreControlPlane plane(1u);
    auto& scheduler = plane.jobScheduler();
    CAPTRAW_CHECK(plane.openSession("s") == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(plane.pendingRenderEventCount() == 0u);
    CAPTRAW_CHECK(!parse(plane.handleLine(
        intentLine("bp1", "s", 1, "fit", "interactive"))).contains("error"));
    RenderJob current;
    CAPTRAW_CHECK(scheduler.acquireNext(current) == JobAcquireStatus::Started);
    bool filled = true;
    for (long long generation = 2;
         generation <= static_cast<long long>(
                           captraw::rpc::CoreRpcDispatcher::kRenderEventCapacity) + 1;
         ++generation) {
        const auto accepted = parse(plane.handleLine(
            intentLine("bp", "s", generation, "fit", "interactive")));
        if (accepted.contains("error") ||
            scheduler.acknowledgeCancel(current.id) !=
                JobAckStatus::Acknowledged ||
            scheduler.acquireNext(current) != JobAcquireStatus::Started) {
            filled = false;
            break;
        }
    }
    CAPTRAW_CHECK(filled);
    CAPTRAW_CHECK(plane.pendingRenderEventCount() ==
                  captraw::rpc::CoreRpcDispatcher::kRenderEventCapacity);
    CAPTRAW_CHECK(scheduler.runningCount() == 1u && scheduler.queuedCount() == 0u);
    CAPTRAW_CHECK(current.generation == static_cast<std::int64_t>(
                                           captraw::rpc::CoreRpcDispatcher::kRenderEventCapacity) +
                                           1);

    // Failing a running job shares the same hard queue bound: the job stays
    // Running and no render.error is queued until the caller drains.
    CAPTRAW_CHECK(plane.failRenderJob(current.id, "render_failed",
                                      "queue full probe", true) ==
                  captraw::rpc::JobFailureStatus::QueueFull);
    CAPTRAW_CHECK(plane.pendingRenderEventCount() ==
                  captraw::rpc::CoreRpcDispatcher::kRenderEventCapacity);
    CAPTRAW_CHECK(scheduler.isRunning(current.id));
    CAPTRAW_CHECK(!scheduler.cancelRequested(current.id));

    const auto blocked = parse(plane.handleLine(
        intentLine("bp-full", "s", current.generation + 1, "fit",
                   "interactive")));
    CAPTRAW_CHECK(hasError(blocked, "internal_error"));
    CAPTRAW_CHECK(blocked["error"].value("message", "").find("queue full") !=
                  std::string::npos);
    CAPTRAW_CHECK(plane.pendingRenderEventCount() ==
                  captraw::rpc::CoreRpcDispatcher::kRenderEventCapacity);
    CAPTRAW_CHECK(scheduler.watermark("s", StreamKind::Fit) ==
                  std::optional<std::int64_t>(current.generation));
    CAPTRAW_CHECK(!scheduler.cancelRequested(current.id));
    CAPTRAW_CHECK(scheduler.runningCount() == 1u && scheduler.queuedCount() == 0u);

    auto drained = plane.takeRenderEvents();
    CAPTRAW_CHECK(drained.size() == captraw::rpc::CoreRpcDispatcher::kRenderEventCapacity);
    CAPTRAW_CHECK(plane.pendingRenderEventCount() == 0u);
    CAPTRAW_CHECK(parse(drained.front()).value("generation", -1LL) == 1LL);
    CAPTRAW_CHECK(parse(drained.back()).value("generation", -1LL) ==
                  current.generation - 1);
    CAPTRAW_CHECK(parse(drained.back()).value("supersededBy", -1LL) ==
                  current.generation);

    const auto retried = parse(plane.handleLine(
        intentLine("bp-retry", "s", current.generation + 1, "fit",
                   "interactive")));
    CAPTRAW_CHECK(!retried.contains("error"));
    CAPTRAW_CHECK(plane.pendingRenderEventCount() == 1u);
    CAPTRAW_CHECK(scheduler.cancelReason(current.id) ==
                  std::optional<CancelReason>(CancelReason::Superseded));
    CAPTRAW_CHECK(plane.takeRenderEvents().size() == 1u);
    CAPTRAW_CHECK(scheduler.acknowledgeCancel(current.id) ==
                  JobAckStatus::Acknowledged);
    RenderJob next;
    CAPTRAW_CHECK(scheduler.acquireNext(next) == JobAcquireStatus::Started);
    CAPTRAW_CHECK(next.generation == current.generation + 1);
    CAPTRAW_CHECK(scheduler.completeJob(next.id) ==
                  JobCompleteStatus::Completed);
}

} // namespace

int main() {
    testAcceptancePriorityAndLifecycle();
    testCoordinatorRejectionRestoresSchedulerSnapshot();
    testPreemptionDoesNotEmitSupersession();
    testRenderFailureQueuesErrorAndCompletesRunningJob();
    testDefaultFitAndDetailConcurrency();
    testFailureWinsRaceAgainstCancelRequest();
    testCloseUnknownAndMirrorRecovery();
    testRenderEventQueueBackpressure();
    return captraw::rpc::test::summary("captraw_rpc_scheduler_wiring");
}
