// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/rpc/core_control_plane.hpp"

#include "captraw/rpc/terminal_codec.hpp"

#include "test_support.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace {

using captraw::protocol::ExpireStatus;
using captraw::protocol::IntentCoordinator;
using captraw::protocol::LeaseAttachment;
using captraw::protocol::LeaseReadStatus;
using captraw::protocol::LeaseRole;
using captraw::protocol::LeaseView;
using captraw::protocol::SessionCloseReason;
using captraw::protocol::SessionOpenStatus;
using captraw::protocol::StreamKind;
using captraw::protocol::TerminalSubmission;
using captraw::rpc::AcceptedIntentResponse;
using captraw::rpc::CodecError;
using captraw::rpc::CoreControlPlane;
using captraw::rpc::decodeRenderTerminalV2;
using captraw::rpc::FrameColorSpaceV2;
using captraw::rpc::FrameEncodingV2;
using captraw::rpc::FrameLeaseV2;
using captraw::rpc::RenderTerminalV2;
using captraw::rpc::TerminalBridgeResult;
using captraw::rpc::TerminalBridgeStatus;
using captraw::rpc::TerminalEventMetadata;
using captraw::rpc::TerminalLeaseLayout;

[[nodiscard]] nlohmann::json parse(const std::string& text) {
    return nlohmann::json::parse(text);
}

[[nodiscard]] bool isError(const nlohmann::json& response, const char* code) {
    return response.contains("error") &&
           response.at("error").value("code", "") == code;
}

[[nodiscard]] std::string intentLine(const char* id, const std::string& session,
                                     long long generation, const char* kind) {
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
    return nlohmann::json{{"id", id},
                          {"method", "render.intent"},
                          {"params", std::move(params)}}
        .dump();
}

[[nodiscard]] std::string ackLine(const std::string& id, const std::string& leaseId,
                                  const std::string& session, long long generation) {
    return nlohmann::json{{"id", id},
                          {"method", "frame.ack"},
                          {"params", {{"leaseId", leaseId},
                                      {"sessionId", session},
                                      {"generation", generation}}}}
        .dump();
}

[[nodiscard]] TerminalSubmission baseSubmission(const std::string& session,
                                                StreamKind kind, long long generation) {
    TerminalSubmission submission;
    submission.sessionId = session;
    submission.kind = kind;
    submission.generation = generation;
    LeaseAttachment base;
    base.role = LeaseRole::Base;
    base.payload = {10, 20, 30, 255, 40, 50, 60, 255, 70, 80, 90, 255, 100, 110,
                    120, 255};
    submission.attachments.push_back(std::move(base));
    return submission;
}

[[nodiscard]] TerminalLeaseLayout baseLayout() {
    TerminalLeaseLayout layout;
    layout.x = 0;
    layout.y = 0;
    layout.width = 2;
    layout.height = 2;
    layout.rowBytes = 8;
    layout.encoding = FrameEncodingV2::Rgba8;
    layout.colorSpace = FrameColorSpaceV2::Srgb;
    return layout;
}

[[nodiscard]] TerminalEventMetadata metadataFor(const char* jobId) {
    TerminalEventMetadata metadata;
    metadata.jobId = jobId;
    metadata.fullWidth = 2;
    metadata.fullHeight = 2;
    metadata.elapsedMs = 1.5;
    metadata.curveHistogram = captraw::rpc::CurveHistogramV2{
        std::vector<double>{0.0, 0.5, 1.0}};
    metadata.trace = captraw::rpc::PreviewTraceV2{{"rtMs", 1.0}, {"totalMs", 1.5}};
    return metadata;
}

void testFullLineCycle() {
    CoreControlPlane plane;
    CAPTRAW_CHECK(plane.openSession("session-7f3a") == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(plane.openSession("session-7f3a") == SessionOpenStatus::AlreadyOpen);
    CAPTRAW_CHECK(plane.isSessionOpen("session-7f3a"));
    CAPTRAW_CHECK(!plane.isSessionOpen("other"));
    CAPTRAW_CHECK(plane.metrics().added == 0);

    const std::string intent =
        intentLine("intent-41", "session-7f3a", 41, "fit");
    AcceptedIntentResponse context;
    context.artProfile = "Rendered Profile";
    context.lensStatus = nlohmann::json{{"cameraMake", "Nikon"}};
    context.geometry = nlohmann::json{{"rotation", 0}};
    const nlohmann::json accepted = parse(plane.handleLine(intent, &context));
    CAPTRAW_CHECK(!accepted.contains("error"));
    CAPTRAW_CHECK(accepted.at("id") == "intent-41");
    CAPTRAW_CHECK(accepted.at("result").at("sessionId") == "session-7f3a");
    CAPTRAW_CHECK(accepted.at("result").at("generation") == 41);
    CAPTRAW_CHECK(accepted.at("result").at("artProfile") == "Rendered Profile");
    CAPTRAW_CHECK(accepted.at("result").at("lensStatus").at("cameraMake") == "Nikon");
    CAPTRAW_CHECK(accepted.at("result").at("geometry").at("rotation") == 0);
    CAPTRAW_CHECK(plane.coordinator().shouldPublish("session-7f3a", StreamKind::Fit, 41));
    CAPTRAW_CHECK(!plane.coordinator().shouldPublish("session-7f3a", StreamKind::Detail, 41));

    // Independent Detail stream is accepted with the same generation.
    const nlohmann::json detail =
        parse(plane.handleLine(intentLine("detail-41", "session-7f3a", 41, "detail")));
    CAPTRAW_CHECK(!detail.contains("error"));
    CAPTRAW_CHECK(plane.coordinator().shouldPublish("session-7f3a", StreamKind::Detail, 41));
    CAPTRAW_CHECK(plane.coordinator().shouldPublish("session-7f3a", StreamKind::Fit, 41));

    const TerminalBridgeResult published = plane.publishTerminal(
        baseSubmission("session-7f3a", StreamKind::Fit, 41), {baseLayout()},
        metadataFor("job-41"));
    CAPTRAW_CHECK(published.status == TerminalBridgeStatus::Published);
    CAPTRAW_CHECK(published.published());
    CAPTRAW_CHECK(published.event.has_value());
    CAPTRAW_CHECK(published.eventLine.has_value());
    CAPTRAW_CHECK(published.error.empty());
    CAPTRAW_CHECK(plane.metrics().liveCount == 1);
    CAPTRAW_CHECK(plane.metrics().liveBytes == 16);
    if (!published.eventLine.has_value() || !published.event.has_value()) {
        return;
    }
    CAPTRAW_CHECK(published.eventLine->find('\n') == std::string::npos);
    const nlohmann::json eventJson = parse(*published.eventLine);
    CAPTRAW_CHECK(eventJson.at("event") == "render.terminal");
    CAPTRAW_CHECK(eventJson.at("jobId") == "job-41");
    CAPTRAW_CHECK(eventJson.at("leases").size() == 1);
    const auto decoded = decodeRenderTerminalV2(eventJson);
    CAPTRAW_CHECK(std::holds_alternative<RenderTerminalV2>(decoded));
    if (!std::holds_alternative<RenderTerminalV2>(decoded)) {
        return;
    }
    const RenderTerminalV2& event = std::get<RenderTerminalV2>(decoded);
    CAPTRAW_CHECK(event.sessionId == "session-7f3a");
    CAPTRAW_CHECK(event.generation == 41);
    CAPTRAW_CHECK(event.kind == StreamKind::Fit);
    CAPTRAW_CHECK(event.leases.size() == 1);
    if (event.leases.size() != 1) {
        return;
    }
    const FrameLeaseV2& lease = event.leases[0];
    const std::string leaseId = lease.leaseId;
    CAPTRAW_CHECK(lease.role == LeaseRole::Base);
    CAPTRAW_CHECK(lease.encoding == FrameEncodingV2::Rgba8);
    CAPTRAW_CHECK(lease.colorSpace == FrameColorSpaceV2::Srgb);
    CAPTRAW_CHECK(lease.width == 2 && lease.height == 2 && lease.rowBytes == 8);

    const auto read = plane.readLease(leaseId);
    CAPTRAW_CHECK(read.status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(read.view.bytes == 16);
    CAPTRAW_CHECK(read.view.role == LeaseRole::Base);
    if (read.status == LeaseReadStatus::Ok && read.view.bytes == 16) {
        const std::vector<std::uint8_t> expected = {10, 20, 30, 255, 40, 50, 60, 255,
                                                    70, 80, 90, 255, 100, 110, 120, 255};
        bool equal = true;
        for (std::size_t i = 0; i < expected.size(); ++i) {
            equal = equal && read.view.data[i] == expected[i];
        }
        CAPTRAW_CHECK(equal);
    }

    const nlohmann::json ack = parse(
        plane.handleLine(ackLine("ack-41", leaseId, "session-7f3a", 41)));
    CAPTRAW_CHECK(!ack.contains("error"));
    CAPTRAW_CHECK(ack.at("result").at("leaseId") == leaseId);
    CAPTRAW_CHECK(ack.at("result").at("acknowledged") == true);
    CAPTRAW_CHECK(plane.readLease(leaseId).status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(plane.metrics().liveCount == 0);
    CAPTRAW_CHECK(plane.metrics().acks == 1);

    const nlohmann::json duplicate = parse(
        plane.handleLine(ackLine("ack-42", leaseId, "session-7f3a", 41)));
    CAPTRAW_CHECK(!duplicate.contains("error"));
    CAPTRAW_CHECK(duplicate.at("result").at("acknowledged") == false);
    CAPTRAW_CHECK(plane.metrics().doubleAck == 1);

    // A newer accepted generation on the same stream can issue another lease.
    CAPTRAW_CHECK(
        !parse(plane.handleLine(intentLine("intent-42", "session-7f3a", 42, "fit")))
             .contains("error"));
    const TerminalBridgeResult second = plane.publishTerminal(
        baseSubmission("session-7f3a", StreamKind::Fit, 42), {baseLayout()},
        metadataFor("job-42"));
    CAPTRAW_CHECK(second.published());
    CAPTRAW_CHECK(plane.metrics().liveCount == 1);
    if (second.event.has_value() && second.event->leases.size() == 1) {
        const std::string secondLease = second.event->leases[0].leaseId;
        CAPTRAW_CHECK(plane.expireLease(secondLease, "session-7f3a", 42) ==
                      ExpireStatus::Expired);
        const nlohmann::json late =
            parse(plane.handleLine(ackLine("ack-late", secondLease, "session-7f3a", 42)));
        CAPTRAW_CHECK(!late.contains("error"));
        CAPTRAW_CHECK(late.at("result").at("acknowledged") == false);
        CAPTRAW_CHECK(plane.readLease(secondLease).status == LeaseReadStatus::Expired);
    }

    const auto closed = plane.closeSession("session-7f3a",
                                           SessionCloseReason::Disconnected);
    CAPTRAW_CHECK(closed.closed);
    CAPTRAW_CHECK(!plane.isSessionOpen("session-7f3a"));
    CAPTRAW_CHECK(plane.metrics().liveCount == 0);
    CAPTRAW_CHECK(plane.metrics().liveBytes == 0);
    CAPTRAW_CHECK(!parse(plane.handleLine(
                        intentLine("closed", "session-7f3a", 99, "fit")))
                      .contains("result"));
    CAPTRAW_CHECK(parse(plane.handleLine(
                        intentLine("closed", "session-7f3a", 99, "fit")))
                      .contains("error"));
}

void testRejectedInputsDoNotAdvanceState() {
    CoreControlPlane plane;
    CAPTRAW_CHECK(isError(parse(plane.handleLine(
                              intentLine("closed", "missing", 1, "fit"))),
                          "invalid_request"));
    CAPTRAW_CHECK(isError(parse(plane.handleLine("not json")), "parse_error"));
    CAPTRAW_CHECK(isError(parse(plane.handleLine(
                              R"({"id":"x","method":"unknown","params":{}})")),
                          "unknown_method"));
    CAPTRAW_CHECK(plane.metrics().added == 0);

    CAPTRAW_CHECK(plane.openSession("s") == SessionOpenStatus::Opened);
    const nlohmann::json firstAccepted =
        parse(plane.handleLine(intentLine("i-1", "s", 1, "fit"), nullptr));
    CAPTRAW_CHECK(!firstAccepted.contains("error"));
    CAPTRAW_CHECK(plane.coordinator().shouldPublish("s", StreamKind::Fit, 1));

    // Invalid accepted context is rejected before submitIntent.
    const std::string line2 = intentLine("i-2", "s", 2, "fit");
    AcceptedIntentResponse badContext;
    badContext.lensStatus = nlohmann::json::array({1});
    CAPTRAW_CHECK(isError(parse(plane.handleLine(line2, &badContext)),
                          "internal_error"));
    CAPTRAW_CHECK(!plane.coordinator().shouldPublish("s", StreamKind::Fit, 2));
    CAPTRAW_CHECK(plane.coordinator().shouldPublish("s", StreamKind::Fit, 1));
    AcceptedIntentResponse goodContext;
    goodContext.artProfile = "Ready";
    const nlohmann::json accepted2 = parse(plane.handleLine(line2, &goodContext));
    CAPTRAW_CHECK(!accepted2.contains("error"));
    CAPTRAW_CHECK(accepted2.at("result").at("artProfile") == "Ready");

    // Invalid layout pre-validation: rowBytes does not match width * bpp.
    TerminalLeaseLayout badLayout = baseLayout();
    badLayout.rowBytes = 12;
    const TerminalBridgeResult invalid = plane.publishTerminal(
        baseSubmission("s", StreamKind::Fit, 2), {badLayout}, metadataFor("job-bad"));
    CAPTRAW_CHECK(invalid.status == TerminalBridgeStatus::InvalidInput);
    CAPTRAW_CHECK(!invalid.coordinatorStatus.has_value());
    CAPTRAW_CHECK(!invalid.event.has_value());
    CAPTRAW_CHECK(plane.metrics().added == 0);
    CAPTRAW_CHECK(plane.metrics().liveCount == 0);

    // Layout count mismatch is an InvalidInput before submitTerminal too.
    const TerminalBridgeResult mismatch = plane.publishTerminal(
        baseSubmission("s", StreamKind::Fit, 2), {}, metadataFor("job-count"));
    CAPTRAW_CHECK(mismatch.status == TerminalBridgeStatus::InvalidInput);
    CAPTRAW_CHECK(plane.metrics().added == 0);

    // First valid terminal publishes; a second one is CoordinatorRejected.
    const TerminalBridgeResult first = plane.publishTerminal(
        baseSubmission("s", StreamKind::Fit, 2), {baseLayout()}, metadataFor("job-2"));
    CAPTRAW_CHECK(first.published());
    CAPTRAW_CHECK(plane.metrics().liveCount == 1);
    const std::string firstLease =
        first.event.has_value() && first.event->leases.size() == 1
            ? first.event->leases[0].leaseId
            : std::string{};
    const TerminalBridgeResult duplicate = plane.publishTerminal(
        baseSubmission("s", StreamKind::Fit, 2), {baseLayout()}, metadataFor("job-2b"));
    CAPTRAW_CHECK(duplicate.status == TerminalBridgeStatus::CoordinatorRejected);
    CAPTRAW_CHECK(duplicate.coordinatorStatus.has_value());
    CAPTRAW_CHECK(duplicate.coordinatorStatus == captraw::protocol::TerminalStatus::DuplicateTerminal);
    CAPTRAW_CHECK(!duplicate.event.has_value());
    CAPTRAW_CHECK(plane.metrics().liveCount == 1);

    const nlohmann::json stale =
        parse(plane.handleLine(intentLine("i-stale", "s", 2, "fit")));
    CAPTRAW_CHECK(isError(stale, "stale_generation"));
    (void)firstLease;
}

} // namespace

int main() {
    testFullLineCycle();
    testRejectedInputsDoNotAdvanceState();
    return captraw::rpc::test::summary("captraw_rpc_core_control_plane");
}
