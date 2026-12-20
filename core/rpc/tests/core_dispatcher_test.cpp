// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/rpc/core_dispatcher.hpp"

#include "test_support.hpp"

#include <nlohmann/json.hpp>

#include <cstdio>
#include <limits>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace {

using captraw::protocol::AckResult;
using captraw::protocol::IntentCoordinator;
using captraw::protocol::IntentSubmitStatus;
using captraw::protocol::LeaseAttachment;
using captraw::protocol::LeaseReadStatus;
using captraw::protocol::LeaseRole;
using captraw::protocol::SessionCloseReason;
using captraw::protocol::SessionOpenStatus;
using captraw::protocol::StreamKind;
using captraw::protocol::TerminalStatus;
using captraw::protocol::TerminalSubmission;
using captraw::rpc::AcceptedIntentResponse;
using captraw::rpc::CodecError;
using captraw::rpc::CoreRpcDispatcher;
using captraw::rpc::DecodedRequestV2;
using captraw::rpc::decodeRequestLine;
using captraw::rpc::encodeError;
using captraw::rpc::RenderIntentV2;

[[nodiscard]] nlohmann::json parse(const std::string& text) {
    return nlohmann::json::parse(text);
}

[[nodiscard]] bool isError(const nlohmann::json& response,
                           const char* code) {
    return response.contains("error") &&
           response.at("error").value("code", "") == code;
}

[[nodiscard]] std::string intentLine(const char* id,
                                     const char* session,
                                     long long generation,
                                     const char* viewKind = "fit") {
    nlohmann::json params = {
        {"sessionId", session},
        {"generation", generation},
        {"adjustments", {{"exposure", 0.35}, {"masks", nlohmann::json::array()}}},
        {"displayColorSpace", "display-p3"},
        {"artProfile", "Adobe Standard"},
        {"view", {{"kind", viewKind}}},
    };
    if (std::string(viewKind) == "detail") {
        params["view"].update({{"x", 0}, {"y", 0}, {"width", 1}, {"height", 1}});
    }
    return nlohmann::json{{"id", id},
                          {"method", "render.intent"},
                          {"params", std::move(params)}}
        .dump();
}

[[nodiscard]] std::string ackLine(const std::string& id,
                                  const std::string& leaseId,
                                  const std::string& session,
                                  long long generation) {
    return nlohmann::json{{"id", id},
                          {"method", "frame.ack"},
                          {"params", {{"leaseId", leaseId},
                                      {"sessionId", session},
                                      {"generation", generation}}}}
        .dump();
}

void testDecodeErrorsAreEnvelopes() {
    IntentCoordinator coordinator;
    CoreRpcDispatcher dispatcher(coordinator);

    const nlohmann::json parseError = parse(dispatcher.handleLine("not json"));
    CAPTRAW_CHECK(isError(parseError, "parse_error"));
    CAPTRAW_CHECK(parseError.at("id").is_null());

    const nlohmann::json unknown = parse(dispatcher.handleLine(
        R"({"id":"u-1","method":"render.unknown","params":{}})"));
    CAPTRAW_CHECK(isError(unknown, "unknown_method"));
    CAPTRAW_CHECK(unknown.at("id") == "u-1");

    const nlohmann::json badIntent = parse(dispatcher.handleLine(
        R"({"id":"i-bad","method":"render.intent","params":{"sessionId":"s"}})"));
    CAPTRAW_CHECK(isError(badIntent, "invalid_request"));
    CAPTRAW_CHECK(badIntent.at("id") == "i-bad");

    const nlohmann::json badAck = parse(dispatcher.handleLine(
        R"({"id":7,"method":"frame.ack","params":{"leaseId":"l","sessionId":"s","generation":1,"extra":true}})"));
    CAPTRAW_CHECK(isError(badAck, "invalid_request"));
    CAPTRAW_CHECK(badAck.at("id") == 7);

    CAPTRAW_CHECK(coordinator.openSessionCount() == 0);
    CAPTRAW_CHECK(coordinator.metrics().added == 0);
    CAPTRAW_CHECK(coordinator.metrics().liveCount == 0);
}

void testAcceptedAndStaleIntent() {
    IntentCoordinator coordinator;
    CoreRpcDispatcher dispatcher(coordinator);
    CAPTRAW_CHECK(coordinator.openSession("session-7f3a") == SessionOpenStatus::Opened);

    const nlohmann::json accepted =
        parse(dispatcher.handleLine(intentLine("intent-41", "session-7f3a", 41)));
    CAPTRAW_CHECK(!accepted.contains("error"));
    CAPTRAW_CHECK(accepted.at("id") == "intent-41");
    const nlohmann::json& result = accepted.at("result");
    CAPTRAW_CHECK(result.at("sessionId") == "session-7f3a");
    CAPTRAW_CHECK(result.at("generation") == 41);
    CAPTRAW_CHECK(result.at("artProfile") == "Adobe Standard");
    CAPTRAW_CHECK(!result.contains("lensStatus"));
    CAPTRAW_CHECK(!result.contains("geometry"));
    CAPTRAW_CHECK(coordinator.shouldPublish("session-7f3a", StreamKind::Fit, 41));
    CAPTRAW_CHECK(!coordinator.shouldPublish("session-7f3a", StreamKind::Detail, 41));

    const nlohmann::json stale =
        parse(dispatcher.handleLine(intentLine("intent-41b", "session-7f3a", 41)));
    CAPTRAW_CHECK(isError(stale, "stale_generation"));
    CAPTRAW_CHECK(stale.at("id") == "intent-41b");
    CAPTRAW_CHECK(coordinator.shouldPublish("session-7f3a", StreamKind::Fit, 41));

    const nlohmann::json old =
        parse(dispatcher.handleLine(intentLine("intent-40", "session-7f3a", 40)));
    CAPTRAW_CHECK(isError(old, "stale_generation"));

    const nlohmann::json detailAccepted = parse(
        dispatcher.handleLine(intentLine("detail-41", "session-7f3a", 41, "detail")));
    CAPTRAW_CHECK(!detailAccepted.contains("error"));
    CAPTRAW_CHECK(detailAccepted.at("result").at("generation") == 41);
    CAPTRAW_CHECK(coordinator.shouldPublish("session-7f3a", StreamKind::Detail, 41));
    CAPTRAW_CHECK(coordinator.shouldPublish("session-7f3a", StreamKind::Fit, 41));

    const nlohmann::json notOpen = parse(dispatcher.handleLine(
        intentLine("intent-closed", "other-session", 1)));
    CAPTRAW_CHECK(isError(notOpen, "invalid_request"));
    CAPTRAW_CHECK(coordinator.shouldPublish("session-7f3a", StreamKind::Fit, 41));

    // A renderer-supplied context overrides the placeholder artProfile and
    // adds opaque v1 objects for a newly accepted intent.
    const std::string line = intentLine("intent-42", "session-7f3a", 42);
    const auto decoded = decodeRequestLine(line);
    CAPTRAW_CHECK(std::holds_alternative<DecodedRequestV2>(decoded));
    AcceptedIntentResponse context;
    context.artProfile = "Processed Profile";
    context.lensStatus = nlohmann::json{{"cameraMake", "Nikon"}, {"distortion", true}};
    context.geometry = nlohmann::json{{"rotation", 0}, {"flipHorizontal", false}};
    const nlohmann::json supplied = parse(dispatcher.handleDecoded(
        std::get<DecodedRequestV2>(decoded), &context));
    CAPTRAW_CHECK(!supplied.contains("error"));
    CAPTRAW_CHECK(supplied.at("result").at("artProfile") == "Processed Profile");
    CAPTRAW_CHECK(supplied.at("result").at("lensStatus").at("cameraMake") == "Nikon");
    CAPTRAW_CHECK(supplied.at("result").at("geometry").at("rotation") == 0);
    CAPTRAW_CHECK(coordinator.shouldPublish("session-7f3a", StreamKind::Fit, 42));
}

TerminalSubmission terminalFor(const char* session, StreamKind kind,
                              long long generation, unsigned payloadBase);

void testInvalidAcceptedContextDoesNotChangeState() {
    IntentCoordinator coordinator;
    CoreRpcDispatcher dispatcher(coordinator);
    CAPTRAW_CHECK(coordinator.openSession("session-ctx") == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(!parse(dispatcher.handleLine(intentLine("ctx-1", "session-ctx", 1)))
                        .contains("error"));
    const auto published =
        coordinator.submitTerminal(terminalFor("session-ctx", StreamKind::Fit, 1, 30));
    CAPTRAW_CHECK(published.status == TerminalStatus::Published);
    CAPTRAW_CHECK(published.leases.size() == 2);
    if (published.leases.size() != 2) {
        return;
    }
    const std::string liveLease = published.leases[0].leaseId;

    const auto decoded2 = decodeRequestLine(intentLine("ctx-2", "session-ctx", 2));
    CAPTRAW_CHECK(std::holds_alternative<DecodedRequestV2>(decoded2));
    const auto& request2 = std::get<DecodedRequestV2>(decoded2);

    AcceptedIntentResponse badObject;
    badObject.lensStatus = nlohmann::json::array({1, 2});
    const nlohmann::json arrayAttached = parse(dispatcher.handleDecoded(request2, &badObject));
    CAPTRAW_CHECK(isError(arrayAttached, "internal_error"));
    CAPTRAW_CHECK(arrayAttached.at("id") == "ctx-2");
    CAPTRAW_CHECK(coordinator.shouldPublish("session-ctx", StreamKind::Fit, 1));
    CAPTRAW_CHECK(!coordinator.shouldPublish("session-ctx", StreamKind::Fit, 2));
    CAPTRAW_CHECK(coordinator.metrics().liveCount == 2);
    CAPTRAW_CHECK(coordinator.readLease(liveLease).status == LeaseReadStatus::Ok);

    AcceptedIntentResponse badNumber;
    nlohmann::json geometry = nlohmann::json::object();
    geometry["rotation"] = std::numeric_limits<double>::quiet_NaN();
    badNumber.geometry = std::move(geometry);
    const nlohmann::json nanAttached = parse(dispatcher.handleDecoded(request2, &badNumber));
    CAPTRAW_CHECK(isError(nanAttached, "internal_error"));
    CAPTRAW_CHECK(coordinator.shouldPublish("session-ctx", StreamKind::Fit, 1));
    CAPTRAW_CHECK(coordinator.metrics().liveCount == 2);
    CAPTRAW_CHECK(coordinator.readLease(liveLease).status == LeaseReadStatus::Ok);

    AcceptedIntentResponse badUtf8;
    badUtf8.artProfile = std::string("bad\xFF", 4);
    const nlohmann::json utf8Attached = parse(dispatcher.handleDecoded(request2, &badUtf8));
    CAPTRAW_CHECK(isError(utf8Attached, "internal_error"));
    CAPTRAW_CHECK(coordinator.shouldPublish("session-ctx", StreamKind::Fit, 1));
    CAPTRAW_CHECK(coordinator.metrics().liveCount == 2);
    CAPTRAW_CHECK(coordinator.readLease(liveLease).status == LeaseReadStatus::Ok);

    AcceptedIntentResponse good;
    good.artProfile = "Rendered";
    const nlohmann::json accepted2 =
        parse(dispatcher.handleDecoded(request2, &good));
    CAPTRAW_CHECK(!accepted2.contains("error"));
    CAPTRAW_CHECK(accepted2.at("result").at("artProfile") == "Rendered");
    CAPTRAW_CHECK(coordinator.shouldPublish("session-ctx", StreamKind::Fit, 2));
    CAPTRAW_CHECK(coordinator.metrics().liveCount == 0);
    CAPTRAW_CHECK(coordinator.readLease(liveLease).status == LeaseReadStatus::NotFound);
}

TerminalSubmission terminalFor(const char* session, StreamKind kind,
                               long long generation, unsigned payloadBase) {
    TerminalSubmission submission;
    submission.sessionId = session;
    submission.kind = kind;
    submission.generation = generation;
    LeaseAttachment base;
    base.role = LeaseRole::Base;
    base.payload = {static_cast<unsigned char>(payloadBase + 1),
                    static_cast<unsigned char>(payloadBase + 2),
                    static_cast<unsigned char>(payloadBase + 3)};
    LeaseAttachment mask;
    mask.role = LeaseRole::Mask;
    mask.maskId = "mask-17";
    mask.payload = {static_cast<unsigned char>(payloadBase + 4)};
    submission.attachments.push_back(std::move(base));
    submission.attachments.push_back(std::move(mask));
    return submission;
}

void testAckFlowAndOldIntentCancellation() {
    IntentCoordinator coordinator;
    CoreRpcDispatcher dispatcher(coordinator);
    CAPTRAW_CHECK(coordinator.openSession("session-7f3a") == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(!parse(dispatcher.handleLine(
                        intentLine("intent-50", "session-7f3a", 50)))
                        .contains("error"));
    const auto published = coordinator.submitTerminal(
        terminalFor("session-7f3a", StreamKind::Fit, 50, 10));
    CAPTRAW_CHECK(published.status == TerminalStatus::Published);
    CAPTRAW_CHECK(published.leases.size() == 2);
    if (published.leases.size() != 2) {
        return;
    }
    const std::string baseLease = published.leases[0].leaseId;
    const std::string maskLease = published.leases[1].leaseId;
    CAPTRAW_CHECK(published.leases[0].role == LeaseRole::Base);
    CAPTRAW_CHECK(published.leases[1].role == LeaseRole::Mask);
    CAPTRAW_CHECK(coordinator.metrics().liveCount == 2);

    const nlohmann::json ackOk =
        parse(dispatcher.handleLine(ackLine("ack-1", baseLease, "session-7f3a", 50)));
    CAPTRAW_CHECK(!ackOk.contains("error"));
    CAPTRAW_CHECK(ackOk.at("id") == "ack-1");
    CAPTRAW_CHECK(ackOk.at("result").at("leaseId") == baseLease);
    CAPTRAW_CHECK(ackOk.at("result").at("acknowledged") == true);
    CAPTRAW_CHECK(coordinator.readLease(baseLease).status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(coordinator.metrics().liveCount == 1);

    const nlohmann::json duplicate =
        parse(dispatcher.handleLine(ackLine("ack-2", baseLease, "session-7f3a", 50)));
    CAPTRAW_CHECK(!duplicate.contains("error"));
    CAPTRAW_CHECK(duplicate.at("result").at("acknowledged") == false);
    CAPTRAW_CHECK(coordinator.metrics().liveCount == 1);

    const nlohmann::json unknownLease =
        parse(dispatcher.handleLine(ackLine("ack-3", "lease-unknown", "session-7f3a", 50)));
    CAPTRAW_CHECK(!unknownLease.contains("error"));
    CAPTRAW_CHECK(unknownLease.at("result").at("acknowledged") == false);
    CAPTRAW_CHECK(coordinator.readLease(maskLease).status == LeaseReadStatus::Ok);

    const nlohmann::json mismatched = parse(
        dispatcher.handleLine(ackLine("ack-4", maskLease, "session-7f3a", 51)));
    CAPTRAW_CHECK(!mismatched.contains("error"));
    CAPTRAW_CHECK(mismatched.at("result").at("acknowledged") == false);
    CAPTRAW_CHECK(coordinator.readLease(maskLease).status == LeaseReadStatus::Ok);

    // A newer accepted intent for the same stream cancels the old live
    // generation's mask lease; a late ack is answered false and cannot free
    // the new generation.
    const nlohmann::json accepted51 = parse(
        dispatcher.handleLine(intentLine("intent-51", "session-7f3a", 51)));
    CAPTRAW_CHECK(!accepted51.contains("error"));
    CAPTRAW_CHECK(coordinator.readLease(maskLease).status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(coordinator.metrics().liveCount == 0);
    const nlohmann::json lateAck = parse(
        dispatcher.handleLine(ackLine("ack-5", maskLease, "session-7f3a", 50)));
    CAPTRAW_CHECK(!lateAck.contains("error"));
    CAPTRAW_CHECK(lateAck.at("result").at("acknowledged") == false);

    const auto published51 = coordinator.submitTerminal(
        terminalFor("session-7f3a", StreamKind::Fit, 51, 20));
    CAPTRAW_CHECK(published51.status == TerminalStatus::Published);
    CAPTRAW_CHECK(published51.leases.size() == 2);
    if (published51.leases.size() == 2) {
        const nlohmann::json onClosed = parse(dispatcher.handleLine(
            ackLine("ack-6", published51.leases[0].leaseId, "session-7f3a", 51)));
        CAPTRAW_CHECK(!onClosed.contains("error"));
        CAPTRAW_CHECK(onClosed.at("result").at("acknowledged") == true);
        CAPTRAW_CHECK(coordinator.closeSession("session-7f3a",
                                               SessionCloseReason::Disconnected)
                          .releasedLeases == 1);
        const nlohmann::json afterClose = parse(dispatcher.handleLine(
            ackLine("ack-7", published51.leases[1].leaseId, "session-7f3a", 51)));
        CAPTRAW_CHECK(!afterClose.contains("error"));
        CAPTRAW_CHECK(afterClose.at("result").at("acknowledged") == false);
    }
    CAPTRAW_CHECK(coordinator.metrics().liveCount == 0);
    CAPTRAW_CHECK(coordinator.metrics().liveBytes == 0);
}

} // namespace

int main() {
    testDecodeErrorsAreEnvelopes();
    testAcceptedAndStaleIntent();
    testInvalidAcceptedContextDoesNotChangeState();
    testAckFlowAndOldIntentCancellation();
    return captraw::rpc::test::summary("captraw_rpc_core_dispatcher");
}
