// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// CHECK-style tests for TerminalEventBridge: pre-submit layout/metadata
// validation, coordinator rejection pass-through, Published event assembly
// with issued leaseIds, compact JSON line, and real readLease/metrics checks.
// Source file is ASCII-only.
#include "captraw/rpc/terminal_bridge.hpp"

#include "captraw/protocol/intent_coordinator.hpp"
#include "captraw/rpc/terminal_codec.hpp"
#include "test_support.hpp"

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace {

using nlohmann::json;
using namespace captraw::rpc;
namespace protocol = captraw::protocol;

using protocol::AckResult;
using protocol::AckStatus;
using protocol::FrameAck;
using protocol::IntentCoordinator;
using protocol::LeaseAttachment;
using protocol::LeaseMetrics;
using protocol::LeaseReadResult;
using protocol::LeaseReadStatus;
using protocol::LeaseRole;
using protocol::LeaseView;
using protocol::SessionOpenStatus;
using protocol::StreamKind;
using protocol::TerminalResult;
using protocol::TerminalStatus;
using protocol::TerminalSubmission;

constexpr std::int64_t kMax = kMaxSafeInteger;       // 2^53 - 1
constexpr std::int64_t kTwo53 = 9007199254740992LL;  // 2^53
const std::string kSession = "session-bridge";

// ---------------------------------------------------------------------------
// Fixtures / helpers
// ---------------------------------------------------------------------------

std::vector<std::uint8_t> makePayload(std::size_t size, std::uint8_t seed) {
    std::vector<std::uint8_t> bytes(size);
    for (std::size_t index = 0; index < size; ++index) {
        bytes[index] = static_cast<std::uint8_t>(
            (static_cast<unsigned>(seed) + index * 37u + (index >> 3)) & 0xFFu);
    }
    return bytes;
}

bool sameBytes(const LeaseView& view, const std::vector<std::uint8_t>& expected) {
    if (view.data == nullptr || view.bytes != expected.size()) {
        return false;
    }
    for (std::size_t index = 0; index < expected.size(); ++index) {
        if (view.data[index] != expected[index]) {
            return false;
        }
    }
    return true;
}

HistogramV2 makeHistogram(std::int64_t base) {
    HistogramV2 histogramV2(kHistogramChannelsV2,
                            std::vector<std::int64_t>(kHistogramBinsV2, 0));
    for (std::size_t channel = 0; channel < kHistogramChannelsV2; ++channel) {
        for (std::size_t bin = 0; bin < kHistogramBinsV2; ++bin) {
            histogramV2[channel][bin] =
                base + static_cast<std::int64_t>(channel * 1000 + bin);
        }
    }
    return histogramV2;
}

LeaseAttachment makeAttachment(LeaseRole role, std::optional<std::string> maskId,
                               std::vector<std::uint8_t> payload) {
    LeaseAttachment attachment;
    attachment.role = role;
    attachment.maskId = std::move(maskId);
    attachment.payload = std::move(payload);
    return attachment;
}

struct ValidInputs {
    TerminalSubmission submission;
    std::vector<TerminalLeaseLayout> layouts;
    TerminalEventMetadata metadata;
};

ValidInputs fitInputs(const std::string& session, std::int64_t generation) {
    ValidInputs inputs;
    inputs.submission.sessionId = session;
    inputs.submission.kind = StreamKind::Fit;
    inputs.submission.generation = generation;
    inputs.submission.attachments.push_back(
        makeAttachment(LeaseRole::Base, std::nullopt, makePayload(256, 0x11)));
    TerminalLeaseLayout layout;
    layout.x = 0;
    layout.y = 0;
    layout.width = 640;
    layout.height = 360;
    layout.rowBytes = 2560;
    layout.encoding = FrameEncodingV2::Rgba8;
    layout.colorSpace = FrameColorSpaceV2::Srgb;
    inputs.layouts.push_back(layout);
    inputs.metadata.jobId = "job-fit";
    inputs.metadata.fullWidth = 8256;
    inputs.metadata.fullHeight = 5504;
    return inputs;
}

ValidInputs detailInputs(const std::string& session, std::int64_t generation) {
    ValidInputs inputs;
    inputs.submission.sessionId = session;
    inputs.submission.kind = StreamKind::Detail;
    inputs.submission.generation = generation;
    inputs.submission.attachments.push_back(
        makeAttachment(LeaseRole::Base, std::nullopt, makePayload(512, 0x21)));
    inputs.submission.attachments.push_back(
        makeAttachment(LeaseRole::Mask, std::string("mask-17"), makePayload(128, 0x42)));
    inputs.submission.attachments.push_back(
        makeAttachment(LeaseRole::Luminance, std::nullopt, makePayload(96, 0x63)));
    inputs.submission.attachments.push_back(
        makeAttachment(LeaseRole::Linear, std::nullopt, makePayload(1024, 0x84)));

    TerminalLeaseLayout base;
    base.x = 1200;
    base.y = 800;
    base.width = 1024;
    base.height = 768;
    base.rowBytes = 8192;
    base.encoding = FrameEncodingV2::Rgba16floatLe;
    base.colorSpace = FrameColorSpaceV2::DisplayP3;
    base.histogram = makeHistogram(3);
    inputs.layouts.push_back(base);

    TerminalLeaseLayout mask;
    mask.x = 1200;
    mask.y = 800;
    mask.width = 512;
    mask.height = 384;
    mask.rowBytes = 2048;
    mask.encoding = FrameEncodingV2::Rgba8;
    mask.colorSpace = FrameColorSpaceV2::Srgb;
    mask.histogram = makeHistogram(7);
    inputs.layouts.push_back(mask);

    TerminalLeaseLayout luminance;
    luminance.x = 1200;
    luminance.y = 800;
    luminance.width = 512;
    luminance.height = 384;
    luminance.rowBytes = 2048;
    luminance.encoding = FrameEncodingV2::Rgba8;
    luminance.colorSpace = FrameColorSpaceV2::Srgb;
    inputs.layouts.push_back(luminance);

    TerminalLeaseLayout linear;
    linear.x = 0;
    linear.y = 0;
    linear.width = 8256;
    linear.height = 5504;
    linear.rowBytes = 66048;
    linear.encoding = FrameEncodingV2::Rgba16floatLe;
    linear.colorSpace = FrameColorSpaceV2::DisplayP3;
    linear.histogram = makeHistogram(11);
    linear.outputProfile = OutputPreviewColorSpaceV2::AdobeRgb;
    inputs.layouts.push_back(linear);

    inputs.metadata.jobId = "job-9c1e";
    inputs.metadata.fullWidth = 8256;
    inputs.metadata.fullHeight = 5504;
    inputs.metadata.elapsedMs = 42.5;
    inputs.metadata.curveHistogram =
        CurveHistogramV2{std::vector<double>{0.0, 0.25, 0.5, 1.0}};
    inputs.metadata.trace = PreviewTraceV2{{"stopWaitMs", 1.2},
                                           {"rtMs", 30.0},
                                           {"floatConvertMs", 2.0},
                                           {"floatWriteMs", 3.0},
                                           {"pngMs", 0.0},
                                           {"histMs", 0.4},
                                           {"totalMs", 40.0}};
    return inputs;
}

TerminalBridgeResult publishInputs(IntentCoordinator& coordinator, ValidInputs&& inputs) {
    return TerminalEventBridge::publish(coordinator, std::move(inputs.submission),
                                        inputs.layouts, inputs.metadata);
}

bool sameLease(const FrameLeaseV2& left, const FrameLeaseV2& right) {
    return left.leaseId == right.leaseId && left.sessionId == right.sessionId &&
           left.generation == right.generation && left.kind == right.kind &&
           left.role == right.role && left.x == right.x && left.y == right.y &&
           left.width == right.width && left.height == right.height &&
           left.rowBytes == right.rowBytes && left.encoding == right.encoding &&
           left.colorSpace == right.colorSpace && left.maskId == right.maskId &&
           left.outputProfile == right.outputProfile &&
           left.histogram == right.histogram;
}

bool sameEvent(const RenderTerminalV2& left, const RenderTerminalV2& right) {
    if (left.sessionId != right.sessionId || left.generation != right.generation ||
        left.jobId != right.jobId || left.kind != right.kind ||
        left.fullWidth != right.fullWidth || left.fullHeight != right.fullHeight ||
        left.elapsedMs != right.elapsedMs ||
        left.curveHistogram != right.curveHistogram || left.trace != right.trace ||
        left.leases.size() != right.leases.size()) {
        return false;
    }
    for (std::size_t index = 0; index < left.leases.size(); ++index) {
        if (!sameLease(left.leases[index], right.leases[index])) {
            return false;
        }
    }
    return true;
}

bool sameMetrics(const LeaseMetrics& left, const LeaseMetrics& right) {
    return left.liveCount == right.liveCount && left.liveBytes == right.liveBytes &&
           left.peakLiveCount == right.peakLiveCount &&
           left.peakLiveBytes == right.peakLiveBytes && left.added == right.added &&
           left.acks == right.acks && left.doubleAck == right.doubleAck &&
           left.unknownAck == right.unknownAck && left.staleAck == right.staleAck &&
           left.released == right.released && left.expired == right.expired &&
           left.releasedBySession == right.releasedBySession &&
           left.cancelledByGeneration == right.cancelledByGeneration &&
           left.cleared == right.cleared;
}

// The JSON line must parse as one compact single-line terminal event, decode
// through the real terminal decoder to the same typed event, and re-encode to
// the identical bytes.
void expectLineRoundTrip(const RenderTerminalV2& event, const std::string& line) {
    CAPTRAW_CHECK(!line.empty());
    CAPTRAW_CHECK(line.front() == '{' && line.back() == '}');
    CAPTRAW_CHECK(line.find('\n') == std::string::npos);
    CAPTRAW_CHECK(line.find('\r') == std::string::npos);
    const json parsed = json::parse(line);
    CAPTRAW_CHECK(parsed.is_object());
    const auto decoded = decodeRenderTerminalV2(parsed);
    const auto* typed = std::get_if<RenderTerminalV2>(&decoded);
    if (typed == nullptr) {
        const auto* error = std::get_if<CodecError>(&decoded);
        std::printf("  unexpected decode failure: %s\n",
                    error != nullptr ? error->message.c_str() : "?");
    }
    CAPTRAW_CHECK(typed != nullptr);
    if (typed != nullptr) {
        CAPTRAW_CHECK(sameEvent(*typed, event));
        CAPTRAW_CHECK(encodeRenderTerminalV2(*typed) == line);
    }
    CAPTRAW_CHECK(encodeRenderTerminalV2(event) == line);
}

void expectLiveLease(const IntentCoordinator& coordinator, const FrameLeaseV2& lease,
                     const std::vector<std::uint8_t>& payload) {
    const LeaseReadResult read = coordinator.readLease(lease.leaseId);
    CAPTRAW_CHECK(read.status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(read.view.leaseId == std::string_view(lease.leaseId));
    CAPTRAW_CHECK(read.view.sessionId == std::string_view(lease.sessionId));
    CAPTRAW_CHECK(read.view.generation == lease.generation);
    CAPTRAW_CHECK(read.view.kind == lease.kind);
    CAPTRAW_CHECK(read.view.role == lease.role);
    CAPTRAW_CHECK(read.view.maskId.has_value() == lease.maskId.has_value());
    if (read.view.maskId.has_value() && lease.maskId.has_value()) {
        CAPTRAW_CHECK(*read.view.maskId == *lease.maskId);
    }
    CAPTRAW_CHECK(read.view.bytes == payload.size());
    CAPTRAW_CHECK(sameBytes(read.view, payload));
}

void expectCoordinatorRejected(const TerminalBridgeResult& result, TerminalStatus expected) {
    CAPTRAW_CHECK(result.status == TerminalBridgeStatus::CoordinatorRejected);
    CAPTRAW_CHECK(result.coordinatorRejected());
    CAPTRAW_CHECK(!result.published());
    CAPTRAW_CHECK(!result.invalidInput());
    CAPTRAW_CHECK(result.coordinatorStatus.has_value());
    if (result.coordinatorStatus) {
        CAPTRAW_CHECK(*result.coordinatorStatus == expected);
    }
    CAPTRAW_CHECK(!result.event.has_value());
    CAPTRAW_CHECK(!result.eventLine.has_value());
    CAPTRAW_CHECK(!result.error.empty());
}

bool assertPublished(const TerminalBridgeResult& result) {
    CAPTRAW_CHECK(result.status == TerminalBridgeStatus::Published);
    CAPTRAW_CHECK(result.coordinatorStatus.has_value());
    if (result.coordinatorStatus) {
        CAPTRAW_CHECK(*result.coordinatorStatus == TerminalStatus::Published);
    }
    CAPTRAW_CHECK(result.event.has_value());
    CAPTRAW_CHECK(result.eventLine.has_value());
    if (!result.event || !result.eventLine) {
        std::printf("  publish failed: status=%d error=%s\n",
                    static_cast<int>(result.status), result.error.c_str());
        return false;
    }
    return true;
}

void openAndAccept(IntentCoordinator& coordinator, const std::string& session,
                   StreamKind kind, std::int64_t generation) {
    CAPTRAW_CHECK(coordinator.openSession(session) == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(coordinator.submitIntent(session, kind, generation).accepted());
}

// ---------------------------------------------------------------------------
// Happy paths
// ---------------------------------------------------------------------------

void testMinimalBaseFit() {
    IntentCoordinator coordinator;
    openAndAccept(coordinator, kSession, StreamKind::Fit, 7);

    ValidInputs inputs = fitInputs(kSession, 7);
    TerminalBridgeResult result = publishInputs(coordinator, std::move(inputs));
    if (!assertPublished(result)) {
        return;
    }
    const RenderTerminalV2& event = *result.event;
    CAPTRAW_CHECK(event.sessionId == kSession);
    CAPTRAW_CHECK(event.generation == 7);
    CAPTRAW_CHECK(event.jobId == "job-fit");
    CAPTRAW_CHECK(event.kind == StreamKind::Fit);
    CAPTRAW_CHECK(event.fullWidth == 8256);
    CAPTRAW_CHECK(event.fullHeight == 5504);
    CAPTRAW_CHECK(!event.elapsedMs.has_value());
    CAPTRAW_CHECK(!event.curveHistogram.has_value());
    CAPTRAW_CHECK(!event.trace.has_value());
    CAPTRAW_CHECK(event.raw.is_null()); // raw is not populated by the bridge
    CAPTRAW_CHECK(event.leases.size() == 1);
    if (event.leases.size() != 1) {
        return;
    }
    const FrameLeaseV2& lease = event.leases[0];
    CAPTRAW_CHECK(lease.leaseId == "lease-1");
    CAPTRAW_CHECK(lease.sessionId == kSession);
    CAPTRAW_CHECK(lease.generation == 7);
    CAPTRAW_CHECK(lease.kind == StreamKind::Fit);
    CAPTRAW_CHECK(lease.role == LeaseRole::Base);
    CAPTRAW_CHECK(lease.x == 0 && lease.y == 0);
    CAPTRAW_CHECK(lease.width == 640 && lease.height == 360);
    CAPTRAW_CHECK(lease.rowBytes == 2560);
    CAPTRAW_CHECK(lease.encoding == FrameEncodingV2::Rgba8);
    CAPTRAW_CHECK(lease.colorSpace == FrameColorSpaceV2::Srgb);
    CAPTRAW_CHECK(!lease.maskId.has_value());
    CAPTRAW_CHECK(!lease.outputProfile.has_value());
    CAPTRAW_CHECK(!lease.histogram.has_value());

    expectLineRoundTrip(event, *result.eventLine);
    const json parsed = json::parse(*result.eventLine);
    const json expectedLease = {
        {"leaseId", "lease-1"},     {"sessionId", kSession}, {"generation", 7},
        {"kind", "fit"},            {"role", "base"},       {"x", 0},
        {"y", 0},                   {"width", 640},         {"height", 360},
        {"rowBytes", 2560},         {"encoding", "rgba8"},  {"colorSpace", "srgb"}};
    const json expectedEvent = {
        {"event", "render.terminal"}, {"sessionId", kSession}, {"generation", 7},
        {"jobId", "job-fit"},         {"kind", "fit"},         {"fullWidth", 8256},
        {"fullHeight", 5504},         {"leases", json::array({expectedLease})}};
    CAPTRAW_CHECK(parsed == expectedEvent);

    const std::vector<std::uint8_t> payload = makePayload(256, 0x11);
    expectLiveLease(coordinator, lease, payload);

    const LeaseMetrics metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.added == 1);
    CAPTRAW_CHECK(metrics.liveCount == 1);
    CAPTRAW_CHECK(metrics.liveBytes == 256);
    CAPTRAW_CHECK(metrics.peakLiveCount == 1);
    CAPTRAW_CHECK(metrics.peakLiveBytes == 256);
    CAPTRAW_CHECK(metrics.released == 0);
    CAPTRAW_CHECK(coordinator.shouldPublish(kSession, StreamKind::Fit, 7));
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSession, StreamKind::Detail, 7));
}

void testMultiAttachmentHappyPath() {
    IntentCoordinator coordinator;
    openAndAccept(coordinator, kSession, StreamKind::Detail, 42);

    ValidInputs inputs = detailInputs(kSession, 42);
    std::vector<std::vector<std::uint8_t>> expectedPayloads;
    for (const LeaseAttachment& attachment : inputs.submission.attachments) {
        expectedPayloads.push_back(attachment.payload);
    }
    TerminalBridgeResult result = publishInputs(coordinator, std::move(inputs));
    if (!assertPublished(result)) {
        return;
    }
    const RenderTerminalV2& event = *result.event;
    CAPTRAW_CHECK(event.sessionId == kSession);
    CAPTRAW_CHECK(event.generation == 42);
    CAPTRAW_CHECK(event.jobId == "job-9c1e");
    CAPTRAW_CHECK(event.kind == StreamKind::Detail);
    CAPTRAW_CHECK(event.fullWidth == 8256);
    CAPTRAW_CHECK(event.fullHeight == 5504);
    CAPTRAW_CHECK(event.elapsedMs.has_value());
    if (event.elapsedMs) {
        CAPTRAW_CHECK(*event.elapsedMs == 42.5);
    }
    CAPTRAW_CHECK(event.curveHistogram.has_value() && event.curveHistogram->has_value());
    if (event.curveHistogram && event.curveHistogram->has_value()) {
        const std::vector<double> expectedCurve{0.0, 0.25, 0.5, 1.0};
        CAPTRAW_CHECK(**event.curveHistogram == expectedCurve);
    }
    const PreviewTraceV2 expectedTrace{{"stopWaitMs", 1.2}, {"rtMs", 30.0},
                                       {"floatConvertMs", 2.0}, {"floatWriteMs", 3.0},
                                       {"pngMs", 0.0}, {"histMs", 0.4}, {"totalMs", 40.0}};
    CAPTRAW_CHECK(event.trace.has_value());
    if (event.trace) {
        CAPTRAW_CHECK(*event.trace == expectedTrace);
    }
    CAPTRAW_CHECK(event.leases.size() == 4);
    if (event.leases.size() != 4) {
        return;
    }

    const LeaseRole expectedRoles[4] = {LeaseRole::Base, LeaseRole::Mask,
                                        LeaseRole::Luminance, LeaseRole::Linear};
    const char* const expectedIds[4] = {"lease-1", "lease-2", "lease-3", "lease-4"};
    for (std::size_t index = 0; index < 4; ++index) {
        const FrameLeaseV2& lease = event.leases[index];
        CAPTRAW_CHECK(lease.leaseId == expectedIds[index]);
        CAPTRAW_CHECK(lease.sessionId == kSession);
        CAPTRAW_CHECK(lease.generation == 42);
        CAPTRAW_CHECK(lease.kind == StreamKind::Detail);
        CAPTRAW_CHECK(lease.role == expectedRoles[index]);
    }
    const FrameLeaseV2& base = event.leases[0];
    const FrameLeaseV2& mask = event.leases[1];
    const FrameLeaseV2& luminance = event.leases[2];
    const FrameLeaseV2& linear = event.leases[3];

    CAPTRAW_CHECK(base.x == 1200 && base.y == 800);
    CAPTRAW_CHECK(base.width == 1024 && base.height == 768);
    CAPTRAW_CHECK(base.rowBytes == 8192);
    CAPTRAW_CHECK(base.encoding == FrameEncodingV2::Rgba16floatLe);
    CAPTRAW_CHECK(base.colorSpace == FrameColorSpaceV2::DisplayP3);
    CAPTRAW_CHECK(base.histogram.has_value());
    if (base.histogram) {
        CAPTRAW_CHECK(*base.histogram == makeHistogram(3));
    }
    CAPTRAW_CHECK(!base.maskId.has_value() && !base.outputProfile.has_value());

    CAPTRAW_CHECK(mask.x == 1200 && mask.y == 800);
    CAPTRAW_CHECK(mask.width == 512 && mask.height == 384);
    CAPTRAW_CHECK(mask.rowBytes == 2048);
    CAPTRAW_CHECK(mask.encoding == FrameEncodingV2::Rgba8);
    CAPTRAW_CHECK(mask.colorSpace == FrameColorSpaceV2::Srgb);
    CAPTRAW_CHECK(mask.maskId.has_value());
    if (mask.maskId) {
        CAPTRAW_CHECK(*mask.maskId == "mask-17");
    }
    CAPTRAW_CHECK(mask.histogram.has_value());
    if (mask.histogram) {
        CAPTRAW_CHECK(*mask.histogram == makeHistogram(7));
    }
    CAPTRAW_CHECK(!mask.outputProfile.has_value());

    CAPTRAW_CHECK(luminance.x == 1200 && luminance.y == 800);
    CAPTRAW_CHECK(luminance.width == 512 && luminance.height == 384);
    CAPTRAW_CHECK(luminance.rowBytes == 2048);
    CAPTRAW_CHECK(luminance.encoding == FrameEncodingV2::Rgba8);
    CAPTRAW_CHECK(luminance.colorSpace == FrameColorSpaceV2::Srgb);
    CAPTRAW_CHECK(!luminance.maskId.has_value());
    CAPTRAW_CHECK(!luminance.outputProfile.has_value());
    CAPTRAW_CHECK(!luminance.histogram.has_value());

    CAPTRAW_CHECK(linear.x == 0 && linear.y == 0);
    CAPTRAW_CHECK(linear.width == 8256 && linear.height == 5504);
    CAPTRAW_CHECK(linear.rowBytes == 66048);
    CAPTRAW_CHECK(linear.encoding == FrameEncodingV2::Rgba16floatLe);
    CAPTRAW_CHECK(linear.colorSpace == FrameColorSpaceV2::DisplayP3);
    CAPTRAW_CHECK(!linear.maskId.has_value());
    CAPTRAW_CHECK(linear.outputProfile.has_value());
    if (linear.outputProfile) {
        CAPTRAW_CHECK(*linear.outputProfile == OutputPreviewColorSpaceV2::AdobeRgb);
    }
    CAPTRAW_CHECK(linear.histogram.has_value());
    if (linear.histogram) {
        CAPTRAW_CHECK(*linear.histogram == makeHistogram(11));
    }

    expectLineRoundTrip(event, *result.eventLine);
    const json parsed = json::parse(*result.eventLine);
    CAPTRAW_CHECK(parsed.size() == 11);
    CAPTRAW_CHECK(parsed.contains("elapsedMs") && parsed.contains("curveHistogram") &&
                  parsed.contains("trace"));
    CAPTRAW_CHECK(parsed.at("leases").is_array() && parsed.at("leases").size() == 4);
    CAPTRAW_CHECK(parsed.at("leases")[0].at("leaseId") == "lease-1");
    CAPTRAW_CHECK(parsed.at("leases")[1].at("leaseId") == "lease-2");
    CAPTRAW_CHECK(parsed.at("leases")[2].at("leaseId") == "lease-3");
    CAPTRAW_CHECK(parsed.at("leases")[3].at("leaseId") == "lease-4");
    CAPTRAW_CHECK(parsed.at("leases")[0].contains("histogram"));
    CAPTRAW_CHECK(!parsed.at("leases")[0].contains("maskId"));
    CAPTRAW_CHECK(!parsed.at("leases")[0].contains("outputProfile"));
    CAPTRAW_CHECK(parsed.at("leases")[1].at("maskId") == "mask-17");
    CAPTRAW_CHECK(parsed.at("leases")[1].contains("histogram"));
    CAPTRAW_CHECK(!parsed.at("leases")[1].contains("outputProfile"));
    CAPTRAW_CHECK(!parsed.at("leases")[2].contains("histogram"));
    CAPTRAW_CHECK(!parsed.at("leases")[2].contains("maskId"));
    CAPTRAW_CHECK(parsed.at("leases")[3].at("outputProfile") == "adobe-rgb");
    CAPTRAW_CHECK(parsed.at("leases")[3].contains("histogram"));
    for (std::size_t index = 0; index < 4; ++index) {
        const json& leaseJson = parsed.at("leases")[index];
        CAPTRAW_CHECK(!leaseJson.contains("pixels") && !leaseJson.contains("data") &&
                      !leaseJson.contains("bytes") && !leaseJson.contains("url") &&
                      !leaseJson.contains("payload"));
    }

    std::uint64_t expectedLiveBytes = 0;
    for (std::size_t index = 0; index < 4; ++index) {
        expectLiveLease(coordinator, event.leases[index], expectedPayloads[index]);
        expectedLiveBytes += expectedPayloads[index].size();
    }
    CAPTRAW_CHECK(expectedLiveBytes == 1760);
    LeaseMetrics metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.added == 4);
    CAPTRAW_CHECK(metrics.liveCount == 4);
    CAPTRAW_CHECK(metrics.liveBytes == expectedLiveBytes);
    CAPTRAW_CHECK(metrics.peakLiveCount == 4);
    CAPTRAW_CHECK(metrics.peakLiveBytes == expectedLiveBytes);
    CAPTRAW_CHECK(metrics.released == 0);
    CAPTRAW_CHECK(coordinator.shouldPublish(kSession, StreamKind::Detail, 42));
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSession, StreamKind::Fit, 42));

    // The issued leaseIds are real coordinator leases: acking one frees only it.
    const AckResult ack = coordinator.ackFrame(FrameAck{"lease-1", kSession, 42});
    CAPTRAW_CHECK(ack.status == AckStatus::Acknowledged);
    CAPTRAW_CHECK(ack.acknowledged);
    CAPTRAW_CHECK(coordinator.readLease("lease-1").status == LeaseReadStatus::NotFound);
    expectLiveLease(coordinator, event.leases[1], expectedPayloads[1]);
    expectLiveLease(coordinator, event.leases[2], expectedPayloads[2]);
    expectLiveLease(coordinator, event.leases[3], expectedPayloads[3]);
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.acks == 1);
    CAPTRAW_CHECK(metrics.liveCount == 3);
    CAPTRAW_CHECK(metrics.liveBytes == expectedLiveBytes - 512);
}

void testOptionalFieldStates() {
    IntentCoordinator coordinator;
    CAPTRAW_CHECK(coordinator.openSession(kSession) == SessionOpenStatus::Opened);

    // 1) explicit null curveHistogram, zero elapsedMs, empty trace object.
    CAPTRAW_CHECK(coordinator.submitIntent(kSession, StreamKind::Fit, 1).accepted());
    ValidInputs explicitNull = fitInputs(kSession, 1);
    explicitNull.metadata.jobId = "job-null";
    explicitNull.metadata.elapsedMs = 0.0;
    explicitNull.metadata.curveHistogram = CurveHistogramV2{};
    explicitNull.metadata.trace = PreviewTraceV2{};
    TerminalBridgeResult first = publishInputs(coordinator, std::move(explicitNull));
    if (assertPublished(first)) {
        const RenderTerminalV2& event = *first.event;
        CAPTRAW_CHECK(event.elapsedMs.has_value() && *event.elapsedMs == 0.0);
        CAPTRAW_CHECK(event.curveHistogram.has_value() &&
                      !event.curveHistogram->has_value());
        CAPTRAW_CHECK(event.trace.has_value() && event.trace->empty());
        expectLineRoundTrip(event, *first.eventLine);
        const json parsed = json::parse(*first.eventLine);
        CAPTRAW_CHECK(parsed.contains("elapsedMs") && parsed.at("elapsedMs") == 0.0);
        CAPTRAW_CHECK(parsed.contains("curveHistogram") &&
                      parsed.at("curveHistogram").is_null());
        CAPTRAW_CHECK(parsed.contains("trace") && parsed.at("trace").is_object() &&
                      parsed.at("trace").empty());
        CAPTRAW_CHECK(parsed.at("leases")[0].at("leaseId") == "lease-1");
    }

    // 2) empty curveHistogram array, elapsedMs/trace omitted.
    CAPTRAW_CHECK(coordinator.submitIntent(kSession, StreamKind::Fit, 2).accepted());
    ValidInputs emptyCurve = fitInputs(kSession, 2);
    emptyCurve.metadata.curveHistogram = CurveHistogramV2{std::vector<double>{}};
    TerminalBridgeResult second = publishInputs(coordinator, std::move(emptyCurve));
    if (assertPublished(second)) {
        const RenderTerminalV2& event = *second.event;
        CAPTRAW_CHECK(!event.elapsedMs.has_value() && !event.trace.has_value());
        CAPTRAW_CHECK(event.curveHistogram.has_value() &&
                      event.curveHistogram->has_value());
        if (event.curveHistogram && event.curveHistogram->has_value()) {
            CAPTRAW_CHECK(event.curveHistogram->value().empty());
        }
        expectLineRoundTrip(event, *second.eventLine);
        const json parsed = json::parse(*second.eventLine);
        CAPTRAW_CHECK(!parsed.contains("elapsedMs"));
        CAPTRAW_CHECK(!parsed.contains("trace"));
        CAPTRAW_CHECK(parsed.contains("curveHistogram") &&
                      parsed.at("curveHistogram").is_array() &&
                      parsed.at("curveHistogram").empty());
        CAPTRAW_CHECK(parsed.at("leases")[0].at("leaseId") == "lease-2");
    }

    // 3) non-empty curve, extreme finite elapsedMs, trace keys needing escaping.
    CAPTRAW_CHECK(coordinator.submitIntent(kSession, StreamKind::Fit, 3).accepted());
    ValidInputs rich = fitInputs(kSession, 3);
    rich.metadata.elapsedMs = 1e308;
    rich.metadata.curveHistogram =
        CurveHistogramV2{std::vector<double>{0.0, 0.25, 1.0}};
    rich.metadata.trace = PreviewTraceV2{{"a.b", 2.0},
                                         {"quote\"\nline", 0.0},
                                         {"", 3.5},
                                         {"totalMs", 40.0}};
    TerminalBridgeResult third = publishInputs(coordinator, std::move(rich));
    if (assertPublished(third)) {
        const RenderTerminalV2& event = *third.event;
        CAPTRAW_CHECK(event.elapsedMs.has_value() && *event.elapsedMs == 1e308);
        const std::vector<double> expectedCurve{0.0, 0.25, 1.0};
        CAPTRAW_CHECK(event.curveHistogram.has_value() &&
                      event.curveHistogram->has_value() &&
                      **event.curveHistogram == expectedCurve);
        const PreviewTraceV2 expectedTrace{{"a.b", 2.0},
                                           {"quote\"\nline", 0.0},
                                           {"", 3.5},
                                           {"totalMs", 40.0}};
        CAPTRAW_CHECK(event.trace.has_value() && *event.trace == expectedTrace);
        expectLineRoundTrip(event, *third.eventLine);
        const json parsed = json::parse(*third.eventLine);
        CAPTRAW_CHECK(parsed.at("curveHistogram").size() == 3);
        CAPTRAW_CHECK(parsed.at("trace").size() == 4);
        CAPTRAW_CHECK(parsed.at("trace").at("quote\"\nline") == 0.0);
        CAPTRAW_CHECK(parsed.at("trace").at("").get<double>() == 3.5);
        CAPTRAW_CHECK(parsed.at("leases")[0].at("leaseId") == "lease-3");
    }
}

void testLocalValidationBoundaries() {
    IntentCoordinator coordinator;
    openAndAccept(coordinator, kSession, StreamKind::Fit, 3);

    ValidInputs inputs = fitInputs(kSession, 3);
    // Only local protocol bounds are checked: x/y are safe integers and
    // width*bpp / rowBytes*height stay in the safe-integer range; geometry is
    // not compared with fullWidth/fullHeight or x+width.
    inputs.layouts[0].x = kMax;
    inputs.layouts[0].y = kMax;
    inputs.layouts[0].width = kMax / 4;
    inputs.layouts[0].height = 1;
    inputs.layouts[0].rowBytes = (kMax / 4) * 4;
    inputs.layouts[0].encoding = FrameEncodingV2::Rgba8;
    inputs.layouts[0].colorSpace = FrameColorSpaceV2::Srgb;
    inputs.metadata.jobId = "job-borders";
    inputs.metadata.fullWidth = 1;
    inputs.metadata.fullHeight = 1;
    inputs.metadata.elapsedMs = 1e308;

    TerminalBridgeResult result = publishInputs(coordinator, std::move(inputs));
    if (!assertPublished(result)) {
        return;
    }
    const RenderTerminalV2& event = *result.event;
    CAPTRAW_CHECK(event.fullWidth == 1 && event.fullHeight == 1);
    CAPTRAW_CHECK(event.leases.size() == 1);
    if (event.leases.size() == 1) {
        const FrameLeaseV2& lease = event.leases[0];
        CAPTRAW_CHECK(lease.x == kMax && lease.y == kMax);
        CAPTRAW_CHECK(lease.width == kMax / 4 && lease.height == 1);
        CAPTRAW_CHECK(lease.rowBytes == (kMax / 4) * 4);
        expectLiveLease(coordinator, lease, makePayload(256, 0x11));
    }
    expectLineRoundTrip(event, *result.eventLine);
}

void testAttachmentOrderPreservedWithBaseNotFirst() {
    IntentCoordinator coordinator;
    openAndAccept(coordinator, kSession, StreamKind::Detail, 3);

    ValidInputs inputs;
    inputs.submission.sessionId = kSession;
    inputs.submission.kind = StreamKind::Detail;
    inputs.submission.generation = 3;
    inputs.submission.attachments.push_back(
        makeAttachment(LeaseRole::Mask, std::string("mask-m1"), makePayload(5, 0x01)));
    inputs.submission.attachments.push_back(
        makeAttachment(LeaseRole::Linear, std::nullopt, makePayload(7, 0x02)));
    inputs.submission.attachments.push_back(
        makeAttachment(LeaseRole::Base, std::nullopt, makePayload(9, 0x03)));

    TerminalLeaseLayout mask;
    mask.x = 1;
    mask.y = 2;
    mask.width = 8;
    mask.height = 4;
    mask.rowBytes = 32;
    mask.encoding = FrameEncodingV2::Rgba8;
    mask.colorSpace = FrameColorSpaceV2::Srgb;
    inputs.layouts.push_back(mask);

    TerminalLeaseLayout linear;
    linear.x = 0;
    linear.y = 0;
    linear.width = 16;
    linear.height = 8;
    linear.rowBytes = 128;
    linear.encoding = FrameEncodingV2::Rgba16floatLe;
    linear.colorSpace = FrameColorSpaceV2::DisplayP3;
    linear.outputProfile = OutputPreviewColorSpaceV2::Rec2020;
    inputs.layouts.push_back(linear);

    TerminalLeaseLayout base;
    base.x = 0;
    base.y = 0;
    base.width = 16;
    base.height = 8;
    base.rowBytes = 64;
    base.encoding = FrameEncodingV2::Rgba8;
    base.colorSpace = FrameColorSpaceV2::Srgb;
    inputs.layouts.push_back(base);

    inputs.metadata.jobId = "job-order";
    inputs.metadata.fullWidth = 100;
    inputs.metadata.fullHeight = 50;

    TerminalBridgeResult result = publishInputs(coordinator, std::move(inputs));
    if (!assertPublished(result)) {
        return;
    }
    const RenderTerminalV2& event = *result.event;
    CAPTRAW_CHECK(event.leases.size() == 3);
    if (event.leases.size() != 3) {
        return;
    }
    CAPTRAW_CHECK(event.leases[0].leaseId == "lease-1");
    CAPTRAW_CHECK(event.leases[1].leaseId == "lease-2");
    CAPTRAW_CHECK(event.leases[2].leaseId == "lease-3");
    CAPTRAW_CHECK(event.leases[0].role == LeaseRole::Mask);
    CAPTRAW_CHECK(event.leases[1].role == LeaseRole::Linear);
    CAPTRAW_CHECK(event.leases[2].role == LeaseRole::Base);
    CAPTRAW_CHECK(event.leases[0].maskId.has_value() &&
                  *event.leases[0].maskId == "mask-m1");
    CAPTRAW_CHECK(!event.leases[1].maskId.has_value());
    CAPTRAW_CHECK(!event.leases[2].maskId.has_value());
    CAPTRAW_CHECK(!event.leases[0].outputProfile.has_value());
    CAPTRAW_CHECK(event.leases[1].outputProfile.has_value() &&
                  *event.leases[1].outputProfile == OutputPreviewColorSpaceV2::Rec2020);
    CAPTRAW_CHECK(!event.leases[2].outputProfile.has_value());
    expectLineRoundTrip(event, *result.eventLine);
    const json parsed = json::parse(*result.eventLine);
    CAPTRAW_CHECK(parsed.at("leases")[0].at("role") == "mask");
    CAPTRAW_CHECK(parsed.at("leases")[1].at("role") == "linear");
    CAPTRAW_CHECK(parsed.at("leases")[2].at("role") == "base");
    expectLiveLease(coordinator, event.leases[0], makePayload(5, 0x01));
    expectLiveLease(coordinator, event.leases[1], makePayload(7, 0x02));
    expectLiveLease(coordinator, event.leases[2], makePayload(9, 0x03));
}

void testAllowedEncodingColorSpaceMatrix() {
    IntentCoordinator coordinator;
    CAPTRAW_CHECK(coordinator.openSession(kSession) == SessionOpenStatus::Opened);
    struct Combo {
        FrameEncodingV2 encoding;
        FrameColorSpaceV2 colorSpace;
        std::int64_t width;
        std::int64_t height;
        std::int64_t rowBytes;
    };
    const Combo combos[4] = {
        {FrameEncodingV2::Rgba8, FrameColorSpaceV2::Srgb, 10, 5, 40},
        {FrameEncodingV2::Rgba16floatLe, FrameColorSpaceV2::DisplayP3, 10, 5, 80},
        {FrameEncodingV2::Rgba16floatLe, FrameColorSpaceV2::DisplayP3Linear, 7, 3, 56},
        {FrameEncodingV2::Rgba16floatLe, FrameColorSpaceV2::Rec709Linear, 1, 1, 8},
    };
    for (std::int64_t index = 0; index < 4; ++index) {
        const std::int64_t generation = index + 1;
        CAPTRAW_CHECK(
            coordinator.submitIntent(kSession, StreamKind::Fit, generation).accepted());
        ValidInputs inputs = fitInputs(kSession, generation);
        inputs.layouts[0].encoding = combos[index].encoding;
        inputs.layouts[0].colorSpace = combos[index].colorSpace;
        inputs.layouts[0].width = combos[index].width;
        inputs.layouts[0].height = combos[index].height;
        inputs.layouts[0].rowBytes = combos[index].rowBytes;
        TerminalBridgeResult result = publishInputs(coordinator, std::move(inputs));
        if (!assertPublished(result)) {
            return;
        }
        const std::string expectedId = "lease-" + std::to_string(generation);
        CAPTRAW_CHECK(result.event->leases.size() == 1);
        if (result.event->leases.size() == 1) {
            const FrameLeaseV2& lease = result.event->leases[0];
            CAPTRAW_CHECK(lease.leaseId == expectedId);
            CAPTRAW_CHECK(lease.encoding == combos[index].encoding);
            CAPTRAW_CHECK(lease.colorSpace == combos[index].colorSpace);
            CAPTRAW_CHECK(lease.width == combos[index].width);
            CAPTRAW_CHECK(lease.height == combos[index].height);
            CAPTRAW_CHECK(lease.rowBytes == combos[index].rowBytes);
            expectLiveLease(coordinator, lease, makePayload(256, 0x11));
            expectLineRoundTrip(*result.event, *result.eventLine);
        }
    }
}

// ---------------------------------------------------------------------------
// Pre-submit rejection: InvalidInput with untouched coordinator state
// ---------------------------------------------------------------------------

struct InvalidFixture {
    IntentCoordinator coordinator;
    ValidInputs valid;
    std::vector<std::uint8_t> oldPayload;
};

bool buildInvalidFixture(InvalidFixture& fixture) {
    fixture.valid = detailInputs(kSession, 9);
    fixture.oldPayload = makePayload(64, 0xAA);
    if (fixture.coordinator.openSession(kSession) != SessionOpenStatus::Opened) {
        return false;
    }
    if (!fixture.coordinator.submitIntent(kSession, StreamKind::Fit, 5).accepted()) {
        return false;
    }
    TerminalSubmission old;
    old.sessionId = kSession;
    old.kind = StreamKind::Fit;
    old.generation = 5;
    old.attachments.push_back(
        makeAttachment(LeaseRole::Base, std::nullopt, fixture.oldPayload));
    const TerminalResult oldResult = fixture.coordinator.submitTerminal(std::move(old));
    if (oldResult.status != TerminalStatus::Published ||
        oldResult.leases.size() != 1 || oldResult.leases[0].leaseId != "lease-1") {
        return false;
    }
    if (!fixture.coordinator.submitIntent(kSession, StreamKind::Detail, 9).accepted()) {
        return false;
    }
    return true;
}

struct Snapshot {
    LeaseMetrics metrics;
    bool fitMarkPresent = false;
    std::int64_t fitMark = 0;
    bool detailMarkPresent = false;
    std::int64_t detailMark = 0;
    std::vector<std::uint8_t> oldBytes;
};

Snapshot captureSnapshot(const IntentCoordinator& coordinator) {
    Snapshot snapshot;
    snapshot.metrics = coordinator.metrics();
    snapshot.fitMarkPresent =
        coordinator.watermark(kSession, StreamKind::Fit, snapshot.fitMark);
    snapshot.detailMarkPresent =
        coordinator.watermark(kSession, StreamKind::Detail, snapshot.detailMark);
    const LeaseReadResult read = coordinator.readLease("lease-1");
    if (read.status == LeaseReadStatus::Ok && read.view.data != nullptr) {
        snapshot.oldBytes.assign(read.view.data, read.view.data + read.view.bytes);
    }
    return snapshot;
}

void expectSnapshotUnchanged(const IntentCoordinator& coordinator,
                             const Snapshot& before) {
    const LeaseMetrics metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == before.metrics.liveCount);
    CAPTRAW_CHECK(metrics.liveBytes == before.metrics.liveBytes);
    CAPTRAW_CHECK(metrics.peakLiveCount == before.metrics.peakLiveCount);
    CAPTRAW_CHECK(metrics.peakLiveBytes == before.metrics.peakLiveBytes);
    CAPTRAW_CHECK(metrics.added == before.metrics.added);
    CAPTRAW_CHECK(metrics.acks == before.metrics.acks);
    CAPTRAW_CHECK(metrics.doubleAck == before.metrics.doubleAck);
    CAPTRAW_CHECK(metrics.unknownAck == before.metrics.unknownAck);
    CAPTRAW_CHECK(metrics.staleAck == before.metrics.staleAck);
    CAPTRAW_CHECK(metrics.released == before.metrics.released);
    CAPTRAW_CHECK(metrics.expired == before.metrics.expired);
    CAPTRAW_CHECK(metrics.releasedBySession == before.metrics.releasedBySession);
    CAPTRAW_CHECK(metrics.cancelledByGeneration == before.metrics.cancelledByGeneration);
    CAPTRAW_CHECK(metrics.cleared == before.metrics.cleared);

    std::int64_t mark = 0;
    CAPTRAW_CHECK(coordinator.watermark(kSession, StreamKind::Fit, mark) ==
                  before.fitMarkPresent);
    if (before.fitMarkPresent) {
        CAPTRAW_CHECK(mark == before.fitMark);
    }
    mark = 0;
    CAPTRAW_CHECK(coordinator.watermark(kSession, StreamKind::Detail, mark) ==
                  before.detailMarkPresent);
    if (before.detailMarkPresent) {
        CAPTRAW_CHECK(mark == before.detailMark);
    }

    const LeaseReadResult oldRead = coordinator.readLease("lease-1");
    CAPTRAW_CHECK(oldRead.status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(oldRead.view.leaseId == "lease-1");
    CAPTRAW_CHECK(oldRead.view.data != nullptr);
    CAPTRAW_CHECK(oldRead.view.bytes == before.oldBytes.size());
    CAPTRAW_CHECK(sameBytes(oldRead.view, before.oldBytes));
    CAPTRAW_CHECK(coordinator.readLease("lease-2").status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(coordinator.readLease("lease-3").status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(coordinator.readLease("lease-4").status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(coordinator.readLease("lease-5").status == LeaseReadStatus::NotFound);
}

template <typename Mutator>
void expectInvalidInput(const char* label, Mutator mutate) {
    InvalidFixture fixture;
    const bool fixtureOk = buildInvalidFixture(fixture);
    CAPTRAW_CHECK(fixtureOk);
    if (!fixtureOk) {
        return;
    }
    ValidInputs candidate = fixture.valid;
    mutate(candidate);
    const Snapshot before = captureSnapshot(fixture.coordinator);

    TerminalBridgeResult result =
        publishInputs(fixture.coordinator, std::move(candidate));
    const bool rejected =
        result.status == TerminalBridgeStatus::InvalidInput &&
        result.invalidInput() && !result.published() && !result.coordinatorRejected() &&
        !result.coordinatorStatus.has_value() && !result.event.has_value() &&
        !result.eventLine.has_value() && !result.error.empty();
    if (!rejected) {
        std::printf("  invalid case '%s': status=%d error=%s\n", label,
                    static_cast<int>(result.status), result.error.c_str());
    }
    CAPTRAW_CHECK(rejected);
    // Coordinator was not called: watermarks, all metrics and the old live
    // lease are untouched and the pending Detail generation is still deliverable.
    expectSnapshotUnchanged(fixture.coordinator, before);

    // No lease ID was consumed: the next valid publish receives lease-2..lease-5.
    ValidInputs valid = fixture.valid;
    TerminalBridgeResult published = publishInputs(fixture.coordinator, std::move(valid));
    const bool publishedOk = assertPublished(published);
    CAPTRAW_CHECK(publishedOk);
    if (publishedOk) {
        CAPTRAW_CHECK(published.event->leases.size() == 4);
        if (published.event->leases.size() == 4) {
            CAPTRAW_CHECK(published.event->leases[0].leaseId == "lease-2");
            CAPTRAW_CHECK(published.event->leases[1].leaseId == "lease-3");
            CAPTRAW_CHECK(published.event->leases[2].leaseId == "lease-4");
            CAPTRAW_CHECK(published.event->leases[3].leaseId == "lease-5");
        }
    }
}

void testInvalidLayoutAndMetadataCases() {
    expectInvalidInput("fewer layouts than attachments", [](ValidInputs& in) {
        in.layouts.pop_back();
    });
    expectInvalidInput("more layouts than attachments", [](ValidInputs& in) {
        TerminalLeaseLayout extra = in.layouts[0];
        in.layouts.push_back(extra);
    });
    expectInvalidInput("both attachments and layouts empty", [](ValidInputs& in) {
        in.submission.attachments.clear();
        in.layouts.clear();
    });
    expectInvalidInput("negative x", [](ValidInputs& in) { in.layouts[0].x = -1; });
    expectInvalidInput("negative y", [](ValidInputs& in) { in.layouts[0].y = -1; });
    expectInvalidInput("zero width", [](ValidInputs& in) { in.layouts[0].width = 0; });
    expectInvalidInput("negative width", [](ValidInputs& in) {
        in.layouts[0].width = -1024;
    });
    expectInvalidInput("zero height", [](ValidInputs& in) { in.layouts[0].height = 0; });
    expectInvalidInput("negative height", [](ValidInputs& in) {
        in.layouts[0].height = -768;
    });
    expectInvalidInput("unsafe x", [](ValidInputs& in) { in.layouts[0].x = kTwo53; });
    expectInvalidInput("unsafe y", [](ValidInputs& in) { in.layouts[1].y = kTwo53; });
    expectInvalidInput("unsafe width", [](ValidInputs& in) {
        in.layouts[0].width = kTwo53;
        in.layouts[0].rowBytes = 8;
    });
    expectInvalidInput("unsafe height", [](ValidInputs& in) {
        in.layouts[0].height = kTwo53;
    });
    expectInvalidInput("rowBytes mismatch", [](ValidInputs& in) {
        in.layouts[0].rowBytes += 8;
    });
    expectInvalidInput("rowBytes zero", [](ValidInputs& in) {
        in.layouts[0].rowBytes = 0;
    });
    expectInvalidInput("rowBytes negative", [](ValidInputs& in) {
        in.layouts[1].rowBytes = -2048;
    });
    expectInvalidInput("rowBytes not tight on mask", [](ValidInputs& in) {
        in.layouts[1].rowBytes = 2052;
    });
    expectInvalidInput("width * bytesPerPixel overflow", [](ValidInputs& in) {
        in.layouts[0].width = kMax / 8 + 1;
        in.layouts[0].rowBytes = 8;
    });
    expectInvalidInput("rowBytes * height overflow", [](ValidInputs& in) {
        in.layouts[1].width = 1;
        in.layouts[1].rowBytes = 4;
        in.layouts[1].height = kMax / 4 + 1;
    });
    expectInvalidInput("invalid encoding enum", [](ValidInputs& in) {
        in.layouts[0].encoding = static_cast<FrameEncodingV2>(99);
    });
    expectInvalidInput("invalid colorSpace enum", [](ValidInputs& in) {
        in.layouts[0].colorSpace = static_cast<FrameColorSpaceV2>(99);
    });
    expectInvalidInput("rgba8 with display-p3", [](ValidInputs& in) {
        in.layouts[0].encoding = FrameEncodingV2::Rgba8;
        in.layouts[0].colorSpace = FrameColorSpaceV2::DisplayP3;
        in.layouts[0].rowBytes = 1024 * 4;
    });
    expectInvalidInput("rgba8 with display-p3-linear", [](ValidInputs& in) {
        in.layouts[0].encoding = FrameEncodingV2::Rgba8;
        in.layouts[0].colorSpace = FrameColorSpaceV2::DisplayP3Linear;
        in.layouts[0].rowBytes = 1024 * 4;
    });
    expectInvalidInput("rgba8 with rec709-linear", [](ValidInputs& in) {
        in.layouts[0].encoding = FrameEncodingV2::Rgba8;
        in.layouts[0].colorSpace = FrameColorSpaceV2::Rec709Linear;
        in.layouts[0].rowBytes = 1024 * 4;
    });
    expectInvalidInput("rgba16float-le with srgb", [](ValidInputs& in) {
        in.layouts[0].colorSpace = FrameColorSpaceV2::Srgb;
    });
    expectInvalidInput("outputProfile on base", [](ValidInputs& in) {
        in.layouts[0].outputProfile = OutputPreviewColorSpaceV2::AdobeRgb;
    });
    expectInvalidInput("outputProfile on mask", [](ValidInputs& in) {
        in.layouts[1].outputProfile = OutputPreviewColorSpaceV2::Srgb;
    });
    expectInvalidInput("outputProfile on luminance", [](ValidInputs& in) {
        in.layouts[2].outputProfile = OutputPreviewColorSpaceV2::DisplayP3;
    });
    expectInvalidInput("invalid outputProfile enum on linear", [](ValidInputs& in) {
        in.layouts[3].outputProfile = static_cast<OutputPreviewColorSpaceV2>(42);
    });
    expectInvalidInput("histogram 2 channels", [](ValidInputs& in) {
        in.layouts[0].histogram =
            HistogramV2(2, std::vector<std::int64_t>(kHistogramBinsV2, 0));
    });
    expectInvalidInput("histogram 4 channels", [](ValidInputs& in) {
        in.layouts[0].histogram =
            HistogramV2(4, std::vector<std::int64_t>(kHistogramBinsV2, 0));
    });
    expectInvalidInput("histogram 255 bins", [](ValidInputs& in) {
        in.layouts[1].histogram =
            HistogramV2(kHistogramChannelsV2, std::vector<std::int64_t>(255, 0));
    });
    expectInvalidInput("histogram 257 bins", [](ValidInputs& in) {
        in.layouts[1].histogram =
            HistogramV2(kHistogramChannelsV2, std::vector<std::int64_t>(257, 0));
    });
    expectInvalidInput("histogram negative count", [](ValidInputs& in) {
        in.layouts[2].histogram = makeHistogram(0);
        (*in.layouts[2].histogram)[1][200] = -1;
    });
    expectInvalidInput("histogram unsafe count", [](ValidInputs& in) {
        in.layouts[0].histogram = makeHistogram(0);
        (*in.layouts[0].histogram)[0][0] = kMax + 1;
    });
    expectInvalidInput("empty jobId", [](ValidInputs& in) { in.metadata.jobId.clear(); });
    expectInvalidInput("whitespace jobId", [](ValidInputs& in) {
        in.metadata.jobId = " \t\r\n";
    });
    expectInvalidInput("unicode whitespace jobId", [](ValidInputs& in) {
        in.metadata.jobId = "\xE3\x80\x80";
    });
    expectInvalidInput("invalid UTF-8 jobId", [](ValidInputs& in) {
        in.metadata.jobId = std::string("\xFF", 1);
    });
    expectInvalidInput("zero fullWidth", [](ValidInputs& in) {
        in.metadata.fullWidth = 0;
    });
    expectInvalidInput("negative fullWidth", [](ValidInputs& in) {
        in.metadata.fullWidth = -8256;
    });
    expectInvalidInput("zero fullHeight", [](ValidInputs& in) {
        in.metadata.fullHeight = 0;
    });
    expectInvalidInput("negative fullHeight", [](ValidInputs& in) {
        in.metadata.fullHeight = -5504;
    });
    expectInvalidInput("unsafe fullWidth", [](ValidInputs& in) {
        in.metadata.fullWidth = kTwo53;
    });
    expectInvalidInput("unsafe fullHeight", [](ValidInputs& in) {
        in.metadata.fullHeight = kTwo53;
    });
    expectInvalidInput("negative elapsedMs", [](ValidInputs& in) {
        in.metadata.elapsedMs = -0.5;
    });
    expectInvalidInput("NaN elapsedMs", [](ValidInputs& in) {
        in.metadata.elapsedMs = std::numeric_limits<double>::quiet_NaN();
    });
    expectInvalidInput("positive infinite elapsedMs", [](ValidInputs& in) {
        in.metadata.elapsedMs = std::numeric_limits<double>::infinity();
    });
    expectInvalidInput("negative infinite elapsedMs", [](ValidInputs& in) {
        in.metadata.elapsedMs = -std::numeric_limits<double>::infinity();
    });
    expectInvalidInput("negative curveHistogram sample", [](ValidInputs& in) {
        in.metadata.curveHistogram =
            CurveHistogramV2{std::vector<double>{0.0, -0.25, 1.0}};
    });
    expectInvalidInput("NaN curveHistogram sample", [](ValidInputs& in) {
        in.metadata.curveHistogram =
            CurveHistogramV2{std::vector<double>{0.0, std::numeric_limits<double>::quiet_NaN()}};
    });
    expectInvalidInput("infinite curveHistogram sample", [](ValidInputs& in) {
        in.metadata.curveHistogram =
            CurveHistogramV2{std::vector<double>{std::numeric_limits<double>::infinity()}};
    });
    expectInvalidInput("negative trace metric", [](ValidInputs& in) {
        in.metadata.trace = PreviewTraceV2{{"rtMs", -1.0}};
    });
    expectInvalidInput("NaN trace metric", [](ValidInputs& in) {
        in.metadata.trace = PreviewTraceV2{
            {"rtMs", std::numeric_limits<double>::quiet_NaN()}};
    });
    expectInvalidInput("infinite trace metric", [](ValidInputs& in) {
        in.metadata.trace = PreviewTraceV2{
            {"rtMs", std::numeric_limits<double>::infinity()}};
    });
}

void testInvalidIdentityRoleAndMaskCases() {
    expectInvalidInput("empty sessionId", [](ValidInputs& in) {
        in.submission.sessionId.clear();
    });
    expectInvalidInput("whitespace sessionId", [](ValidInputs& in) {
        in.submission.sessionId = " \t\n";
    });
    expectInvalidInput("unicode whitespace sessionId", [](ValidInputs& in) {
        in.submission.sessionId = "\xE3\x80\x80";
    });
    expectInvalidInput("invalid UTF-8 sessionId", [](ValidInputs& in) {
        in.submission.sessionId = std::string("\xFF", 1);
    });
    expectInvalidInput("generation zero", [](ValidInputs& in) {
        in.submission.generation = 0;
    });
    expectInvalidInput("negative generation", [](ValidInputs& in) {
        in.submission.generation = -9;
    });
    expectInvalidInput("unsafe generation", [](ValidInputs& in) {
        in.submission.generation = kTwo53;
    });
    expectInvalidInput("invalid kind enum", [](ValidInputs& in) {
        in.submission.kind = static_cast<StreamKind>(9);
    });
    expectInvalidInput("unknown role enum", [](ValidInputs& in) {
        in.submission.attachments[1].role = static_cast<LeaseRole>(99);
    });
    expectInvalidInput("missing base", [](ValidInputs& in) {
        in.submission.attachments.erase(in.submission.attachments.begin());
        in.layouts.erase(in.layouts.begin());
    });
    expectInvalidInput("duplicate base", [](ValidInputs& in) {
        in.submission.attachments[1].role = LeaseRole::Base;
        in.submission.attachments[1].maskId.reset();
    });
    expectInvalidInput("duplicate mask", [](ValidInputs& in) {
        in.submission.attachments[2].role = LeaseRole::Mask;
    });
    expectInvalidInput("duplicate luminance", [](ValidInputs& in) {
        in.submission.attachments[3].role = LeaseRole::Luminance;
        in.layouts[3].outputProfile.reset();
    });
    expectInvalidInput("duplicate linear", [](ValidInputs& in) {
        in.submission.attachments[1].role = LeaseRole::Linear;
        in.submission.attachments[1].maskId.reset();
        in.layouts[1].outputProfile.reset();
    });
    expectInvalidInput("maskId on base", [](ValidInputs& in) {
        in.submission.attachments[0].maskId = std::string("mask-on-base");
    });
    expectInvalidInput("maskId on luminance", [](ValidInputs& in) {
        in.submission.attachments[2].maskId = std::string("mask-on-luminance");
    });
    expectInvalidInput("maskId on linear", [](ValidInputs& in) {
        in.submission.attachments[3].maskId = std::string("mask-on-linear");
    });
    expectInvalidInput("empty maskId on mask", [](ValidInputs& in) {
        in.submission.attachments[1].maskId = std::string();
    });
    expectInvalidInput("blank maskId on mask", [](ValidInputs& in) {
        in.submission.attachments[1].maskId = std::string(" \t ");
    });
    expectInvalidInput("unicode whitespace maskId on mask", [](ValidInputs& in) {
        in.submission.attachments[1].maskId = std::string("\xE3\x80\x80");
    });
    expectInvalidInput("invalid UTF-8 maskId", [](ValidInputs& in) {
        in.submission.attachments[1].maskId = std::string("\xFF", 1);
    });
}

// ---------------------------------------------------------------------------
// Coordinator rejections: no event and untouched state
// ---------------------------------------------------------------------------

void testCoordinatorSessionNotOpen() {
    IntentCoordinator coordinator;
    const LeaseMetrics zero{};
    ValidInputs inputs = fitInputs("session-closed", 1);
    TerminalBridgeResult result = publishInputs(coordinator, std::move(inputs));
    expectCoordinatorRejected(result, TerminalStatus::SessionNotOpen);
    CAPTRAW_CHECK(result.error.find("SessionNotOpen") != std::string::npos);
    CAPTRAW_CHECK(coordinator.openSessionCount() == 0);
    CAPTRAW_CHECK(sameMetrics(coordinator.metrics(), zero));
    std::int64_t mark = 0;
    CAPTRAW_CHECK(!coordinator.watermark("session-closed", StreamKind::Fit, mark));
    CAPTRAW_CHECK(coordinator.readLease("lease-1").status == LeaseReadStatus::NotFound);

    // Rejection consumed no lease ID: the next valid publish starts at lease-1.
    openAndAccept(coordinator, "session-closed", StreamKind::Fit, 1);
    ValidInputs valid = fitInputs("session-closed", 1);
    TerminalBridgeResult published = publishInputs(coordinator, std::move(valid));
    if (assertPublished(published)) {
        CAPTRAW_CHECK(published.event->leases.size() == 1);
        if (published.event->leases.size() == 1) {
            CAPTRAW_CHECK(published.event->leases[0].leaseId == "lease-1");
            expectLiveLease(coordinator, published.event->leases[0],
                            makePayload(256, 0x11));
        }
    }
}

void testCoordinatorUnacceptedGeneration() {
    const LeaseMetrics zero{};
    {
        IntentCoordinator coordinator;
        CAPTRAW_CHECK(coordinator.openSession(kSession) == SessionOpenStatus::Opened);
        ValidInputs inputs = detailInputs(kSession, 9);
        TerminalBridgeResult result = publishInputs(coordinator, std::move(inputs));
        expectCoordinatorRejected(result, TerminalStatus::UnacceptedGeneration);
        CAPTRAW_CHECK(result.error.find("UnacceptedGeneration") != std::string::npos);
        CAPTRAW_CHECK(sameMetrics(coordinator.metrics(), zero));
        std::int64_t mark = 0;
        CAPTRAW_CHECK(!coordinator.watermark(kSession, StreamKind::Detail, mark));
        CAPTRAW_CHECK(!coordinator.watermark(kSession, StreamKind::Fit, mark));
        CAPTRAW_CHECK(coordinator.readLease("lease-1").status == LeaseReadStatus::NotFound);

        CAPTRAW_CHECK(
            coordinator.submitIntent(kSession, StreamKind::Detail, 9).accepted());
        ValidInputs valid = detailInputs(kSession, 9);
        TerminalBridgeResult published = publishInputs(coordinator, std::move(valid));
        if (assertPublished(published)) {
            CAPTRAW_CHECK(published.event->leases.size() == 4);
            if (published.event->leases.size() == 4) {
                CAPTRAW_CHECK(published.event->leases[0].leaseId == "lease-1");
                CAPTRAW_CHECK(published.event->leases[3].leaseId == "lease-4");
            }
        }
    }
    {
        // A generation ahead of the accepted watermark is also UnacceptedGeneration.
        IntentCoordinator coordinator;
        openAndAccept(coordinator, kSession, StreamKind::Fit, 5);
        ValidInputs ahead = fitInputs(kSession, 6);
        TerminalBridgeResult result = publishInputs(coordinator, std::move(ahead));
        expectCoordinatorRejected(result, TerminalStatus::UnacceptedGeneration);
        CAPTRAW_CHECK(sameMetrics(coordinator.metrics(), zero));
        std::int64_t mark = 0;
        CAPTRAW_CHECK(coordinator.watermark(kSession, StreamKind::Fit, mark));
        CAPTRAW_CHECK(mark == 5);

        ValidInputs fit5 = fitInputs(kSession, 5);
        TerminalBridgeResult published = publishInputs(coordinator, std::move(fit5));
        if (assertPublished(published)) {
            CAPTRAW_CHECK(published.event->leases.size() == 1);
            if (published.event->leases.size() == 1) {
                CAPTRAW_CHECK(published.event->leases[0].leaseId == "lease-1");
            }
        }
    }
}

void testCoordinatorStaleGenerationKeepsOldLease() {
    IntentCoordinator coordinator;
    openAndAccept(coordinator, kSession, StreamKind::Fit, 8);
    ValidInputs fit8 = fitInputs(kSession, 8);
    TerminalBridgeResult first = publishInputs(coordinator, std::move(fit8));
    if (!assertPublished(first)) {
        return;
    }
    CAPTRAW_CHECK(first.event->leases.size() == 1);
    if (first.event->leases.size() != 1) {
        return;
    }
    const std::vector<std::uint8_t> fitPayload = makePayload(256, 0x11);
    expectLiveLease(coordinator, first.event->leases[0], fitPayload);

    CAPTRAW_CHECK(coordinator.submitIntent(kSession, StreamKind::Detail, 10).accepted());
    const LeaseMetrics before = coordinator.metrics();
    ValidInputs staleInputs = detailInputs(kSession, 9);
    TerminalBridgeResult stale = publishInputs(coordinator, std::move(staleInputs));
    expectCoordinatorRejected(stale, TerminalStatus::StaleGeneration);
    CAPTRAW_CHECK(stale.error.find("StaleGeneration") != std::string::npos);
    CAPTRAW_CHECK(sameMetrics(coordinator.metrics(), before));
    std::int64_t mark = 0;
    CAPTRAW_CHECK(coordinator.watermark(kSession, StreamKind::Fit, mark) && mark == 8);
    CAPTRAW_CHECK(coordinator.watermark(kSession, StreamKind::Detail, mark) && mark == 10);
    // The old fit generation's live lease is not touched by the rejected submit.
    expectLiveLease(coordinator, first.event->leases[0], fitPayload);
    CAPTRAW_CHECK(coordinator.readLease("lease-2").status == LeaseReadStatus::NotFound);

    // No lease ID consumed: the accepted detail generation gets lease-2..lease-5.
    ValidInputs detail10 = detailInputs(kSession, 10);
    TerminalBridgeResult second = publishInputs(coordinator, std::move(detail10));
    if (assertPublished(second)) {
        CAPTRAW_CHECK(second.event->leases.size() == 4);
        if (second.event->leases.size() == 4) {
            CAPTRAW_CHECK(second.event->leases[0].leaseId == "lease-2");
            CAPTRAW_CHECK(second.event->leases[1].leaseId == "lease-3");
            CAPTRAW_CHECK(second.event->leases[2].leaseId == "lease-4");
            CAPTRAW_CHECK(second.event->leases[3].leaseId == "lease-5");
            expectLiveLease(coordinator, second.event->leases[0],
                            makePayload(512, 0x21));
        }
    }
    expectLiveLease(coordinator, first.event->leases[0], fitPayload);
}

void testCoordinatorStaleReplacedGeneration() {
    IntentCoordinator coordinator;
    openAndAccept(coordinator, kSession, StreamKind::Fit, 5);
    ValidInputs fit5 = fitInputs(kSession, 5);
    TerminalBridgeResult first = publishInputs(coordinator, std::move(fit5));
    if (!assertPublished(first)) {
        return;
    }
    CAPTRAW_CHECK(first.event->leases.size() == 1 &&
                  first.event->leases[0].leaseId == "lease-1");
    expectLiveLease(coordinator, first.event->leases[0], makePayload(256, 0x11));

    // Accepting generation 6 cancels the old generation's live lease.
    CAPTRAW_CHECK(coordinator.submitIntent(kSession, StreamKind::Fit, 6).accepted());
    CAPTRAW_CHECK(coordinator.readLease("lease-1").status == LeaseReadStatus::NotFound);
    const LeaseMetrics afterAccept = coordinator.metrics();
    CAPTRAW_CHECK(afterAccept.liveCount == 0 && afterAccept.liveBytes == 0);
    CAPTRAW_CHECK(afterAccept.cancelledByGeneration == 1);

    ValidInputs staleInputs = fitInputs(kSession, 5);
    staleInputs.submission.attachments[0].payload = makePayload(100, 0x77);
    TerminalBridgeResult stale = publishInputs(coordinator, std::move(staleInputs));
    expectCoordinatorRejected(stale, TerminalStatus::StaleGeneration);
    CAPTRAW_CHECK(sameMetrics(coordinator.metrics(), afterAccept));
    std::int64_t mark = 0;
    CAPTRAW_CHECK(coordinator.watermark(kSession, StreamKind::Fit, mark) && mark == 6);
    CAPTRAW_CHECK(coordinator.readLease("lease-1").status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(coordinator.readLease("lease-2").status == LeaseReadStatus::NotFound);

    // New generation publishes with lease-2 (stale path consumed no ID).
    ValidInputs fit6 = fitInputs(kSession, 6);
    fit6.submission.attachments[0].payload = makePayload(300, 0x55);
    TerminalBridgeResult second = publishInputs(coordinator, std::move(fit6));
    if (!assertPublished(second)) {
        return;
    }
    CAPTRAW_CHECK(second.event->leases.size() == 1);
    if (second.event->leases.size() != 1) {
        return;
    }
    CAPTRAW_CHECK(second.event->leases[0].leaseId == "lease-2");
    expectLiveLease(coordinator, second.event->leases[0], makePayload(300, 0x55));
    CAPTRAW_CHECK(coordinator.readLease("lease-1").status == LeaseReadStatus::NotFound);
    expectLineRoundTrip(*second.event, *second.eventLine);

    const LeaseMetrics metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.added == 2);
    CAPTRAW_CHECK(metrics.liveCount == 1);
    CAPTRAW_CHECK(metrics.liveBytes == 300);
    CAPTRAW_CHECK(metrics.peakLiveCount == 1);
    CAPTRAW_CHECK(metrics.peakLiveBytes == 300);
    CAPTRAW_CHECK(metrics.cancelledByGeneration == 1);
    CAPTRAW_CHECK(metrics.released == 1);
    CAPTRAW_CHECK(metrics.acks == 0);
}

void testCoordinatorDuplicateTerminal() {
    IntentCoordinator coordinator;
    openAndAccept(coordinator, kSession, StreamKind::Fit, 5);
    ValidInputs firstInputs = fitInputs(kSession, 5);
    TerminalBridgeResult first = publishInputs(coordinator, std::move(firstInputs));
    if (!assertPublished(first)) {
        return;
    }
    CAPTRAW_CHECK(first.event->leases.size() == 1 &&
                  first.event->leases[0].leaseId == "lease-1");
    const std::vector<std::uint8_t> originalPayload = makePayload(256, 0x11);
    expectLiveLease(coordinator, first.event->leases[0], originalPayload);

    const LeaseMetrics before = coordinator.metrics();
    ValidInputs duplicateInputs = fitInputs(kSession, 5);
    duplicateInputs.submission.attachments[0].payload = makePayload(999, 0x66);
    TerminalBridgeResult duplicate =
        publishInputs(coordinator, std::move(duplicateInputs));
    expectCoordinatorRejected(duplicate, TerminalStatus::DuplicateTerminal);
    CAPTRAW_CHECK(duplicate.error.find("DuplicateTerminal") != std::string::npos);
    CAPTRAW_CHECK(sameMetrics(coordinator.metrics(), before));
    std::int64_t mark = 0;
    CAPTRAW_CHECK(coordinator.watermark(kSession, StreamKind::Fit, mark) && mark == 5);
    // The original lease keeps its original payload; no new lease was added.
    expectLiveLease(coordinator, first.event->leases[0], originalPayload);
    CAPTRAW_CHECK(coordinator.readLease("lease-2").status == LeaseReadStatus::NotFound);

    // Even after the original lease is acked, the same generation stays duplicate.
    const AckResult ack = coordinator.ackFrame(FrameAck{"lease-1", kSession, 5});
    CAPTRAW_CHECK(ack.status == AckStatus::Acknowledged && ack.acknowledged);
    CAPTRAW_CHECK(coordinator.readLease("lease-1").status == LeaseReadStatus::NotFound);
    const LeaseMetrics afterAck = coordinator.metrics();
    ValidInputs duplicateAgainInputs = fitInputs(kSession, 5);
    TerminalBridgeResult duplicateAgain =
        publishInputs(coordinator, std::move(duplicateAgainInputs));
    expectCoordinatorRejected(duplicateAgain, TerminalStatus::DuplicateTerminal);
    CAPTRAW_CHECK(sameMetrics(coordinator.metrics(), afterAck));
    CAPTRAW_CHECK(coordinator.readLease("lease-2").status == LeaseReadStatus::NotFound);

    // A newer accepted generation can publish and receives lease-2.
    CAPTRAW_CHECK(coordinator.submitIntent(kSession, StreamKind::Fit, 6).accepted());
    ValidInputs fit6 = fitInputs(kSession, 6);
    TerminalBridgeResult next = publishInputs(coordinator, std::move(fit6));
    if (assertPublished(next)) {
        CAPTRAW_CHECK(next.event->leases.size() == 1);
        if (next.event->leases.size() == 1) {
            CAPTRAW_CHECK(next.event->leases[0].leaseId == "lease-2");
            expectLiveLease(coordinator, next.event->leases[0],
                            makePayload(256, 0x11));
        }
    }
}

void testCoordinatorEmptyPayload() {
    const LeaseMetrics zero{};
    {
        IntentCoordinator coordinator;
        CAPTRAW_CHECK(coordinator.openSession(kSession) == SessionOpenStatus::Opened);
        CAPTRAW_CHECK(
            coordinator.submitIntent(kSession, StreamKind::Detail, 9).accepted());
        ValidInputs emptyMask = detailInputs(kSession, 9);
        emptyMask.submission.attachments[1].payload.clear();
        TerminalBridgeResult result = publishInputs(coordinator, std::move(emptyMask));
        expectCoordinatorRejected(result, TerminalStatus::EmptyPayload);
        CAPTRAW_CHECK(result.error.find("EmptyPayload") != std::string::npos);
        CAPTRAW_CHECK(sameMetrics(coordinator.metrics(), zero));
        std::int64_t mark = 0;
        CAPTRAW_CHECK(coordinator.watermark(kSession, StreamKind::Detail, mark));
        CAPTRAW_CHECK(mark == 9);
        CAPTRAW_CHECK(coordinator.readLease("lease-1").status == LeaseReadStatus::NotFound);

        ValidInputs valid = detailInputs(kSession, 9);
        TerminalBridgeResult published = publishInputs(coordinator, std::move(valid));
        if (assertPublished(published)) {
            CAPTRAW_CHECK(published.event->leases.size() == 4);
            if (published.event->leases.size() == 4) {
                CAPTRAW_CHECK(published.event->leases[0].leaseId == "lease-1");
                CAPTRAW_CHECK(published.event->leases[3].leaseId == "lease-4");
            }
        }
    }
    {
        IntentCoordinator coordinator;
        openAndAccept(coordinator, kSession, StreamKind::Fit, 3);
        ValidInputs emptyBase = fitInputs(kSession, 3);
        emptyBase.submission.attachments[0].payload.clear();
        TerminalBridgeResult result = publishInputs(coordinator, std::move(emptyBase));
        expectCoordinatorRejected(result, TerminalStatus::EmptyPayload);
        CAPTRAW_CHECK(sameMetrics(coordinator.metrics(), zero));
        std::int64_t mark = 0;
        CAPTRAW_CHECK(coordinator.watermark(kSession, StreamKind::Fit, mark));
        CAPTRAW_CHECK(mark == 3);

        ValidInputs valid = fitInputs(kSession, 3);
        TerminalBridgeResult published = publishInputs(coordinator, std::move(valid));
        if (assertPublished(published)) {
            CAPTRAW_CHECK(published.event->leases.size() == 1);
            if (published.event->leases.size() == 1) {
                CAPTRAW_CHECK(published.event->leases[0].leaseId == "lease-1");
            }
        }
    }
}

void testStreamIsolationAndSupersede() {
    IntentCoordinator coordinator;
    CAPTRAW_CHECK(coordinator.openSession(kSession) == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(coordinator.submitIntent(kSession, StreamKind::Fit, 5).accepted());
    CAPTRAW_CHECK(coordinator.submitIntent(kSession, StreamKind::Detail, 5).accepted());

    ValidInputs fit5 = fitInputs(kSession, 5);
    TerminalBridgeResult firstFit = publishInputs(coordinator, std::move(fit5));
    ValidInputs detail5 = detailInputs(kSession, 5);
    TerminalBridgeResult firstDetail = publishInputs(coordinator, std::move(detail5));
    if (!assertPublished(firstFit) || !assertPublished(firstDetail)) {
        return;
    }
    CAPTRAW_CHECK(firstFit.event->leases.size() == 1);
    CAPTRAW_CHECK(firstDetail.event->leases.size() == 4);
    if (firstFit.event->leases.size() != 1 ||
        firstDetail.event->leases.size() != 4) {
        return;
    }
    CAPTRAW_CHECK(firstFit.event->leases[0].leaseId == "lease-1");
    CAPTRAW_CHECK(firstDetail.event->leases[0].leaseId == "lease-2");
    CAPTRAW_CHECK(firstDetail.event->leases[3].leaseId == "lease-5");
    expectLiveLease(coordinator, firstFit.event->leases[0], makePayload(256, 0x11));
    LeaseMetrics metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.added == 5 && metrics.liveCount == 5);
    CAPTRAW_CHECK(metrics.liveBytes == 256 + 1760);

    // New fit generation cancels only the previous fit generation's leases.
    CAPTRAW_CHECK(coordinator.submitIntent(kSession, StreamKind::Fit, 6).accepted());
    CAPTRAW_CHECK(coordinator.readLease("lease-1").status == LeaseReadStatus::NotFound);
    for (const char* leaseId : {"lease-2", "lease-3", "lease-4", "lease-5"}) {
        CAPTRAW_CHECK(coordinator.readLease(leaseId).status == LeaseReadStatus::Ok);
    }
    const LeaseMetrics afterFitAccept = coordinator.metrics();

    ValidInputs staleFit = fitInputs(kSession, 5);
    TerminalBridgeResult stale = publishInputs(coordinator, std::move(staleFit));
    expectCoordinatorRejected(stale, TerminalStatus::StaleGeneration);
    CAPTRAW_CHECK(sameMetrics(coordinator.metrics(), afterFitAccept));
    // Live detail leases survive the rejected fit submission.
    expectLiveLease(coordinator, firstDetail.event->leases[0],
                    makePayload(512, 0x21));
    std::int64_t mark = 0;
    CAPTRAW_CHECK(coordinator.watermark(kSession, StreamKind::Fit, mark) && mark == 6);
    CAPTRAW_CHECK(coordinator.watermark(kSession, StreamKind::Detail, mark) && mark == 5);

    // Publishing the accepted fit generation 6 gets the next ID (lease-6).
    ValidInputs fit6 = fitInputs(kSession, 6);
    fit6.submission.attachments[0].payload = makePayload(300, 0x55);
    TerminalBridgeResult secondFit = publishInputs(coordinator, std::move(fit6));
    if (!assertPublished(secondFit)) {
        return;
    }
    CAPTRAW_CHECK(secondFit.event->leases.size() == 1);
    if (secondFit.event->leases.size() != 1) {
        return;
    }
    CAPTRAW_CHECK(secondFit.event->leases[0].leaseId == "lease-6");
    expectLiveLease(coordinator, secondFit.event->leases[0], makePayload(300, 0x55));
    for (const char* leaseId : {"lease-2", "lease-3", "lease-4", "lease-5"}) {
        CAPTRAW_CHECK(coordinator.readLease(leaseId).status == LeaseReadStatus::Ok);
    }

    // A duplicate detail terminal is rejected without touching either stream.
    const LeaseMetrics beforeDuplicate = coordinator.metrics();
    ValidInputs duplicateDetail = detailInputs(kSession, 5);
    TerminalBridgeResult duplicate =
        publishInputs(coordinator, std::move(duplicateDetail));
    expectCoordinatorRejected(duplicate, TerminalStatus::DuplicateTerminal);
    CAPTRAW_CHECK(sameMetrics(coordinator.metrics(), beforeDuplicate));
    expectLiveLease(coordinator, secondFit.event->leases[0], makePayload(300, 0x55));
    CAPTRAW_CHECK(coordinator.readLease("lease-2").status == LeaseReadStatus::Ok);

    // A newer detail generation cancels only detail gen 5 leases; fit stays live.
    CAPTRAW_CHECK(coordinator.submitIntent(kSession, StreamKind::Detail, 7).accepted());
    for (const char* leaseId : {"lease-2", "lease-3", "lease-4", "lease-5"}) {
        CAPTRAW_CHECK(coordinator.readLease(leaseId).status == LeaseReadStatus::NotFound);
    }
    expectLiveLease(coordinator, secondFit.event->leases[0], makePayload(300, 0x55));

    ValidInputs detail7 = detailInputs(kSession, 7);
    TerminalBridgeResult secondDetail = publishInputs(coordinator, std::move(detail7));
    if (!assertPublished(secondDetail)) {
        return;
    }
    CAPTRAW_CHECK(secondDetail.event->leases.size() == 4);
    if (secondDetail.event->leases.size() != 4) {
        return;
    }
    CAPTRAW_CHECK(secondDetail.event->leases[0].leaseId == "lease-7");
    CAPTRAW_CHECK(secondDetail.event->leases[1].leaseId == "lease-8");
    CAPTRAW_CHECK(secondDetail.event->leases[2].leaseId == "lease-9");
    CAPTRAW_CHECK(secondDetail.event->leases[3].leaseId == "lease-10");
    expectLiveLease(coordinator, secondDetail.event->leases[0],
                    makePayload(512, 0x21));
    expectLiveLease(coordinator, secondDetail.event->leases[3],
                    makePayload(1024, 0x84));
    expectLiveLease(coordinator, secondFit.event->leases[0], makePayload(300, 0x55));
    expectLineRoundTrip(*secondDetail.event, *secondDetail.eventLine);

    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.added == 10);
    CAPTRAW_CHECK(metrics.liveCount == 5);
    CAPTRAW_CHECK(metrics.liveBytes == 300 + 1760);
    CAPTRAW_CHECK(metrics.peakLiveCount == 5);
    CAPTRAW_CHECK(metrics.peakLiveBytes == 300 + 1760);
    CAPTRAW_CHECK(metrics.cancelledByGeneration == 5);
    CAPTRAW_CHECK(metrics.released == 5);
    CAPTRAW_CHECK(metrics.acks == 0);
}

} // namespace

int main() {
    testMinimalBaseFit();
    testMultiAttachmentHappyPath();
    testOptionalFieldStates();
    testLocalValidationBoundaries();
    testAttachmentOrderPreservedWithBaseNotFirst();
    testAllowedEncodingColorSpaceMatrix();
    testInvalidLayoutAndMetadataCases();
    testInvalidIdentityRoleAndMaskCases();
    testCoordinatorSessionNotOpen();
    testCoordinatorUnacceptedGeneration();
    testCoordinatorStaleGenerationKeepsOldLease();
    testCoordinatorStaleReplacedGeneration();
    testCoordinatorDuplicateTerminal();
    testCoordinatorEmptyPayload();
    testStreamIsolationAndSupersede();
    return captraw::rpc::test::summary("captraw_rpc_terminal_bridge");
}
