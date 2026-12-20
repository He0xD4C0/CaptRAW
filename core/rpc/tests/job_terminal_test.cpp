// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/rpc/core_control_plane.hpp"

#include "test_support.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

using captraw::protocol::AckStatus;
using captraw::protocol::FrameAck;
using captraw::protocol::JobAcquireStatus;
using captraw::protocol::JobCompleteStatus;
using captraw::protocol::LeaseAttachment;
using captraw::protocol::LeaseReadStatus;
using captraw::protocol::LeaseRole;
using captraw::protocol::RenderJob;
using captraw::protocol::SessionOpenStatus;
using captraw::protocol::StreamKind;
using captraw::protocol::TerminalSubmission;
using captraw::rpc::CoreControlPlane;
using captraw::rpc::FrameColorSpaceV2;
using captraw::rpc::FrameEncodingV2;
using captraw::rpc::JobCompletionStatus;
using captraw::rpc::TerminalBridgeStatus;
using captraw::rpc::TerminalEventMetadata;
using captraw::rpc::TerminalLeaseLayout;

std::string intentLine(const char* id, const char* session, long long generation) {
    return nlohmann::json{
        {"id", id},
        {"method", "render.intent"},
        {"params", {{"sessionId", session},
                    {"generation", generation},
                    {"adjustments", {{"exposure", 0.2}}},
                    {"view", {{"kind", "fit"}}},
                    {"displayColorSpace", "srgb"}}}}
        .dump();
}

TerminalSubmission submissionFor(const std::string& session,
                                 long long generation,
                                 StreamKind kind = StreamKind::Fit) {
    TerminalSubmission submission;
    submission.sessionId = session;
    submission.kind = kind;
    submission.generation = generation;
    LeaseAttachment base;
    base.role = LeaseRole::Base;
    base.payload = {10, 20, 30, 255, 40, 50, 60, 255, 70, 80, 90, 255,
                    100, 110, 120, 255};
    submission.attachments.push_back(std::move(base));
    return submission;
}

std::vector<TerminalLeaseLayout> layoutFor() {
    TerminalLeaseLayout layout;
    layout.x = 0;
    layout.y = 0;
    layout.width = 2;
    layout.height = 2;
    layout.rowBytes = 8;
    layout.encoding = FrameEncodingV2::Rgba8;
    layout.colorSpace = FrameColorSpaceV2::Srgb;
    return {layout};
}

TerminalEventMetadata metaFor(const std::string& jobId) {
    TerminalEventMetadata metadata;
    metadata.jobId = jobId;
    metadata.fullWidth = 2;
    metadata.fullHeight = 2;
    metadata.elapsedMs = 1.5;
    return metadata;
}

void testCompleteRenderJobLifecycle() {
    CoreControlPlane plane;
    auto& scheduler = plane.jobScheduler();
    const auto missing = plane.completeRenderJob(
        999u, submissionFor("s", 1), layoutFor(), metaFor("core-job-999"));
    CAPTRAW_CHECK(missing.status == JobCompletionStatus::InvalidJobState);
    CAPTRAW_CHECK(!missing.terminal.published() &&
                  !missing.terminal.event.has_value());
    CAPTRAW_CHECK(plane.openSession("s") == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(!nlohmann::json::parse(plane.handleLine(
        intentLine("i1", "s", 1))).contains("error"));
    RenderJob job;
    CAPTRAW_CHECK(scheduler.acquireNext(job) == JobAcquireStatus::Started);
    CAPTRAW_CHECK(job.sessionId == "s" && job.kind == StreamKind::Fit &&
                  job.generation == 1);
    const auto jobId = job.id;
    const std::string canonicalJobId = "core-job-" + std::to_string(jobId);

    const auto checkRejectedKeepingJob = [&](auto&& submission, auto&& metadata,
                                             auto&& layouts,
                                             JobCompletionStatus expected) {
        const auto result = plane.completeRenderJob(
            jobId, std::forward<decltype(submission)>(submission),
            layouts, metadata);
        CAPTRAW_CHECK(result.status == expected);
        CAPTRAW_CHECK(!result.terminal.published() &&
                      !result.terminal.eventLine.has_value());
        CAPTRAW_CHECK(scheduler.isRunning(jobId) && scheduler.runningCount() == 1u);
    };
    checkRejectedKeepingJob(submissionFor("other", 1), metaFor(canonicalJobId),
                            layoutFor(), JobCompletionStatus::InvalidInput);
    checkRejectedKeepingJob(submissionFor("s", 1, StreamKind::Detail),
                            metaFor(canonicalJobId), layoutFor(),
                            JobCompletionStatus::InvalidInput);
    checkRejectedKeepingJob(submissionFor("s", 2), metaFor(canonicalJobId),
                            layoutFor(), JobCompletionStatus::InvalidInput);
    checkRejectedKeepingJob(submissionFor("s", 1), metaFor("wrong-job"),
                            layoutFor(), JobCompletionStatus::InvalidInput);
    auto badLayout = layoutFor();
    badLayout[0].width = 0;
    checkRejectedKeepingJob(submissionFor("s", 1), metaFor(canonicalJobId),
                            badLayout, JobCompletionStatus::InvalidInput);
    CAPTRAW_CHECK(plane.metrics().liveCount == 0u);
    CAPTRAW_CHECK(plane.takeRenderEvents().empty());

    auto completed = plane.completeRenderJob(
        jobId, submissionFor("s", 1), layoutFor(), metaFor(canonicalJobId));
    CAPTRAW_CHECK(completed.status ==
                  JobCompletionStatus::PublishedAndCompleted);
    CAPTRAW_CHECK(completed.terminal.status ==
                  TerminalBridgeStatus::Published);
    CAPTRAW_CHECK(completed.terminal.published() &&
                  completed.terminal.event.has_value() &&
                  completed.terminal.eventLine.has_value());
    CAPTRAW_CHECK(completed.terminal.event->jobId == canonicalJobId);
    CAPTRAW_CHECK(completed.terminal.event->generation == 1);
    CAPTRAW_CHECK(completed.terminal.event->kind == StreamKind::Fit);
    CAPTRAW_CHECK(completed.terminal.eventLine->find("\"event\":\"render.terminal\"") !=
                  std::string::npos);
    CAPTRAW_CHECK(!scheduler.isRunning(jobId) &&
                  scheduler.runningCount() == 0u &&
                  scheduler.job(jobId) == nullptr);
    CAPTRAW_CHECK(plane.metrics().liveCount == 1u);
    CAPTRAW_CHECK(plane.takeRenderEvents().empty());
    const std::string leaseId = completed.terminal.event->leases[0].leaseId;
    CAPTRAW_CHECK(!leaseId.empty());
    const auto read = plane.readLease(leaseId);
    CAPTRAW_CHECK(read.status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(read.view.bytes == 16u);
    CAPTRAW_CHECK(read.view.role == LeaseRole::Base);

    const auto duplicate = plane.completeRenderJob(
        jobId, submissionFor("s", 1), layoutFor(), metaFor(canonicalJobId));
    CAPTRAW_CHECK(duplicate.status == JobCompletionStatus::InvalidJobState);
    CAPTRAW_CHECK(plane.metrics().liveCount == 1u);
    const auto ack = plane.coordinator().ackFrame(FrameAck{leaseId, "s", 1});
    CAPTRAW_CHECK(ack.status == AckStatus::Acknowledged &&
                  ack.acknowledged);
    CAPTRAW_CHECK(plane.metrics().liveCount == 0u);
    CAPTRAW_CHECK(plane.readLease(leaseId).status == LeaseReadStatus::NotFound);
}

void testCoordinatorRejectionKeepsJobRunning() {
    CoreControlPlane plane;
    auto& scheduler = plane.jobScheduler();
    CAPTRAW_CHECK(plane.openSession("s") == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(!nlohmann::json::parse(plane.handleLine(
        intentLine("i1", "s", 1))).contains("error"));
    RenderJob job;
    CAPTRAW_CHECK(scheduler.acquireNext(job) == JobAcquireStatus::Started);
    const std::string canonicalJobId = "core-job-" + std::to_string(job.id);
    // Publish once directly, leaving the job Running; a helper call with the
    // same identity is then rejected by the coordinator as duplicate.
    const auto direct = plane.publishTerminal(
        submissionFor("s", 1), layoutFor(), metaFor(canonicalJobId));
    CAPTRAW_CHECK(direct.published());
    CAPTRAW_CHECK(scheduler.isRunning(job.id) &&
                  plane.metrics().liveCount == 1u);
    const auto rejected = plane.completeRenderJob(
        job.id, submissionFor("s", 1), layoutFor(), metaFor(canonicalJobId));
    CAPTRAW_CHECK(rejected.status == JobCompletionStatus::CoordinatorRejected);
    CAPTRAW_CHECK(rejected.terminal.status ==
                  TerminalBridgeStatus::CoordinatorRejected);
    CAPTRAW_CHECK(rejected.terminal.coordinatorStatus ==
                  captraw::protocol::TerminalStatus::DuplicateTerminal);
    CAPTRAW_CHECK(!rejected.terminal.published() &&
                  !rejected.terminal.eventLine.has_value());
    CAPTRAW_CHECK(scheduler.isRunning(job.id) &&
                  scheduler.runningCount() == 1u);
    CAPTRAW_CHECK(plane.metrics().liveCount == 1u);
    CAPTRAW_CHECK(scheduler.completeJob(job.id) ==
                  JobCompleteStatus::Completed);
}

} // namespace

int main() {
    testCompleteRenderJobLifecycle();
    testCoordinatorRejectionKeepsJobRunning();
    return captraw::rpc::test::summary("captraw_rpc_job_terminal");
}
