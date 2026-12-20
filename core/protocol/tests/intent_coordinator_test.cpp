// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/protocol/intent_coordinator.hpp"

#include "test_support.hpp"

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using captraw::protocol::AckResult;
using captraw::protocol::AckStatus;
using captraw::protocol::ExpireStatus;
using captraw::protocol::FrameAck;
using captraw::protocol::IntentCoordinator;
using captraw::protocol::IntentSubmitResult;
using captraw::protocol::IntentSubmitStatus;
using captraw::protocol::kMaxGeneration;
using captraw::protocol::LeaseAttachment;
using captraw::protocol::LeaseMetrics;
using captraw::protocol::LeaseReadResult;
using captraw::protocol::LeaseReadStatus;
using captraw::protocol::LeaseRole;
using captraw::protocol::LeaseView;
using captraw::protocol::SessionCloseReason;
using captraw::protocol::SessionCloseResult;
using captraw::protocol::SessionOpenStatus;
using captraw::protocol::StreamKind;
using captraw::protocol::TerminalResult;
using captraw::protocol::TerminalStatus;
using captraw::protocol::TerminalSubmission;

namespace {

const std::string kSessionA = "session-7f3a";
const std::string kSessionB = "session-scan-2";

std::vector<std::uint8_t> bytes(std::initializer_list<std::uint8_t> values) {
    return std::vector<std::uint8_t>(values);
}

LeaseAttachment makeAttachment(LeaseRole role,
                                std::vector<std::uint8_t> payload,
                                std::optional<std::string> maskId = std::nullopt) {
    LeaseAttachment attachment;
    attachment.role = role;
    attachment.maskId = std::move(maskId);
    attachment.payload = std::move(payload);
    return attachment;
}

TerminalSubmission makeTerminal(const std::string& sessionId,
                                StreamKind kind,
                                std::int64_t generation,
                                std::vector<LeaseAttachment> attachments) {
    TerminalSubmission submission;
    submission.sessionId = sessionId;
    submission.kind = kind;
    submission.generation = generation;
    submission.attachments = std::move(attachments);
    return submission;
}

FrameAck makeAck(const std::string& leaseId,
                 const std::string& sessionId,
                 std::int64_t generation) {
    FrameAck ack;
    ack.leaseId = leaseId;
    ack.sessionId = sessionId;
    ack.generation = generation;
    return ack;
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

bool isFailureViewEmpty(const LeaseReadResult& result) {
    return result.status != LeaseReadStatus::Ok && result.view.data == nullptr &&
           result.view.bytes == 0 && result.view.leaseId.empty() &&
           result.view.sessionId.empty() && !result.view.maskId.has_value() &&
           result.view.generation == 0;
}

void checkAccounting(const LeaseMetrics& metrics) {
    CAPTRAW_CHECK(metrics.released ==
                  metrics.acks + metrics.expired + metrics.releasedBySession +
                      metrics.cancelledByGeneration + metrics.cleared);
    CAPTRAW_CHECK(metrics.peakLiveCount >= metrics.liveCount);
    CAPTRAW_CHECK(metrics.peakLiveBytes >= metrics.liveBytes);
}

bool sameMetrics(const LeaseMetrics& left, const LeaseMetrics& right) {
    return left.liveCount == right.liveCount &&
           left.liveBytes == right.liveBytes &&
           left.peakLiveCount == right.peakLiveCount &&
           left.peakLiveBytes == right.peakLiveBytes &&
           left.added == right.added &&
           left.acks == right.acks &&
           left.doubleAck == right.doubleAck &&
           left.unknownAck == right.unknownAck &&
           left.staleAck == right.staleAck &&
           left.released == right.released &&
           left.expired == right.expired &&
           left.releasedBySession == right.releasedBySession &&
           left.cancelledByGeneration == right.cancelledByGeneration &&
           left.cleared == right.cleared;
}

void testOpenCloseValidationAndReopen() {
    IntentCoordinator coordinator;
    CAPTRAW_CHECK(coordinator.openSessionCount() == 0);
    CAPTRAW_CHECK(!coordinator.isSessionOpen(kSessionA));
    CAPTRAW_CHECK(coordinator.openSession("") == SessionOpenStatus::InvalidSessionId);
    CAPTRAW_CHECK(coordinator.openSession(" \t\r\n\f\v") ==
                  SessionOpenStatus::InvalidSessionId);
    CAPTRAW_CHECK(coordinator.openSessionCount() == 0);

    CAPTRAW_CHECK(coordinator.openSession(kSessionA) == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(coordinator.openSessionCount() == 1);
    CAPTRAW_CHECK(coordinator.isSessionOpen(kSessionA));
    CAPTRAW_CHECK(coordinator.openSession(kSessionA) == SessionOpenStatus::AlreadyOpen);
    CAPTRAW_CHECK(coordinator.openSessionCount() == 1);

    // Unknown/invalid closes are harmless no-ops.
    const SessionCloseResult unknownClose =
        coordinator.closeSession(kSessionB, SessionCloseReason::Disconnected);
    CAPTRAW_CHECK(!unknownClose.closed);
    CAPTRAW_CHECK(unknownClose.releasedLeases == 0 && unknownClose.removedWatermarks == 0);
    CAPTRAW_CHECK(!coordinator.closeSession("").closed);
    CAPTRAW_CHECK(coordinator.isSessionOpen(kSessionA));
    CAPTRAW_CHECK(coordinator.openSessionCount() == 1);

    // Reopen starts a fresh lifetime with no watermarks.
    const SessionCloseResult firstClose =
        coordinator.closeSession(kSessionA, SessionCloseReason::Disconnected);
    CAPTRAW_CHECK(firstClose.closed);
    CAPTRAW_CHECK(firstClose.releasedLeases == 0 && firstClose.removedWatermarks == 0);
    CAPTRAW_CHECK(!coordinator.isSessionOpen(kSessionA));
    CAPTRAW_CHECK(coordinator.openSessionCount() == 0);
    CAPTRAW_CHECK(!coordinator.closeSession(kSessionA).closed);

    CAPTRAW_CHECK(coordinator.submitIntent(kSessionA, StreamKind::Fit, 1).status ==
                  IntentSubmitStatus::SessionNotOpen);
    CAPTRAW_CHECK(coordinator.openSession(kSessionA) == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(coordinator.openSessionCount() == 1);
    std::int64_t out = -1;
    CAPTRAW_CHECK(!coordinator.watermark(kSessionA, StreamKind::Fit, out));
    CAPTRAW_CHECK(out == -1);
    const IntentSubmitResult first =
        coordinator.submitIntent(kSessionA, StreamKind::Fit, 1);
    CAPTRAW_CHECK(first.status == IntentSubmitStatus::Accepted);
    CAPTRAW_CHECK(!first.previousWatermark.has_value());
    CAPTRAW_CHECK(first.resultingWatermark.has_value() && *first.resultingWatermark == 1);
    CAPTRAW_CHECK(first.cancelledLeases == 0);
    CAPTRAW_CHECK(coordinator.watermark(kSessionA, StreamKind::Fit, out) && out == 1);
    CAPTRAW_CHECK(coordinator.shouldPublish(kSessionA, StreamKind::Fit, 1));
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSessionA, StreamKind::Detail, 1));

    // Closing an active session removes both watermarks.
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionA, StreamKind::Detail, 8).status ==
                  IntentSubmitStatus::Accepted);
    const SessionCloseResult secondClose =
        coordinator.closeSession(kSessionA, SessionCloseReason::Shutdown);
    CAPTRAW_CHECK(secondClose.closed);
    CAPTRAW_CHECK(secondClose.releasedLeases == 0);
    CAPTRAW_CHECK(secondClose.removedWatermarks == 2);
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSessionA, StreamKind::Fit, 1));
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSessionA, StreamKind::Detail, 8));
    CAPTRAW_CHECK(!coordinator.watermark(kSessionA, StreamKind::Fit, out));
    CAPTRAW_CHECK(out == 1);
    CAPTRAW_CHECK(coordinator.metrics().liveCount == 0 &&
                  coordinator.metrics().liveBytes == 0);
}

void testFitAndDetailAdvanceIndependently() {
    IntentCoordinator coordinator;
    CAPTRAW_CHECK(coordinator.openSession(kSessionA) == SessionOpenStatus::Opened);

    // Each stream accepts a different generation first.
    IntentSubmitResult r = coordinator.submitIntent(kSessionA, StreamKind::Fit, 7);
    CAPTRAW_CHECK(r.status == IntentSubmitStatus::Accepted);
    CAPTRAW_CHECK(r.resultingWatermark.has_value() && *r.resultingWatermark == 7);
    CAPTRAW_CHECK(!r.previousWatermark.has_value());
    CAPTRAW_CHECK(coordinator.shouldPublish(kSessionA, StreamKind::Fit, 7));
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSessionA, StreamKind::Detail, 7));

    r = coordinator.submitIntent(kSessionA, StreamKind::Detail, 8);
    CAPTRAW_CHECK(r.status == IntentSubmitStatus::Accepted);
    CAPTRAW_CHECK(coordinator.shouldPublish(kSessionA, StreamKind::Fit, 7));
    CAPTRAW_CHECK(coordinator.shouldPublish(kSessionA, StreamKind::Detail, 8));
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSessionA, StreamKind::Fit, 8));
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSessionA, StreamKind::Detail, 7));

    // Equal and older generations are stale per stream and change nothing.
    const LeaseMetrics beforeStale = coordinator.metrics();
    r = coordinator.submitIntent(kSessionA, StreamKind::Fit, 7);
    CAPTRAW_CHECK(r.status == IntentSubmitStatus::Stale);
    CAPTRAW_CHECK(!r.previousWatermark.has_value());
    CAPTRAW_CHECK(r.resultingWatermark.has_value() && *r.resultingWatermark == 7);
    CAPTRAW_CHECK(r.cancelledLeases == 0);
    r = coordinator.submitIntent(kSessionA, StreamKind::Fit, 6);
    CAPTRAW_CHECK(r.status == IntentSubmitStatus::Stale);
    CAPTRAW_CHECK(r.resultingWatermark.has_value() && *r.resultingWatermark == 7);
    r = coordinator.submitIntent(kSessionA, StreamKind::Detail, 8);
    CAPTRAW_CHECK(r.status == IntentSubmitStatus::Stale);
    CAPTRAW_CHECK(coordinator.metrics().added == beforeStale.added);
    CAPTRAW_CHECK(coordinator.shouldPublish(kSessionA, StreamKind::Fit, 7));
    CAPTRAW_CHECK(coordinator.shouldPublish(kSessionA, StreamKind::Detail, 8));

    // One edit can submit the same generation to both independent streams.
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionA, StreamKind::Fit, 9).status ==
                  IntentSubmitStatus::Accepted);
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionA, StreamKind::Detail, 9).status ==
                  IntentSubmitStatus::Accepted);
    CAPTRAW_CHECK(coordinator.shouldPublish(kSessionA, StreamKind::Fit, 9));
    CAPTRAW_CHECK(coordinator.shouldPublish(kSessionA, StreamKind::Detail, 9));
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSessionA, StreamKind::Fit, 7));
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSessionA, StreamKind::Detail, 8));

    // Terminals may arrive in a different order than the intents: detail 9
    // first, then fit 9, both publish.
    const std::vector<std::uint8_t> fitBytes{0x11, 0x22, 0x33, 0x44};
    const std::vector<std::uint8_t> detailBytes{0x55, 0x66, 0x77};
    TerminalResult tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Detail, 9,
                     {makeAttachment(LeaseRole::Base, detailBytes)}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::Published);
    CAPTRAW_CHECK(tr.leases.size() == 1 && tr.leases[0].leaseId == "lease-1");
    const std::string detailLease = tr.leases[0].leaseId;
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 9,
                     {makeAttachment(LeaseRole::Base, fitBytes)}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::Published);
    CAPTRAW_CHECK(tr.leases.size() == 1 && tr.leases[0].leaseId == "lease-2");
    const std::string fitLease = tr.leases[0].leaseId;
    LeaseReadResult read = coordinator.readLease(fitLease);
    CAPTRAW_CHECK(read.status == LeaseReadStatus::Ok && sameBytes(read.view, fitBytes));
    read = coordinator.readLease(detailLease);
    CAPTRAW_CHECK(read.status == LeaseReadStatus::Ok && sameBytes(read.view, detailBytes));
    CAPTRAW_CHECK(coordinator.metrics().liveCount == 2);
    CAPTRAW_CHECK(coordinator.metrics().liveBytes == 7);

    // A detail-only pan advances detail to 10 and cancels only old detail
    // leases. Fit 9 watermark, pending state and live lease are untouched.
    r = coordinator.submitIntent(kSessionA, StreamKind::Detail, 10);
    CAPTRAW_CHECK(r.status == IntentSubmitStatus::Accepted);
    CAPTRAW_CHECK(r.previousWatermark.has_value() && *r.previousWatermark == 9);
    CAPTRAW_CHECK(r.resultingWatermark.has_value() && *r.resultingWatermark == 10);
    CAPTRAW_CHECK(r.cancelledLeases == 1);
    CAPTRAW_CHECK(coordinator.shouldPublish(kSessionA, StreamKind::Fit, 9));
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSessionA, StreamKind::Fit, 10));
    CAPTRAW_CHECK(coordinator.shouldPublish(kSessionA, StreamKind::Detail, 10));
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSessionA, StreamKind::Detail, 9));
    CAPTRAW_CHECK(coordinator.readLease(detailLease).status == LeaseReadStatus::NotFound);
    read = coordinator.readLease(fitLease);
    CAPTRAW_CHECK(read.status == LeaseReadStatus::Ok && sameBytes(read.view, fitBytes));
    CAPTRAW_CHECK(coordinator.metrics().liveCount == 1);
    CAPTRAW_CHECK(coordinator.metrics().liveBytes == fitBytes.size());
    CAPTRAW_CHECK(coordinator.metrics().cancelledByGeneration == 1);

    // Late detail 9 terminal is stale and must not publish or create leases,
    // while fit 9 still has its live lease and can be acked normally.
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Detail, 9,
                     {makeAttachment(LeaseRole::Base, bytes({9, 9, 9}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::StaleGeneration);
    CAPTRAW_CHECK(tr.leases.empty());
    CAPTRAW_CHECK(coordinator.metrics().added == 2);
    CAPTRAW_CHECK(coordinator.metrics().liveCount == 1);
    CAPTRAW_CHECK(coordinator.readLease("lease-3").status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(coordinator.ackFrame(makeAck(detailLease, kSessionA, 9)).status ==
                  AckStatus::Released);
    CAPTRAW_CHECK(coordinator.readLease(fitLease).status == LeaseReadStatus::Ok);

    // Detail 10 publishes next; fit 9 still stays live.
    const std::vector<std::uint8_t> detailTen{0xAA, 0xBB, 0xCC, 0xDD};
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Detail, 10,
                     {makeAttachment(LeaseRole::Base, detailTen)}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::Published);
    CAPTRAW_CHECK(tr.leases.size() == 1 && tr.leases[0].leaseId == "lease-3");
    const std::string detailTenLease = tr.leases[0].leaseId;
    CAPTRAW_CHECK(coordinator.readLease(fitLease).status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(coordinator.readLease(detailTenLease).status == LeaseReadStatus::Ok);

    const AckResult fitAck = coordinator.ackFrame(makeAck(fitLease, kSessionA, 9));
    CAPTRAW_CHECK(fitAck.status == AckStatus::Acknowledged && fitAck.acknowledged);
    const AckResult detailAck =
        coordinator.ackFrame(makeAck(detailTenLease, kSessionA, 10));
    CAPTRAW_CHECK(detailAck.status == AckStatus::Acknowledged && detailAck.acknowledged);
    const LeaseMetrics metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    // Peak is fit 9 (4 bytes) + detail 10 (4 bytes) = 2 leases / 8 bytes.
    CAPTRAW_CHECK(metrics.peakLiveCount == 2 && metrics.peakLiveBytes == 8);
    CAPTRAW_CHECK(metrics.added == 3 && metrics.acks == 2 && metrics.released == 3);
    CAPTRAW_CHECK(metrics.cancelledByGeneration == 1 && metrics.staleAck == 1);
    CAPTRAW_CHECK(metrics.doubleAck == 0 && metrics.unknownAck == 0);
    checkAccounting(metrics);
}

void testLateDetailTerminalDoesNotBlockFitPublish() {
    IntentCoordinator coordinator;
    CAPTRAW_CHECK(coordinator.openSession(kSessionB) == SessionOpenStatus::Opened);
    // One edit accepts generation 9 on both streams, then a detail pan
    // advances only detail to 10 before detail 9 has delivered a terminal.
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionB, StreamKind::Fit, 9).status ==
                  IntentSubmitStatus::Accepted);
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionB, StreamKind::Detail, 9).status ==
                  IntentSubmitStatus::Accepted);
    const IntentSubmitResult detailAdvance =
        coordinator.submitIntent(kSessionB, StreamKind::Detail, 10);
    CAPTRAW_CHECK(detailAdvance.status == IntentSubmitStatus::Accepted);
    CAPTRAW_CHECK(detailAdvance.previousWatermark.has_value() &&
                  *detailAdvance.previousWatermark == 9);
    CAPTRAW_CHECK(detailAdvance.cancelledLeases == 0);
    CAPTRAW_CHECK(coordinator.shouldPublish(kSessionB, StreamKind::Fit, 9));
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSessionB, StreamKind::Detail, 9));
    CAPTRAW_CHECK(coordinator.shouldPublish(kSessionB, StreamKind::Detail, 10));

    // Late detail 9 is stale: no publish, no lease, no ID consumed. It must
    // not alter fit 9's terminal state or watermark.
    TerminalResult tr = coordinator.submitTerminal(
        makeTerminal(kSessionB, StreamKind::Detail, 9,
                     {makeAttachment(LeaseRole::Base, bytes({9, 9}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::StaleGeneration);
    CAPTRAW_CHECK(tr.leases.empty());
    CAPTRAW_CHECK(coordinator.metrics().added == 0 &&
                  coordinator.metrics().liveCount == 0);
    CAPTRAW_CHECK(coordinator.shouldPublish(kSessionB, StreamKind::Fit, 9));

    // fit 9 still publishes afterwards, and detail 10 can publish too.
    const std::vector<std::uint8_t> fitBytes{1, 2, 3};
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionB, StreamKind::Fit, 9,
                     {makeAttachment(LeaseRole::Base, fitBytes)}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::Published);
    CAPTRAW_CHECK(tr.leases.size() == 1 && tr.leases[0].leaseId == "lease-1");
    const std::string fitLease = tr.leases[0].leaseId;
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionB, StreamKind::Detail, 10,
                     {makeAttachment(LeaseRole::Base, bytes({4, 5, 6, 7}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::Published);
    CAPTRAW_CHECK(tr.leases.size() == 1 && tr.leases[0].leaseId == "lease-2");
    const std::string detailLease = tr.leases[0].leaseId;
    const LeaseReadResult fitRead = coordinator.readLease(fitLease);
    CAPTRAW_CHECK(fitRead.status == LeaseReadStatus::Ok &&
                  sameBytes(fitRead.view, fitBytes));
    CAPTRAW_CHECK(coordinator.readLease(detailLease).status == LeaseReadStatus::Ok);

    CAPTRAW_CHECK(coordinator.ackFrame(makeAck(fitLease, kSessionB, 9)).acknowledged);
    CAPTRAW_CHECK(coordinator.ackFrame(makeAck(detailLease, kSessionB, 10)).acknowledged);
    const LeaseMetrics metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.added == 2 && metrics.acks == 2 && metrics.released == 2);
    checkAccounting(metrics);
}

void testMultiAttachmentTerminalReadAndAck() {
    IntentCoordinator coordinator;
    CAPTRAW_CHECK(coordinator.openSession(kSessionA) == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionA, StreamKind::Detail, 42).status ==
                  IntentSubmitStatus::Accepted);

    const std::vector<std::uint8_t> baseBytes{0x01, 0x02, 0x03, 0x04};
    const std::vector<std::uint8_t> maskBytes{0x10, 0x20, 0x30};
    const std::vector<std::uint8_t> luminanceBytes{0x40, 0x50};
    const std::vector<std::uint8_t> linearBytes{0x60, 0x70, 0x80, 0x90, 0xA0};
    const std::uint64_t allBytes =
        baseBytes.size() + maskBytes.size() + luminanceBytes.size() + linearBytes.size();

    TerminalResult result = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Detail, 42,
                     {makeAttachment(LeaseRole::Base, baseBytes),
                      makeAttachment(LeaseRole::Mask, maskBytes, std::string("mask-17")),
                      makeAttachment(LeaseRole::Luminance, luminanceBytes),
                      makeAttachment(LeaseRole::Linear, linearBytes)}));
    CAPTRAW_CHECK(result.status == TerminalStatus::Published);
    CAPTRAW_CHECK(result.leases.size() == 4);
    CAPTRAW_CHECK(result.leases[0].leaseId == "lease-1" &&
                  result.leases[0].role == LeaseRole::Base &&
                  !result.leases[0].maskId.has_value() &&
                  result.leases[0].bytes == baseBytes.size());
    CAPTRAW_CHECK(result.leases[1].leaseId == "lease-2" &&
                  result.leases[1].role == LeaseRole::Mask &&
                  result.leases[1].maskId.has_value() &&
                  *result.leases[1].maskId == "mask-17" &&
                  result.leases[1].bytes == maskBytes.size());
    CAPTRAW_CHECK(result.leases[2].leaseId == "lease-3" &&
                  result.leases[2].role == LeaseRole::Luminance &&
                  !result.leases[2].maskId.has_value() &&
                  result.leases[2].bytes == luminanceBytes.size());
    CAPTRAW_CHECK(result.leases[3].leaseId == "lease-4" &&
                  result.leases[3].role == LeaseRole::Linear &&
                  !result.leases[3].maskId.has_value() &&
                  result.leases[3].bytes == linearBytes.size());
    LeaseMetrics metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 4 && metrics.liveBytes == allBytes);
    CAPTRAW_CHECK(metrics.peakLiveCount == 4 && metrics.peakLiveBytes == allBytes);
    CAPTRAW_CHECK(metrics.added == 4 && metrics.acks == 0 && metrics.released == 0);
    checkAccounting(metrics);

    // Every attachment preserves its role, optional maskId and exact bytes.
    const LeaseReadResult baseRead = coordinator.readLease("lease-1");
    CAPTRAW_CHECK(baseRead.status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(baseRead.view.leaseId == "lease-1" &&
                  baseRead.view.sessionId == kSessionA &&
                  baseRead.view.generation == 42 &&
                  baseRead.view.kind == StreamKind::Detail &&
                  baseRead.view.role == LeaseRole::Base &&
                  !baseRead.view.maskId.has_value() &&
                  sameBytes(baseRead.view, baseBytes));
    const LeaseReadResult maskRead = coordinator.readLease("lease-2");
    CAPTRAW_CHECK(maskRead.status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(maskRead.view.role == LeaseRole::Mask &&
                  maskRead.view.maskId.has_value() &&
                  *maskRead.view.maskId == "mask-17" &&
                  sameBytes(maskRead.view, maskBytes));
    const LeaseReadResult lumRead = coordinator.readLease("lease-3");
    CAPTRAW_CHECK(lumRead.status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(lumRead.view.role == LeaseRole::Luminance &&
                  !lumRead.view.maskId.has_value() &&
                  sameBytes(lumRead.view, luminanceBytes));
    const LeaseReadResult linearRead = coordinator.readLease("lease-4");
    CAPTRAW_CHECK(linearRead.status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(linearRead.view.role == LeaseRole::Linear &&
                  !linearRead.view.maskId.has_value() &&
                  sameBytes(linearRead.view, linearBytes));

    // Cross-session or wrong-generation acks are identity mismatches: they
    // acknowledge nothing, keep the lease live and do not touch counters.
    const LeaseMetrics beforeMismatch = coordinator.metrics();
    AckResult ack = coordinator.ackFrame(makeAck("lease-1", kSessionB, 42));
    CAPTRAW_CHECK(ack.status == AckStatus::IdentityMismatch && !ack.acknowledged);
    ack = coordinator.ackFrame(makeAck("lease-1", kSessionA, 41));
    CAPTRAW_CHECK(ack.status == AckStatus::IdentityMismatch && !ack.acknowledged);
    ack = coordinator.ackFrame(makeAck("lease-1", kSessionA, 43));
    CAPTRAW_CHECK(ack.status == AckStatus::IdentityMismatch && !ack.acknowledged);
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 4 && metrics.liveBytes == allBytes);
    CAPTRAW_CHECK(metrics.acks == beforeMismatch.acks &&
                  metrics.released == beforeMismatch.released &&
                  metrics.doubleAck == beforeMismatch.doubleAck &&
                  metrics.staleAck == beforeMismatch.staleAck &&
                  metrics.unknownAck == beforeMismatch.unknownAck);
    CAPTRAW_CHECK(coordinator.readLease("lease-1").status == LeaseReadStatus::Ok);

    // First valid ack releases only that payload immediately.
    ack = coordinator.ackFrame(makeAck("lease-1", kSessionA, 42));
    CAPTRAW_CHECK(ack.status == AckStatus::Acknowledged && ack.acknowledged);
    const LeaseReadResult baseAfterAck = coordinator.readLease("lease-1");
    CAPTRAW_CHECK(baseAfterAck.status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(isFailureViewEmpty(baseAfterAck));
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 3 &&
                  metrics.liveBytes == allBytes - baseBytes.size());
    CAPTRAW_CHECK(metrics.acks == 1 && metrics.released == 1);
    CAPTRAW_CHECK(metrics.peakLiveCount == 4 && metrics.peakLiveBytes == allBytes);
    CAPTRAW_CHECK(coordinator.readLease("lease-2").status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(coordinator.readLease("lease-3").status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(coordinator.readLease("lease-4").status == LeaseReadStatus::Ok);

    // Duplicate acks are acknowledged:false and never free anything twice.
    ack = coordinator.ackFrame(makeAck("lease-1", kSessionA, 42));
    CAPTRAW_CHECK(ack.status == AckStatus::AlreadyAcknowledged && !ack.acknowledged);
    ack = coordinator.ackFrame(makeAck("lease-1", kSessionA, 42));
    CAPTRAW_CHECK(ack.status == AckStatus::AlreadyAcknowledged && !ack.acknowledged);
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 3 &&
                  metrics.liveBytes == allBytes - baseBytes.size());
    CAPTRAW_CHECK(metrics.acks == 1 && metrics.released == 1);
    CAPTRAW_CHECK(metrics.doubleAck == 2 && metrics.staleAck == 0 &&
                  metrics.unknownAck == 0);

    // Unknown lease IDs and shape-invalid acks are rejected without changing
    // any live lease or the successful-release counters.
    ack = coordinator.ackFrame(makeAck("lease-never-issued", kSessionA, 42));
    CAPTRAW_CHECK(ack.status == AckStatus::UnknownLease && !ack.acknowledged);
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.unknownAck == 1);
    const LeaseMetrics beforeInvalidAck = metrics;
    CAPTRAW_CHECK(coordinator.ackFrame(makeAck("", kSessionA, 42)).status ==
                  AckStatus::InvalidLeaseId);
    CAPTRAW_CHECK(coordinator.ackFrame(makeAck("  \t", kSessionA, 42)).status ==
                  AckStatus::InvalidLeaseId);
    CAPTRAW_CHECK(coordinator.ackFrame(makeAck("lease-2", "", 42)).status ==
                  AckStatus::InvalidSessionId);
    CAPTRAW_CHECK(coordinator.ackFrame(makeAck("lease-2", " \n", 42)).status ==
                  AckStatus::InvalidSessionId);
    CAPTRAW_CHECK(coordinator.ackFrame(makeAck("lease-2", kSessionA, 0)).status ==
                  AckStatus::InvalidGeneration);
    CAPTRAW_CHECK(coordinator.ackFrame(makeAck("lease-2", kSessionA, -1)).status ==
                  AckStatus::InvalidGeneration);
    CAPTRAW_CHECK(coordinator.ackFrame(makeAck("lease-2", kSessionA,
                                               kMaxGeneration + 1)).status ==
                  AckStatus::InvalidGeneration);
    // Validation order is leaseId -> sessionId -> generation.
    CAPTRAW_CHECK(coordinator.ackFrame(makeAck("", "", 0)).status ==
                  AckStatus::InvalidLeaseId);
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == beforeInvalidAck.liveCount &&
                  metrics.liveBytes == beforeInvalidAck.liveBytes &&
                  metrics.added == beforeInvalidAck.added &&
                  metrics.acks == beforeInvalidAck.acks &&
                  metrics.released == beforeInvalidAck.released &&
                  metrics.doubleAck == beforeInvalidAck.doubleAck &&
                  metrics.staleAck == beforeInvalidAck.staleAck &&
                  metrics.unknownAck == beforeInvalidAck.unknownAck);
    CAPTRAW_CHECK(coordinator.readLease("lease-2").status == LeaseReadStatus::Ok);

    // Masks without a maskId are legal; each role acks independently.
    for (const char* leaseId : {"lease-2", "lease-3", "lease-4"}) {
        ack = coordinator.ackFrame(makeAck(leaseId, kSessionA, 42));
        CAPTRAW_CHECK(ack.status == AckStatus::Acknowledged && ack.acknowledged);
    }
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.peakLiveCount == 4 && metrics.peakLiveBytes == allBytes);
    CAPTRAW_CHECK(metrics.added == 4 && metrics.acks == 4 && metrics.released == 4);
    CAPTRAW_CHECK(metrics.doubleAck == 2 && metrics.unknownAck == 1 &&
                  metrics.staleAck == 0);
    CAPTRAW_CHECK(coordinator.readLease("lease-2").status == LeaseReadStatus::NotFound);
    ack = coordinator.ackFrame(makeAck("lease-4", kSessionA, 42));
    CAPTRAW_CHECK(ack.status == AckStatus::AlreadyAcknowledged && !ack.acknowledged);
    checkAccounting(coordinator.metrics());

    // A terminal with a Mask attachment that omits maskId also publishes.
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionA, StreamKind::Detail, 43).status ==
                  IntentSubmitStatus::Accepted);
    result = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Detail, 43,
                     {makeAttachment(LeaseRole::Base, bytes({1})),
                      makeAttachment(LeaseRole::Mask, bytes({2}))}));
    CAPTRAW_CHECK(result.status == TerminalStatus::Published);
    CAPTRAW_CHECK(result.leases.size() == 2);
    CAPTRAW_CHECK(result.leases[1].role == LeaseRole::Mask &&
                  !result.leases[1].maskId.has_value());
    const LeaseReadResult maskNoId = coordinator.readLease(result.leases[1].leaseId);
    CAPTRAW_CHECK(maskNoId.status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(maskNoId.view.role == LeaseRole::Mask &&
                  !maskNoId.view.maskId.has_value());
    CAPTRAW_CHECK(coordinator.ackFrame(
                      makeAck(result.leases[0].leaseId, kSessionA, 43)).acknowledged);
    CAPTRAW_CHECK(coordinator.ackFrame(
                      makeAck(result.leases[1].leaseId, kSessionA, 43)).acknowledged);
    checkAccounting(coordinator.metrics());
}

void testTerminalValidationAndDuplicate() {
    IntentCoordinator coordinator;
    CAPTRAW_CHECK(coordinator.openSession(kSessionA) == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(coordinator.openSession(kSessionB) == SessionOpenStatus::Opened);

    // No accepted intent yet: a syntactically valid terminal is unaccepted.
    TerminalResult tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 1,
                     {makeAttachment(LeaseRole::Base, bytes({1}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::UnacceptedGeneration);
    CAPTRAW_CHECK(tr.leases.empty());
    CAPTRAW_CHECK(coordinator.metrics().added == 0 &&
                  coordinator.metrics().liveCount == 0);

    CAPTRAW_CHECK(coordinator.submitIntent(kSessionA, StreamKind::Fit, 9).status ==
                  IntentSubmitStatus::Accepted);

    // Identity errors on submission happen before any state or lease change.
    tr = coordinator.submitTerminal(
        makeTerminal("", StreamKind::Fit, 9,
                     {makeAttachment(LeaseRole::Base, bytes({1}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::InvalidSessionId);
    tr = coordinator.submitTerminal(
        makeTerminal(" \t\r\n", StreamKind::Fit, 9,
                     {makeAttachment(LeaseRole::Base, bytes({1}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::InvalidSessionId);
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionB, StreamKind::Fit, 9,
                     {makeAttachment(LeaseRole::Base, bytes({1}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::UnacceptedGeneration);
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 0,
                     {makeAttachment(LeaseRole::Base, bytes({1}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::InvalidGeneration);
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, -9,
                     {makeAttachment(LeaseRole::Base, bytes({1}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::InvalidGeneration);
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, kMaxGeneration + 1,
                     {makeAttachment(LeaseRole::Base, bytes({1}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::InvalidGeneration);
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, static_cast<StreamKind>(9), 9,
                     {makeAttachment(LeaseRole::Base, bytes({1}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::InvalidKind);
    // Identity checks precede attachment checks.
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionB, StreamKind::Fit, 9, {}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::UnacceptedGeneration);
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 8, {}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::StaleGeneration);
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 10, {}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::UnacceptedGeneration);
    CAPTRAW_CHECK(tr.leases.empty());
    CAPTRAW_CHECK(coordinator.metrics().added == 0);

    // Invalid attachment sets never create a lease, never consume an ID and
    // leave the current intent publishable (terminal state still pending).
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 9, {}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::EmptyAttachments);
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 9,
                     {makeAttachment(LeaseRole::Mask, bytes({1}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::MissingBaseLease);
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 9,
                     {makeAttachment(LeaseRole::Base, bytes({1})),
                      makeAttachment(LeaseRole::Base, bytes({2}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::DuplicateBaseLease);
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 9,
                     {makeAttachment(LeaseRole::Base, bytes({1})),
                      makeAttachment(LeaseRole::Mask, bytes({2})),
                      makeAttachment(LeaseRole::Mask, bytes({3}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::DuplicateRole);
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 9,
                     {makeAttachment(LeaseRole::Base, bytes({1})),
                      makeAttachment(LeaseRole::Luminance, bytes({2})),
                      makeAttachment(LeaseRole::Luminance, bytes({3}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::DuplicateRole);
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 9,
                     {makeAttachment(LeaseRole::Base, bytes({1})),
                      makeAttachment(LeaseRole::Linear, bytes({2})),
                      makeAttachment(LeaseRole::Linear, bytes({3}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::DuplicateRole);
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 9,
                     {makeAttachment(LeaseRole::Base, bytes({1})),
                      makeAttachment(static_cast<LeaseRole>(9), bytes({2}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::InvalidRole);
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 9,
                     {makeAttachment(LeaseRole::Mask, bytes({1}), std::string())}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::InvalidMaskId);
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 9,
                     {makeAttachment(LeaseRole::Mask, bytes({1}), std::string(" \t"))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::InvalidMaskId);
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 9,
                     {makeAttachment(LeaseRole::Base, bytes({1}), std::string("mask-1"))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::InvalidMaskId);
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 9,
                     {makeAttachment(LeaseRole::Linear, bytes({1}),
                                     std::string("mask-1"))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::InvalidMaskId);
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 9,
                     {makeAttachment(LeaseRole::Base, {})}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::EmptyPayload);
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 9,
                     {makeAttachment(LeaseRole::Base, bytes({1})),
                      makeAttachment(LeaseRole::Mask, {})}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::EmptyPayload);
    CAPTRAW_CHECK(tr.leases.empty());
    LeaseMetrics metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.added == 0 && metrics.liveCount == 0 &&
                  metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.peakLiveCount == 0 && metrics.peakLiveBytes == 0);
    CAPTRAW_CHECK(metrics.released == 0 && metrics.acks == 0);
    CAPTRAW_CHECK(coordinator.shouldPublish(kSessionA, StreamKind::Fit, 9));
    CAPTRAW_CHECK(coordinator.readLease("lease-1").status == LeaseReadStatus::NotFound);

    // Failed submissions consumed neither terminal state nor a lease ID.
    const std::vector<std::uint8_t> payload{7, 8, 9};
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 9,
                     {makeAttachment(LeaseRole::Base, payload)}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::Published);
    CAPTRAW_CHECK(tr.leases.size() == 1 && tr.leases[0].leaseId == "lease-1");
    const std::string liveLease = tr.leases[0].leaseId;
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 1 && metrics.liveBytes == payload.size());
    CAPTRAW_CHECK(metrics.added == 1 && metrics.peakLiveCount == 1 &&
                  metrics.peakLiveBytes == payload.size());

    // A second terminal for the same accepted generation is discarded even
    // with otherwise valid attachments; no lease is created and the existing
    // live lease/payload remains untouched.
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 9,
                     {makeAttachment(LeaseRole::Base, bytes({0xDE, 0xAD}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::DuplicateTerminal);
    CAPTRAW_CHECK(tr.leases.empty());
    tr = coordinator.submitTerminal(makeTerminal(kSessionA, StreamKind::Fit, 9, {}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::DuplicateTerminal);
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 1 && metrics.liveBytes == payload.size());
    CAPTRAW_CHECK(metrics.added == 1 && metrics.released == 0);
    CAPTRAW_CHECK(coordinator.readLease("lease-2").status == LeaseReadStatus::NotFound);
    const LeaseReadResult liveRead = coordinator.readLease(liveLease);
    CAPTRAW_CHECK(liveRead.status == LeaseReadStatus::Ok &&
                  sameBytes(liveRead.view, payload));

    // The same generation number on the other stream is independent.
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionA, StreamKind::Detail, 9).status ==
                  IntentSubmitStatus::Accepted);
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Detail, 9,
                     {makeAttachment(LeaseRole::Base, bytes({4, 5}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::Published);
    CAPTRAW_CHECK(tr.leases.size() == 1 && tr.leases[0].leaseId == "lease-2");

    CAPTRAW_CHECK(coordinator.ackFrame(makeAck(liveLease, kSessionA, 9)).acknowledged);
    CAPTRAW_CHECK(coordinator.ackFrame(makeAck("lease-2", kSessionA, 9)).acknowledged);
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.added == 2 && metrics.acks == 2 && metrics.released == 2);
    checkAccounting(metrics);
}

void testNewIntentSupersedesOldLeasesAndTerminal() {
    IntentCoordinator coordinator;
    CAPTRAW_CHECK(coordinator.openSession(kSessionA) == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionA, StreamKind::Fit, 9).status ==
                  IntentSubmitStatus::Accepted);

    const std::vector<std::uint8_t> baseBytes{1, 2, 3, 4};
    const std::vector<std::uint8_t> maskBytes{5, 6, 7, 8, 9};
    TerminalResult tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 9,
                     {makeAttachment(LeaseRole::Base, baseBytes),
                      makeAttachment(LeaseRole::Mask, maskBytes, std::string("mask-9"))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::Published);
    CAPTRAW_CHECK(tr.leases.size() == 2);
    const std::string oldBase = tr.leases[0].leaseId;
    const std::string oldMask = tr.leases[1].leaseId;
    LeaseMetrics metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 2 && metrics.liveBytes == 9);
    CAPTRAW_CHECK(metrics.added == 2);

    // Accepting a newer fit intent supersedes generation 9 immediately and
    // cancels both old fit leases without touching any future/current intent.
    IntentSubmitResult ir = coordinator.submitIntent(kSessionA, StreamKind::Fit, 10);
    CAPTRAW_CHECK(ir.status == IntentSubmitStatus::Accepted);
    CAPTRAW_CHECK(ir.previousWatermark.has_value() && *ir.previousWatermark == 9);
    CAPTRAW_CHECK(ir.resultingWatermark.has_value() && *ir.resultingWatermark == 10);
    CAPTRAW_CHECK(ir.cancelledLeases == 2);
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSessionA, StreamKind::Fit, 9));
    CAPTRAW_CHECK(coordinator.shouldPublish(kSessionA, StreamKind::Fit, 10));
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.cancelledByGeneration == 2 && metrics.released == 2);
    CAPTRAW_CHECK(metrics.peakLiveCount == 2 && metrics.peakLiveBytes == 9);
    const LeaseReadResult oldRead = coordinator.readLease(oldMask);
    CAPTRAW_CHECK(oldRead.status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(isFailureViewEmpty(oldRead));
    checkAccounting(metrics);

    // Late terminal of the superseded generation is rejected as stale and
    // creates no live lease or terminal state for generation 10.
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 9,
                     {makeAttachment(LeaseRole::Base, bytes({0xAA, 0xBB}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::StaleGeneration);
    CAPTRAW_CHECK(tr.leases.empty());
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.added == 2 && metrics.released == 2);
    CAPTRAW_CHECK(metrics.cancelledByGeneration == 2);
    CAPTRAW_CHECK(coordinator.readLease("lease-3").status == LeaseReadStatus::NotFound);

    // Late acks of cancelled leases are acknowledged:false and counted stale,
    // never freeing anything twice or reviving a lease.
    AckResult ack = coordinator.ackFrame(makeAck(oldBase, kSessionA, 9));
    CAPTRAW_CHECK(ack.status == AckStatus::Released && !ack.acknowledged);
    ack = coordinator.ackFrame(makeAck(oldMask, kSessionA, 9));
    CAPTRAW_CHECK(ack.status == AckStatus::Released && !ack.acknowledged);
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.staleAck == 2 && metrics.doubleAck == 0 &&
                  metrics.unknownAck == 0);
    CAPTRAW_CHECK(metrics.released == 2 && metrics.acks == 0);
    checkAccounting(metrics);

    // Generation 10 is still pending and publishes normally; its lease gets
    // the next monotonic ID (no ID was consumed by rejected submissions).
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 10,
                     {makeAttachment(LeaseRole::Base, baseBytes)}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::Published);
    CAPTRAW_CHECK(tr.leases.size() == 1 && tr.leases[0].leaseId == "lease-3");
    const std::string currentLease = tr.leases[0].leaseId;
    CAPTRAW_CHECK(coordinator.ackFrame(makeAck(currentLease, kSessionA, 10)).acknowledged);

    // New intent before the previous terminal arrives: old terminal is stale,
    // new generation publishes; no superseded generation prints leases.
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionA, StreamKind::Fit, 11).status ==
                  IntentSubmitStatus::Accepted);
    ir = coordinator.submitIntent(kSessionA, StreamKind::Fit, 12);
    CAPTRAW_CHECK(ir.status == IntentSubmitStatus::Accepted);
    CAPTRAW_CHECK(ir.previousWatermark.has_value() && *ir.previousWatermark == 11);
    CAPTRAW_CHECK(ir.cancelledLeases == 0);
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 11,
                     {makeAttachment(LeaseRole::Base, bytes({1}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::StaleGeneration);
    CAPTRAW_CHECK(tr.leases.empty());
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 12,
                     {makeAttachment(LeaseRole::Base, bytes({2, 3}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::Published);
    CAPTRAW_CHECK(tr.leases.size() == 1 && tr.leases[0].leaseId == "lease-4");
    CAPTRAW_CHECK(coordinator.ackFrame(makeAck("lease-4", kSessionA, 12)).acknowledged);
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.added == 4 && metrics.acks == 2 && metrics.released == 4);
    CAPTRAW_CHECK(metrics.cancelledByGeneration == 2 && metrics.staleAck == 2);
    checkAccounting(metrics);
}

void testSessionCloseReopenAndLateArrivals() {
    IntentCoordinator coordinator;
    CAPTRAW_CHECK(coordinator.openSession(kSessionA) == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionA, StreamKind::Fit, 7).status ==
                  IntentSubmitStatus::Accepted);
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionA, StreamKind::Detail, 8).status ==
                  IntentSubmitStatus::Accepted);

    TerminalResult tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 7,
                     {makeAttachment(LeaseRole::Base, bytes({1, 2, 3})),
                      makeAttachment(LeaseRole::Mask, bytes({4, 5}),
                                     std::string("mask-7"))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::Published);
    const std::string oldFitBase = tr.leases[0].leaseId;
    const std::string oldFitMask = tr.leases[1].leaseId;
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Detail, 8,
                     {makeAttachment(LeaseRole::Base, bytes({6, 7, 8, 9}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::Published);
    const std::string oldDetailBase = tr.leases[0].leaseId;
    LeaseMetrics metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 3 && metrics.liveBytes == 9);
    CAPTRAW_CHECK(metrics.added == 3);

    // Closing releases every live lease of the session, drops both watermarks
    // and forgets terminal-delivered state.
    const SessionCloseResult closed =
        coordinator.closeSession(kSessionA, SessionCloseReason::Disconnected);
    CAPTRAW_CHECK(closed.closed);
    CAPTRAW_CHECK(closed.releasedLeases == 3);
    CAPTRAW_CHECK(closed.removedWatermarks == 2);
    CAPTRAW_CHECK(!coordinator.isSessionOpen(kSessionA));
    CAPTRAW_CHECK(coordinator.openSessionCount() == 0);
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSessionA, StreamKind::Fit, 7));
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSessionA, StreamKind::Detail, 8));
    std::int64_t out = 100;
    CAPTRAW_CHECK(!coordinator.watermark(kSessionA, StreamKind::Fit, out) && out == 100);
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.releasedBySession == 3 && metrics.released == 3);
    CAPTRAW_CHECK(metrics.acks == 0 && metrics.peakLiveCount == 3 &&
                  metrics.peakLiveBytes == 9);
    checkAccounting(metrics);

    for (const std::string& leaseId : {oldFitBase, oldFitMask, oldDetailBase}) {
        const LeaseReadResult read = coordinator.readLease(leaseId);
        CAPTRAW_CHECK(read.status == LeaseReadStatus::NotFound);
        CAPTRAW_CHECK(isFailureViewEmpty(read));
    }

    // Late arrivals after close change nothing and never revive old state.
    const IntentSubmitResult lateIntent =
        coordinator.submitIntent(kSessionA, StreamKind::Fit, 10);
    CAPTRAW_CHECK(lateIntent.status == IntentSubmitStatus::SessionNotOpen);
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 7,
                     {makeAttachment(LeaseRole::Base, bytes({0xEE}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::SessionNotOpen);
    CAPTRAW_CHECK(tr.leases.empty());
    AckResult ack = coordinator.ackFrame(makeAck(oldFitBase, kSessionA, 7));
    CAPTRAW_CHECK(ack.status == AckStatus::Released && !ack.acknowledged);
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.staleAck == 1 && metrics.doubleAck == 0 &&
                  metrics.unknownAck == 0);
    CAPTRAW_CHECK(metrics.added == 3 && metrics.liveCount == 0 &&
                  metrics.liveBytes == 0);
    CAPTRAW_CHECK(!coordinator.isSessionOpen(kSessionA));

    // Reopening the same id starts fresh: old terminal events do not match a
    // restored watermark, and a lower generation is accepted as first intent.
    CAPTRAW_CHECK(coordinator.openSession(kSessionA) == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(coordinator.isSessionOpen(kSessionA));
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSessionA, StreamKind::Fit, 7));
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSessionA, StreamKind::Detail, 8));
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 7,
                     {makeAttachment(LeaseRole::Base, bytes({0xEE}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::UnacceptedGeneration);
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Detail, 8,
                     {makeAttachment(LeaseRole::Base, bytes({0xEF}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::UnacceptedGeneration);
    ack = coordinator.ackFrame(makeAck(oldFitBase, kSessionA, 7));
    CAPTRAW_CHECK(ack.status == AckStatus::Released && !ack.acknowledged);
    CAPTRAW_CHECK(coordinator.readLease(oldFitBase).status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(coordinator.metrics().added == 3);

    IntentSubmitResult fresh =
        coordinator.submitIntent(kSessionA, StreamKind::Fit, 5);
    CAPTRAW_CHECK(fresh.status == IntentSubmitStatus::Accepted);
    CAPTRAW_CHECK(!fresh.previousWatermark.has_value());
    CAPTRAW_CHECK(fresh.resultingWatermark.has_value() && *fresh.resultingWatermark == 5);
    CAPTRAW_CHECK(fresh.cancelledLeases == 0);
    // Old generation 7 is now ahead of the fresh watermark, so it is not an
    // accepted generation (it cannot publish).
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 7,
                     {makeAttachment(LeaseRole::Base, bytes({0xEE}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::UnacceptedGeneration);
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 5,
                     {makeAttachment(LeaseRole::Base, bytes({0x21, 0x22, 0x23}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::Published);
    CAPTRAW_CHECK(tr.leases.size() == 1 && tr.leases[0].leaseId == "lease-4");
    CAPTRAW_CHECK(coordinator.readLease("lease-4").status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(coordinator.readLease(oldFitMask).status == LeaseReadStatus::NotFound);
    ack = coordinator.ackFrame(makeAck("lease-4", kSessionA, 5));
    CAPTRAW_CHECK(ack.status == AckStatus::Acknowledged && ack.acknowledged);
    ack = coordinator.ackFrame(makeAck("lease-4", kSessionA, 5));
    CAPTRAW_CHECK(ack.status == AckStatus::AlreadyAcknowledged && !ack.acknowledged);
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.added == 4 && metrics.acks == 1 &&
                  metrics.releasedBySession == 3);
    CAPTRAW_CHECK(metrics.released == 4 && metrics.staleAck == 2 &&
                  metrics.doubleAck == 1);
    checkAccounting(metrics);

    // A different session id remains completely independent.
    CAPTRAW_CHECK(coordinator.openSession(kSessionB) == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(coordinator.openSessionCount() == 2);
    CAPTRAW_CHECK(coordinator.shouldPublish(kSessionA, StreamKind::Fit, 5));
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSessionB, StreamKind::Fit, 5));
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionB, StreamKind::Fit, 5).status ==
                  IntentSubmitStatus::Accepted);
    CAPTRAW_CHECK(coordinator.shouldPublish(kSessionB, StreamKind::Fit, 5));
    CAPTRAW_CHECK(coordinator.shouldPublish(kSessionA, StreamKind::Fit, 5));
}

void testExpireLeaseLifecycle() {
    IntentCoordinator coordinator;
    CAPTRAW_CHECK(coordinator.openSession(kSessionA) == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionA, StreamKind::Fit, 3).status ==
                  IntentSubmitStatus::Accepted);
    const std::vector<std::uint8_t> baseBytes{10, 20, 30, 40};
    const std::vector<std::uint8_t> maskBytes{50, 60, 70};
    TerminalResult tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 3,
                     {makeAttachment(LeaseRole::Base, baseBytes),
                      makeAttachment(LeaseRole::Mask, maskBytes, std::string("mask-3"))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::Published);
    const std::string baseLease = tr.leases[0].leaseId;
    const std::string maskLease = tr.leases[1].leaseId;
    LeaseMetrics metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 2 && metrics.liveBytes == 7);

    // Shape errors and identity mismatches never expire a live lease.
    CAPTRAW_CHECK(coordinator.expireLease("", kSessionA, 3) ==
                  ExpireStatus::InvalidLeaseId);
    CAPTRAW_CHECK(coordinator.expireLease("  ", kSessionA, 3) ==
                  ExpireStatus::InvalidLeaseId);
    CAPTRAW_CHECK(coordinator.expireLease(baseLease, "", 3) ==
                  ExpireStatus::InvalidSessionId);
    CAPTRAW_CHECK(coordinator.expireLease(baseLease, kSessionA, 0) ==
                  ExpireStatus::InvalidGeneration);
    CAPTRAW_CHECK(coordinator.expireLease(baseLease, kSessionB, 3) ==
                  ExpireStatus::IdentityMismatch);
    CAPTRAW_CHECK(coordinator.expireLease(baseLease, kSessionA, 4) ==
                  ExpireStatus::IdentityMismatch);
    CAPTRAW_CHECK(coordinator.readLease(baseLease).status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(coordinator.metrics().liveCount == 2);
    CAPTRAW_CHECK(coordinator.metrics().expired == 0);

    // Explicit timeout hook frees the payload and leaves an Expired tombstone.
    CAPTRAW_CHECK(coordinator.expireLease(baseLease, kSessionA, 3) ==
                  ExpireStatus::Expired);
    const LeaseReadResult expiredRead = coordinator.readLease(baseLease);
    CAPTRAW_CHECK(expiredRead.status == LeaseReadStatus::Expired);
    CAPTRAW_CHECK(isFailureViewEmpty(expiredRead));
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 1 &&
                  metrics.liveBytes == maskBytes.size());
    CAPTRAW_CHECK(metrics.expired == 1 && metrics.released == 1 &&
                  metrics.acks == 0);
    CAPTRAW_CHECK(coordinator.readLease(maskLease).status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(coordinator.expireLease(baseLease, kSessionA, 3) ==
                  ExpireStatus::AlreadyExpired);
    CAPTRAW_CHECK(coordinator.expireLease("lease-unknown", kSessionA, 3) ==
                  ExpireStatus::NotFound);
    const LeaseMetrics afterExpire = coordinator.metrics();
    CAPTRAW_CHECK(afterExpire.liveCount == metrics.liveCount &&
                  afterExpire.liveBytes == metrics.liveBytes &&
                  afterExpire.expired == metrics.expired &&
                  afterExpire.released == metrics.released);

    // Late ack of an expired lease is acknowledged:false and counted stale.
    AckResult ack = coordinator.ackFrame(makeAck(baseLease, kSessionA, 3));
    CAPTRAW_CHECK(ack.status == AckStatus::Expired && !ack.acknowledged);
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.staleAck == 1 && metrics.acks == 0 &&
                  metrics.released == 1 && metrics.liveCount == 1);
    CAPTRAW_CHECK(coordinator.readLease(baseLease).status == LeaseReadStatus::Expired);

    // Expiry does not make the already-delivered generation publish again.
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 3,
                     {makeAttachment(LeaseRole::Base, bytes({1, 2}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::DuplicateTerminal);
    CAPTRAW_CHECK(coordinator.metrics().liveCount == 1);

    // The remaining role is acked normally; expired/acked IDs never revive.
    ack = coordinator.ackFrame(makeAck(maskLease, kSessionA, 3));
    CAPTRAW_CHECK(ack.status == AckStatus::Acknowledged && ack.acknowledged);
    ack = coordinator.ackFrame(makeAck(maskLease, kSessionA, 3));
    CAPTRAW_CHECK(ack.status == AckStatus::AlreadyAcknowledged && !ack.acknowledged);
    CAPTRAW_CHECK(coordinator.expireLease(maskLease, kSessionA, 3) ==
                  ExpireStatus::NotFound);
    CAPTRAW_CHECK(coordinator.expireLease(baseLease, kSessionA, 3) ==
                  ExpireStatus::AlreadyExpired);
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.peakLiveCount == 2 && metrics.peakLiveBytes == 7);
    CAPTRAW_CHECK(metrics.added == 2 && metrics.acks == 1 &&
                  metrics.expired == 1 && metrics.released == 2);
    CAPTRAW_CHECK(metrics.staleAck == 1 && metrics.doubleAck == 1 &&
                  metrics.unknownAck == 0);
    checkAccounting(metrics);
}

void testCloseSessionKeepsOtherSessionLiveLeases() {
    IntentCoordinator coordinator;
    CAPTRAW_CHECK(coordinator.openSession(kSessionA) == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(coordinator.openSession(kSessionB) == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(coordinator.openSessionCount() == 2);

    // A has fit 4 (base + mask) and detail 6 (base): 3 live leases, 9 bytes.
    // B has fit 9 (base + luminance) and detail 10 (base + mask): 4 live
    // leases, 10 bytes. Closing A must not touch B's live leases or marks.
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionA, StreamKind::Fit, 4).status ==
                  IntentSubmitStatus::Accepted);
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionA, StreamKind::Detail, 6).status ==
                  IntentSubmitStatus::Accepted);
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionB, StreamKind::Fit, 9).status ==
                  IntentSubmitStatus::Accepted);
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionB, StreamKind::Detail, 10).status ==
                  IntentSubmitStatus::Accepted);

    const std::vector<std::uint8_t> aFitBaseBytes{1, 2, 3, 4};
    const std::vector<std::uint8_t> aFitMaskBytes{5, 6};
    const std::vector<std::uint8_t> aDetailBaseBytes{7, 8, 9};
    const std::vector<std::uint8_t> bFitBaseBytes{0x11, 0x12};
    const std::vector<std::uint8_t> bFitLumBytes{0x21, 0x22, 0x23};
    const std::vector<std::uint8_t> bDetailBaseBytes{0x31, 0x32, 0x33, 0x34};
    const std::vector<std::uint8_t> bDetailMaskBytes{0x41};

    TerminalResult tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 4,
                     {makeAttachment(LeaseRole::Base, aFitBaseBytes),
                      makeAttachment(LeaseRole::Mask, aFitMaskBytes,
                                     std::string("mask-a"))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::Published && tr.leases.size() == 2);
    const std::string aFitBaseLease = tr.leases[0].leaseId;
    const std::string aFitMaskLease = tr.leases[1].leaseId;
    CAPTRAW_CHECK(aFitBaseLease == "lease-1" && aFitMaskLease == "lease-2");

    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Detail, 6,
                     {makeAttachment(LeaseRole::Base, aDetailBaseBytes)}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::Published && tr.leases.size() == 1);
    const std::string aDetailBaseLease = tr.leases[0].leaseId;
    CAPTRAW_CHECK(aDetailBaseLease == "lease-3");

    tr = coordinator.submitTerminal(
        makeTerminal(kSessionB, StreamKind::Fit, 9,
                     {makeAttachment(LeaseRole::Base, bFitBaseBytes),
                      makeAttachment(LeaseRole::Luminance, bFitLumBytes)}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::Published && tr.leases.size() == 2);
    const std::string bFitBaseLease = tr.leases[0].leaseId;
    const std::string bFitLumLease = tr.leases[1].leaseId;
    CAPTRAW_CHECK(bFitBaseLease == "lease-4" && bFitLumLease == "lease-5");

    tr = coordinator.submitTerminal(
        makeTerminal(kSessionB, StreamKind::Detail, 10,
                     {makeAttachment(LeaseRole::Base, bDetailBaseBytes),
                      makeAttachment(LeaseRole::Mask, bDetailMaskBytes,
                                     std::string("mask-b"))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::Published && tr.leases.size() == 2);
    const std::string bDetailBaseLease = tr.leases[0].leaseId;
    const std::string bDetailMaskLease = tr.leases[1].leaseId;
    CAPTRAW_CHECK(bDetailBaseLease == "lease-6" && bDetailMaskLease == "lease-7");

    LeaseMetrics metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 7 && metrics.liveBytes == 19);
    CAPTRAW_CHECK(metrics.peakLiveCount == 7 && metrics.peakLiveBytes == 19);
    CAPTRAW_CHECK(metrics.added == 7 && metrics.acks == 0 && metrics.released == 0);
    CAPTRAW_CHECK(metrics.releasedBySession == 0 &&
                  metrics.cancelledByGeneration == 0);

    // B's payloads, roles and metadata are readable before closing A.
    LeaseReadResult read = coordinator.readLease(bFitBaseLease);
    CAPTRAW_CHECK(read.status == LeaseReadStatus::Ok &&
                  read.view.sessionId == kSessionB &&
                  read.view.generation == 9 &&
                  read.view.kind == StreamKind::Fit &&
                  read.view.role == LeaseRole::Base &&
                  !read.view.maskId.has_value() &&
                  sameBytes(read.view, bFitBaseBytes));
    read = coordinator.readLease(bFitLumLease);
    CAPTRAW_CHECK(read.status == LeaseReadStatus::Ok &&
                  read.view.role == LeaseRole::Luminance &&
                  sameBytes(read.view, bFitLumBytes));
    read = coordinator.readLease(bDetailBaseLease);
    CAPTRAW_CHECK(read.status == LeaseReadStatus::Ok &&
                  read.view.sessionId == kSessionB &&
                  read.view.generation == 10 &&
                  read.view.kind == StreamKind::Detail &&
                  read.view.role == LeaseRole::Base &&
                  sameBytes(read.view, bDetailBaseBytes));
    read = coordinator.readLease(bDetailMaskLease);
    CAPTRAW_CHECK(read.status == LeaseReadStatus::Ok &&
                  read.view.role == LeaseRole::Mask &&
                  read.view.maskId.has_value() &&
                  *read.view.maskId == "mask-b" &&
                  sameBytes(read.view, bDetailMaskBytes));

    // closeSession(A) reclaims every A lease (all kinds) and removes A's two
    // watermarks; B's leases, marks and payload bytes remain untouched.
    const SessionCloseResult closed =
        coordinator.closeSession(kSessionA, SessionCloseReason::Disconnected);
    CAPTRAW_CHECK(closed.closed);
    CAPTRAW_CHECK(closed.releasedLeases == 3);
    CAPTRAW_CHECK(closed.removedWatermarks == 2);
    CAPTRAW_CHECK(!coordinator.isSessionOpen(kSessionA));
    CAPTRAW_CHECK(coordinator.isSessionOpen(kSessionB));
    CAPTRAW_CHECK(coordinator.openSessionCount() == 1);
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSessionA, StreamKind::Fit, 4));
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSessionA, StreamKind::Detail, 6));
    CAPTRAW_CHECK(coordinator.shouldPublish(kSessionB, StreamKind::Fit, 9));
    CAPTRAW_CHECK(coordinator.shouldPublish(kSessionB, StreamKind::Detail, 10));
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 4 && metrics.liveBytes == 10);
    CAPTRAW_CHECK(metrics.peakLiveCount == 7 && metrics.peakLiveBytes == 19);
    CAPTRAW_CHECK(metrics.added == 7 && metrics.acks == 0 && metrics.released == 3);
    CAPTRAW_CHECK(metrics.releasedBySession == 3 &&
                  metrics.cancelledByGeneration == 0);
    checkAccounting(metrics);

    for (const std::string& leaseId :
         {aFitBaseLease, aFitMaskLease, aDetailBaseLease}) {
        const LeaseReadResult aRead = coordinator.readLease(leaseId);
        CAPTRAW_CHECK(aRead.status == LeaseReadStatus::NotFound);
        CAPTRAW_CHECK(isFailureViewEmpty(aRead));
    }
    read = coordinator.readLease(bFitBaseLease);
    CAPTRAW_CHECK(read.status == LeaseReadStatus::Ok &&
                  sameBytes(read.view, bFitBaseBytes));
    read = coordinator.readLease(bDetailMaskLease);
    CAPTRAW_CHECK(read.status == LeaseReadStatus::Ok &&
                  read.view.maskId.has_value() &&
                  *read.view.maskId == "mask-b" &&
                  sameBytes(read.view, bDetailMaskBytes));

    // A's late ack is stale (released tombstone) and must not release or
    // alter B's live lease with a matching kind/generation shape.
    AckResult lateA = coordinator.ackFrame(makeAck(aFitBaseLease, kSessionA, 4));
    CAPTRAW_CHECK(lateA.status == AckStatus::Released && !lateA.acknowledged);
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 4 && metrics.liveBytes == 10);
    CAPTRAW_CHECK(metrics.acks == 0 && metrics.released == 3);
    CAPTRAW_CHECK(metrics.staleAck == 1 && metrics.doubleAck == 0 &&
                  metrics.unknownAck == 0);
    read = coordinator.readLease(bFitBaseLease);
    CAPTRAW_CHECK(read.status == LeaseReadStatus::Ok &&
                  sameBytes(read.view, bFitBaseBytes));

    // B's four leases are each acknowledged with B's session/generation and
    // release exactly their own bytes.
    const std::vector<FrameAck> bAcks{
        makeAck(bFitBaseLease, kSessionB, 9),
        makeAck(bFitLumLease, kSessionB, 9),
        makeAck(bDetailBaseLease, kSessionB, 10),
        makeAck(bDetailMaskLease, kSessionB, 10),
    };
    const std::size_t expectedLiveBytes[] = {8, 5, 1, 0};
    std::size_t acked = 0;
    for (const FrameAck& bAck : bAcks) {
        const AckResult result = coordinator.ackFrame(bAck);
        CAPTRAW_CHECK(result.status == AckStatus::Acknowledged && result.acknowledged);
        CAPTRAW_CHECK(coordinator.readLease(bAck.leaseId).status ==
                      LeaseReadStatus::NotFound);
        ++acked;
        metrics = coordinator.metrics();
        CAPTRAW_CHECK(metrics.liveCount == 4 - acked);
        CAPTRAW_CHECK(metrics.liveBytes == expectedLiveBytes[acked - 1]);
        CAPTRAW_CHECK(metrics.acks == acked);
        CAPTRAW_CHECK(metrics.released == 3 + acked);
        CAPTRAW_CHECK(metrics.releasedBySession == 3);
        CAPTRAW_CHECK(metrics.peakLiveCount == 7 && metrics.peakLiveBytes == 19);
    }
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.added == 7 && metrics.acks == 4 && metrics.released == 7);
    CAPTRAW_CHECK(metrics.releasedBySession == 3 && metrics.staleAck == 1 &&
                  metrics.doubleAck == 0 && metrics.unknownAck == 0 &&
                  metrics.expired == 0);
    checkAccounting(metrics);

    // Even after B has been fully acked, a second late A ack stays stale and
    // does not change B's released state or double-release anything.
    const AckResult lateAgain =
        coordinator.ackFrame(makeAck(aFitMaskLease, kSessionA, 4));
    CAPTRAW_CHECK(lateAgain.status == AckStatus::Released &&
                  !lateAgain.acknowledged);
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.acks == 4 && metrics.released == 7 &&
                  metrics.releasedBySession == 3);
    CAPTRAW_CHECK(metrics.staleAck == 2 && metrics.doubleAck == 0 &&
                  metrics.unknownAck == 0);
    checkAccounting(metrics);
}

void testTombstoneIdentityClassificationBoundary() {
    IntentCoordinator coordinator;
    CAPTRAW_CHECK(coordinator.openSession(kSessionA) == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(coordinator.openSession(kSessionB) == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionA, StreamKind::Fit, 5).status ==
                  IntentSubmitStatus::Accepted);

    const std::vector<std::uint8_t> baseBytes{1, 2, 3};
    const std::vector<std::uint8_t> maskBytes{4, 5};
    const std::vector<std::uint8_t> lumBytes{6, 7, 8, 9};
    TerminalResult tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 5,
                     {makeAttachment(LeaseRole::Base, baseBytes),
                      makeAttachment(LeaseRole::Mask, maskBytes,
                                     std::string("mask-5")),
                      makeAttachment(LeaseRole::Luminance, lumBytes)}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::Published && tr.leases.size() == 3);
    const std::string baseLease = tr.leases[0].leaseId;
    const std::string maskLease = tr.leases[1].leaseId;
    const std::string lumLease = tr.leases[2].leaseId;
    CAPTRAW_CHECK(baseLease == "lease-1" && maskLease == "lease-2" &&
                  lumLease == "lease-3");
    const LeaseMetrics baseline = coordinator.metrics();
    CAPTRAW_CHECK(baseline.liveCount == 3 && baseline.liveBytes == 9);
    CAPTRAW_CHECK(baseline.peakLiveCount == 3 && baseline.peakLiveBytes == 9);
    CAPTRAW_CHECK(baseline.added == 3);

    // A live lease with the wrong session or wrong generation is an explicit
    // IdentityMismatch for both ack and expire: the lease stays live with its
    // payload and every metric is unchanged.
    AckResult ack = coordinator.ackFrame(makeAck(baseLease, kSessionB, 5));
    CAPTRAW_CHECK(ack.status == AckStatus::IdentityMismatch && !ack.acknowledged);
    ack = coordinator.ackFrame(makeAck(baseLease, kSessionA, 4));
    CAPTRAW_CHECK(ack.status == AckStatus::IdentityMismatch && !ack.acknowledged);
    ack = coordinator.ackFrame(makeAck(baseLease, kSessionA, 6));
    CAPTRAW_CHECK(ack.status == AckStatus::IdentityMismatch && !ack.acknowledged);
    CAPTRAW_CHECK(coordinator.expireLease(baseLease, kSessionB, 5) ==
                  ExpireStatus::IdentityMismatch);
    CAPTRAW_CHECK(coordinator.expireLease(baseLease, kSessionA, 4) ==
                  ExpireStatus::IdentityMismatch);
    CAPTRAW_CHECK(coordinator.expireLease(baseLease, kSessionA, 6) ==
                  ExpireStatus::IdentityMismatch);
    CAPTRAW_CHECK(sameMetrics(coordinator.metrics(), baseline));
    LeaseReadResult read = coordinator.readLease(baseLease);
    CAPTRAW_CHECK(read.status == LeaseReadStatus::Ok &&
                  sameBytes(read.view, baseBytes));

    // Ack the base lease; its tombstone no longer exposes the original
    // session/generation (LeaseTable::read returns NotFound). Wrong-identity
    // acks therefore keep the documented AlreadyAcknowledged classification,
    // return acknowledged:false and never release another lease or payload.
    ack = coordinator.ackFrame(makeAck(baseLease, kSessionA, 5));
    CAPTRAW_CHECK(ack.status == AckStatus::Acknowledged && ack.acknowledged);
    const LeaseReadResult baseAfterAck = coordinator.readLease(baseLease);
    CAPTRAW_CHECK(baseAfterAck.status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(isFailureViewEmpty(baseAfterAck));
    LeaseMetrics metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 2 && metrics.liveBytes == 6);
    CAPTRAW_CHECK(metrics.acks == 1 && metrics.released == 1 &&
                  metrics.doubleAck == 0 && metrics.staleAck == 0 &&
                  metrics.expired == 0);
    const LeaseMetrics afterBaseAck = metrics;

    ack = coordinator.ackFrame(makeAck(baseLease, kSessionB, 999));
    CAPTRAW_CHECK(ack.status == AckStatus::AlreadyAcknowledged &&
                  !ack.acknowledged);
    ack = coordinator.ackFrame(makeAck(baseLease, kSessionA, 999));
    CAPTRAW_CHECK(ack.status == AckStatus::AlreadyAcknowledged &&
                  !ack.acknowledged);
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == afterBaseAck.liveCount &&
                  metrics.liveBytes == afterBaseAck.liveBytes);
    CAPTRAW_CHECK(metrics.acks == afterBaseAck.acks &&
                  metrics.released == afterBaseAck.released &&
                  metrics.expired == afterBaseAck.expired);
    CAPTRAW_CHECK(metrics.doubleAck == afterBaseAck.doubleAck + 2);
    CAPTRAW_CHECK(metrics.staleAck == afterBaseAck.staleAck &&
                  metrics.unknownAck == afterBaseAck.unknownAck);
    // expireLease on an acked tombstone reports NotFound (read precedes any
    // identity check) and changes no state or metrics.
    CAPTRAW_CHECK(coordinator.expireLease(baseLease, kSessionB, 999) ==
                  ExpireStatus::NotFound);
    CAPTRAW_CHECK(coordinator.expireLease(baseLease, kSessionA, 5) ==
                  ExpireStatus::NotFound);
    const LeaseMetrics afterAckedTombstoneProbes = coordinator.metrics();
    CAPTRAW_CHECK(sameMetrics(afterAckedTombstoneProbes, metrics));
    read = coordinator.readLease(maskLease);
    CAPTRAW_CHECK(read.status == LeaseReadStatus::Ok &&
                  sameBytes(read.view, maskBytes));
    read = coordinator.readLease(lumLease);
    CAPTRAW_CHECK(read.status == LeaseReadStatus::Ok &&
                  sameBytes(read.view, lumBytes));

    // Expire the mask lease correctly; its Expired tombstone also hides the
    // original identity. Wrong-identity acks classify as Expired (staleAck)
    // and wrong-identity expire calls classify as AlreadyExpired.
    CAPTRAW_CHECK(coordinator.expireLease(maskLease, kSessionA, 5) ==
                  ExpireStatus::Expired);
    const LeaseReadResult maskAfterExpire = coordinator.readLease(maskLease);
    CAPTRAW_CHECK(maskAfterExpire.status == LeaseReadStatus::Expired);
    CAPTRAW_CHECK(isFailureViewEmpty(maskAfterExpire));
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 1 && metrics.liveBytes == 4);
    CAPTRAW_CHECK(metrics.expired == 1 && metrics.released == 2 &&
                  metrics.acks == 1 && metrics.doubleAck == 2 &&
                  metrics.staleAck == 0 && metrics.unknownAck == 0);
    const LeaseMetrics afterMaskExpire = metrics;

    ack = coordinator.ackFrame(makeAck(maskLease, kSessionB, 5));
    CAPTRAW_CHECK(ack.status == AckStatus::Expired && !ack.acknowledged);
    ack = coordinator.ackFrame(makeAck(maskLease, kSessionA, 999));
    CAPTRAW_CHECK(ack.status == AckStatus::Expired && !ack.acknowledged);
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == afterMaskExpire.liveCount &&
                  metrics.liveBytes == afterMaskExpire.liveBytes);
    CAPTRAW_CHECK(metrics.expired == afterMaskExpire.expired &&
                  metrics.released == afterMaskExpire.released &&
                  metrics.acks == afterMaskExpire.acks &&
                  metrics.doubleAck == afterMaskExpire.doubleAck);
    CAPTRAW_CHECK(metrics.staleAck == afterMaskExpire.staleAck + 2);
    CAPTRAW_CHECK(metrics.unknownAck == afterMaskExpire.unknownAck);
    CAPTRAW_CHECK(coordinator.expireLease(maskLease, kSessionB, 999) ==
                  ExpireStatus::AlreadyExpired);
    CAPTRAW_CHECK(coordinator.expireLease(maskLease, kSessionA, 5) ==
                  ExpireStatus::AlreadyExpired);
    CAPTRAW_CHECK(sameMetrics(coordinator.metrics(), metrics));
    read = coordinator.readLease(lumLease);
    CAPTRAW_CHECK(read.status == LeaseReadStatus::Ok &&
                  sameBytes(read.view, lumBytes));

    // The remaining live lease still rejects wrong-identity ack/expire and
    // keeps its payload until its own valid ack/cancel.
    const LeaseMetrics beforeLiveLumProbes = coordinator.metrics();
    ack = coordinator.ackFrame(makeAck(lumLease, kSessionB, 5));
    CAPTRAW_CHECK(ack.status == AckStatus::IdentityMismatch && !ack.acknowledged);
    ack = coordinator.ackFrame(makeAck(lumLease, kSessionA, 4));
    CAPTRAW_CHECK(ack.status == AckStatus::IdentityMismatch && !ack.acknowledged);
    CAPTRAW_CHECK(coordinator.expireLease(lumLease, kSessionB, 5) ==
                  ExpireStatus::IdentityMismatch);
    CAPTRAW_CHECK(coordinator.expireLease(lumLease, kSessionA, 999) ==
                  ExpireStatus::IdentityMismatch);
    CAPTRAW_CHECK(sameMetrics(coordinator.metrics(), beforeLiveLumProbes));
    read = coordinator.readLease(lumLease);
    CAPTRAW_CHECK(read.status == LeaseReadStatus::Ok &&
                  sameBytes(read.view, lumBytes));

    // Replacing fit 5 with fit 6 turns the live luminance lease into a
    // Released tombstone. Wrong-identity acks still classify as Released and
    // wrong-identity expire is NotFound, without changing live state.
    const IntentSubmitResult supersede =
        coordinator.submitIntent(kSessionA, StreamKind::Fit, 6);
    CAPTRAW_CHECK(supersede.status == IntentSubmitStatus::Accepted);
    CAPTRAW_CHECK(supersede.previousWatermark.has_value() &&
                  *supersede.previousWatermark == 5);
    CAPTRAW_CHECK(supersede.cancelledLeases == 1);
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.cancelledByGeneration == 1 && metrics.released == 3);
    CAPTRAW_CHECK(metrics.peakLiveCount == 3 && metrics.peakLiveBytes == 9 &&
                  metrics.added == 3);
    CAPTRAW_CHECK(metrics.acks == 1 && metrics.expired == 1 &&
                  metrics.doubleAck == 2 && metrics.staleAck == 2 &&
                  metrics.unknownAck == 0);
    CAPTRAW_CHECK(coordinator.readLease(lumLease).status == LeaseReadStatus::NotFound);
    const LeaseMetrics afterCancel = metrics;

    ack = coordinator.ackFrame(makeAck(lumLease, kSessionB, 999));
    CAPTRAW_CHECK(ack.status == AckStatus::Released && !ack.acknowledged);
    ack = coordinator.ackFrame(makeAck(lumLease, kSessionA, 6));
    CAPTRAW_CHECK(ack.status == AckStatus::Released && !ack.acknowledged);
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.acks == afterCancel.acks &&
                  metrics.expired == afterCancel.expired &&
                  metrics.released == afterCancel.released &&
                  metrics.releasedBySession == afterCancel.releasedBySession &&
                  metrics.cancelledByGeneration == afterCancel.cancelledByGeneration);
    CAPTRAW_CHECK(metrics.staleAck == afterCancel.staleAck + 2);
    CAPTRAW_CHECK(metrics.doubleAck == afterCancel.doubleAck &&
                  metrics.unknownAck == afterCancel.unknownAck);
    CAPTRAW_CHECK(coordinator.expireLease(lumLease, kSessionB, 999) ==
                  ExpireStatus::NotFound);
    CAPTRAW_CHECK(coordinator.expireLease(lumLease, kSessionA, 5) ==
                  ExpireStatus::NotFound);
    CAPTRAW_CHECK(sameMetrics(coordinator.metrics(), metrics));
    checkAccounting(metrics);
}

void testReopenSameSessionEpochBoundaryPublishesLateTerminal() {
    // DOCUMENTED EPOCH BOUNDARY (must be revisited if session epochs are added):
    // docs/PROTOCOL-V2.md "cross-session isolation" requires a fresh sessionId (or both
    // sides resetting both stream watermarks) after a session rebuild, because
    // the wire shape has no session epoch. docs/INTENT-COORDINATOR-REVIEW.md
    // section 4 records the same boundary. This test intentionally pins the
    // current behavior: after closing and reopening the SAME sessionId and
    // accepting the SAME (Fit, 5), a terminal for (Fit, 5) -- including a late
    // terminal that was produced by the old lifetime -- is indistinguishable
    // and is Published as a fresh lease. If epoch tracking is introduced,
    // update this test to expect rejection of the old-lifetime frame instead.
    IntentCoordinator coordinator;
    CAPTRAW_CHECK(coordinator.openSession(kSessionA) == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionA, StreamKind::Fit, 5).status ==
                  IntentSubmitStatus::Accepted);

    const std::vector<std::uint8_t> oldBytes{1, 2, 3};
    TerminalResult tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 5,
                     {makeAttachment(LeaseRole::Base, oldBytes)}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::Published && tr.leases.size() == 1);
    const std::string oldLease = tr.leases[0].leaseId;
    CAPTRAW_CHECK(oldLease == "lease-1");
    LeaseMetrics metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 1 && metrics.liveBytes == 3);
    CAPTRAW_CHECK(metrics.peakLiveCount == 1 && metrics.peakLiveBytes == 3 &&
                  metrics.added == 1);

    // Close the first lifetime: the lease becomes a Released tombstone, both
    // stream watermarks and terminal-delivered state are dropped.
    const SessionCloseResult closed =
        coordinator.closeSession(kSessionA, SessionCloseReason::Disconnected);
    CAPTRAW_CHECK(closed.closed && closed.releasedLeases == 1 &&
                  closed.removedWatermarks == 1);
    CAPTRAW_CHECK(!coordinator.isSessionOpen(kSessionA));
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSessionA, StreamKind::Fit, 5));
    CAPTRAW_CHECK(coordinator.readLease(oldLease).status == LeaseReadStatus::NotFound);
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.peakLiveCount == 1 && metrics.peakLiveBytes == 3);
    CAPTRAW_CHECK(metrics.releasedBySession == 1 && metrics.released == 1 &&
                  metrics.acks == 0 && metrics.staleAck == 0);

    // Reopen the same id and accept the exact same (Fit, 5) again. Without an
    // epoch this is a fresh first candidate and does not remember the prior
    // lifetime's watermark or terminal delivery.
    CAPTRAW_CHECK(coordinator.openSession(kSessionA) == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(coordinator.isSessionOpen(kSessionA));
    CAPTRAW_CHECK(coordinator.openSessionCount() == 1);
    IntentSubmitResult accepted =
        coordinator.submitIntent(kSessionA, StreamKind::Fit, 5);
    CAPTRAW_CHECK(accepted.status == IntentSubmitStatus::Accepted);
    CAPTRAW_CHECK(!accepted.previousWatermark.has_value());
    CAPTRAW_CHECK(accepted.resultingWatermark.has_value() &&
                  *accepted.resultingWatermark == 5);
    CAPTRAW_CHECK(accepted.cancelledLeases == 0);
    CAPTRAW_CHECK(coordinator.shouldPublish(kSessionA, StreamKind::Fit, 5));
    CAPTRAW_CHECK(coordinator.readLease(oldLease).status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(sameMetrics(coordinator.metrics(), metrics));

    // The old lifetime's lease ack stays Released and does not affect any
    // future lease under the reused id/generation.
    AckResult ack = coordinator.ackFrame(makeAck(oldLease, kSessionA, 5));
    CAPTRAW_CHECK(ack.status == AckStatus::Released && !ack.acknowledged);
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.staleAck == 1 && metrics.releasedBySession == 1 &&
                  metrics.released == 1 && metrics.acks == 0);

    // Late old-lifetime terminal for the reused (Fit, 5): current semantics
    // accept it as the new lifetime's terminal and publish a brand-new lease.
    const std::vector<std::uint8_t> newBytes{0x7A, 0x7B, 0x7C, 0x7D};
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 5,
                     {makeAttachment(LeaseRole::Base, newBytes)}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::Published);
    CAPTRAW_CHECK(tr.leases.size() == 1);
    CAPTRAW_CHECK(tr.leases[0].leaseId == "lease-2");
    const std::string newLease = tr.leases[0].leaseId;
    LeaseReadResult read = coordinator.readLease(newLease);
    CAPTRAW_CHECK(read.status == LeaseReadStatus::Ok &&
                  read.view.sessionId == kSessionA &&
                  read.view.generation == 5 &&
                  read.view.kind == StreamKind::Fit &&
                  read.view.role == LeaseRole::Base &&
                  sameBytes(read.view, newBytes));
    CAPTRAW_CHECK(coordinator.readLease(oldLease).status == LeaseReadStatus::NotFound);
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 1 && metrics.liveBytes == 4);
    CAPTRAW_CHECK(metrics.peakLiveCount == 1 && metrics.peakLiveBytes == 4);
    CAPTRAW_CHECK(metrics.added == 2 && metrics.acks == 0 &&
                  metrics.releasedBySession == 1 && metrics.released == 1);
    CAPTRAW_CHECK(metrics.staleAck == 1 && metrics.doubleAck == 0 &&
                  metrics.unknownAck == 0 && metrics.expired == 0);
    checkAccounting(metrics);

    // A repeated old-lifetime ack remains Released and leaves the new live
    // lease readable with its bytes and counters intact.
    ack = coordinator.ackFrame(makeAck(oldLease, kSessionA, 5));
    CAPTRAW_CHECK(ack.status == AckStatus::Released && !ack.acknowledged);
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 1 && metrics.liveBytes == 4);
    CAPTRAW_CHECK(metrics.staleAck == 2 && metrics.releasedBySession == 1 &&
                  metrics.released == 1 && metrics.acks == 0 &&
                  metrics.added == 2);
    read = coordinator.readLease(newLease);
    CAPTRAW_CHECK(read.status == LeaseReadStatus::Ok &&
                  sameBytes(read.view, newBytes));

    // The same generation is already terminal-delivered in this new lifetime,
    // so a duplicate terminal is still rejected and consumes no lease ID.
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, 5,
                     {makeAttachment(LeaseRole::Base, bytes({1, 2}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::DuplicateTerminal);
    CAPTRAW_CHECK(tr.leases.empty());
    CAPTRAW_CHECK(sameMetrics(coordinator.metrics(), metrics));

    // Valid ack for the newly published lease releases its four bytes; the
    // peak remains the 4 bytes reached by the new lease, not 3 + 4.
    ack = coordinator.ackFrame(makeAck(newLease, kSessionA, 5));
    CAPTRAW_CHECK(ack.status == AckStatus::Acknowledged && ack.acknowledged);
    CAPTRAW_CHECK(coordinator.readLease(newLease).status == LeaseReadStatus::NotFound);
    metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.peakLiveCount == 1 && metrics.peakLiveBytes == 4);
    CAPTRAW_CHECK(metrics.added == 2 && metrics.acks == 1 &&
                  metrics.releasedBySession == 1 && metrics.released == 2);
    CAPTRAW_CHECK(metrics.staleAck == 2 && metrics.doubleAck == 0 &&
                  metrics.unknownAck == 0 && metrics.expired == 0 &&
                  metrics.cancelledByGeneration == 0 && metrics.cleared == 0);
    checkAccounting(metrics);
}

void testGenerationBoundariesAndCrossSessionIsolation() {
    IntentCoordinator coordinator;
    CAPTRAW_CHECK(coordinator.openSession(kSessionA) == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(coordinator.openSession(kSessionB) == SessionOpenStatus::Opened);

    // Invalid intent inputs never create watermarks; validation order is
    // sessionId -> kind -> generation -> open session.
    CAPTRAW_CHECK(coordinator.submitIntent("", static_cast<StreamKind>(9), 0).status ==
                  IntentSubmitStatus::InvalidSessionId);
    CAPTRAW_CHECK(coordinator.submitIntent(" \t", StreamKind::Fit, 1).status ==
                  IntentSubmitStatus::InvalidSessionId);
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionA, static_cast<StreamKind>(9), 0).status ==
                  IntentSubmitStatus::InvalidKind);
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionA, StreamKind::Fit, 0).status ==
                  IntentSubmitStatus::InvalidGeneration);
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionA, StreamKind::Fit, -1).status ==
                  IntentSubmitStatus::InvalidGeneration);
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionA, StreamKind::Fit,
                                           kMaxGeneration + 1).status ==
                  IntentSubmitStatus::InvalidGeneration);
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionA, StreamKind::Fit,
                                           std::numeric_limits<std::int64_t>::min()).status ==
                  IntentSubmitStatus::InvalidGeneration);
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionA, StreamKind::Fit,
                                           std::numeric_limits<std::int64_t>::max()).status ==
                  IntentSubmitStatus::InvalidGeneration);
    std::int64_t out = -7;
    CAPTRAW_CHECK(!coordinator.watermark(kSessionA, StreamKind::Fit, out) && out == -7);

    // Unknown session (no open) is rejected without changing anything.
    const std::string kClosed = "session-never-opened";
    CAPTRAW_CHECK(coordinator.submitIntent(kClosed, StreamKind::Fit, 1).status ==
                  IntentSubmitStatus::SessionNotOpen);
    CAPTRAW_CHECK(coordinator.submitIntent("", static_cast<StreamKind>(9), -3).status ==
                  IntentSubmitStatus::InvalidSessionId);

    // Maximum valid generation is accepted once per stream; equal is stale,
    // overflowing/invalid ids are rejected, and older terminals are stale.
    IntentSubmitResult r =
        coordinator.submitIntent(kSessionA, StreamKind::Fit, kMaxGeneration);
    CAPTRAW_CHECK(r.status == IntentSubmitStatus::Accepted);
    CAPTRAW_CHECK(r.resultingWatermark.has_value() &&
                  *r.resultingWatermark == kMaxGeneration);
    r = coordinator.submitIntent(kSessionA, StreamKind::Fit, kMaxGeneration);
    CAPTRAW_CHECK(r.status == IntentSubmitStatus::Stale);
    r = coordinator.submitIntent(kSessionA, StreamKind::Fit, kMaxGeneration + 1);
    CAPTRAW_CHECK(r.status == IntentSubmitStatus::InvalidGeneration);
    CAPTRAW_CHECK(r.resultingWatermark == std::nullopt);
    CAPTRAW_CHECK(coordinator.shouldPublish(kSessionA, StreamKind::Fit, kMaxGeneration));
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSessionA, StreamKind::Fit, kMaxGeneration + 1));
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSessionA, StreamKind::Detail, kMaxGeneration));
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSessionB, StreamKind::Fit, kMaxGeneration));

    TerminalResult tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, kMaxGeneration - 1,
                     {makeAttachment(LeaseRole::Base, bytes({1}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::StaleGeneration);
    CAPTRAW_CHECK(tr.leases.empty());
    CAPTRAW_CHECK(coordinator.metrics().added == 0);

    // Session B accepts the same numeric generation independently.
    CAPTRAW_CHECK(coordinator.submitIntent(kSessionB, StreamKind::Fit, kMaxGeneration).status ==
                  IntentSubmitStatus::Accepted);
    CAPTRAW_CHECK(coordinator.shouldPublish(kSessionA, StreamKind::Fit, kMaxGeneration));
    CAPTRAW_CHECK(coordinator.shouldPublish(kSessionB, StreamKind::Fit, kMaxGeneration));
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionA, StreamKind::Fit, kMaxGeneration,
                     {makeAttachment(LeaseRole::Base, bytes({1, 2}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::Published);
    const std::string leaseA = tr.leases[0].leaseId;
    tr = coordinator.submitTerminal(
        makeTerminal(kSessionB, StreamKind::Fit, kMaxGeneration,
                     {makeAttachment(LeaseRole::Base, bytes({3, 4, 5}))}));
    CAPTRAW_CHECK(tr.status == TerminalStatus::Published);
    const std::string leaseB = tr.leases[0].leaseId;
    CAPTRAW_CHECK(leaseA != leaseB);
    CAPTRAW_CHECK(coordinator.metrics().liveCount == 2 &&
                  coordinator.metrics().liveBytes == 5);

    // Cross-session acks do not release either session's lease.
    CAPTRAW_CHECK(coordinator.ackFrame(makeAck(leaseA, kSessionB, kMaxGeneration)).status ==
                  AckStatus::IdentityMismatch);
    CAPTRAW_CHECK(coordinator.ackFrame(makeAck(leaseB, kSessionA, kMaxGeneration)).status ==
                  AckStatus::IdentityMismatch);
    CAPTRAW_CHECK(coordinator.metrics().liveCount == 2 &&
                  coordinator.metrics().liveBytes == 5);
    CAPTRAW_CHECK(coordinator.ackFrame(makeAck(leaseA, kSessionA, kMaxGeneration)).acknowledged);
    CAPTRAW_CHECK(coordinator.ackFrame(makeAck(leaseB, kSessionB, kMaxGeneration)).acknowledged);

    // Closing one session does not release the other (already acked here, so
    // verify watermark isolation after closing B).
    CAPTRAW_CHECK(coordinator.closeSession(kSessionB).removedWatermarks == 1);
    CAPTRAW_CHECK(!coordinator.shouldPublish(kSessionB, StreamKind::Fit, kMaxGeneration));
    CAPTRAW_CHECK(coordinator.shouldPublish(kSessionA, StreamKind::Fit, kMaxGeneration));

    const LeaseMetrics metrics = coordinator.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.peakLiveCount == 2 && metrics.peakLiveBytes == 5);
    CAPTRAW_CHECK(metrics.added == 2 && metrics.acks == 2 && metrics.released == 2);
    checkAccounting(metrics);
}

}  // namespace

int main() {
    testOpenCloseValidationAndReopen();
    testFitAndDetailAdvanceIndependently();
    testLateDetailTerminalDoesNotBlockFitPublish();
    testMultiAttachmentTerminalReadAndAck();
    testTerminalValidationAndDuplicate();
    testNewIntentSupersedesOldLeasesAndTerminal();
    testSessionCloseReopenAndLateArrivals();
    testExpireLeaseLifecycle();
    testCloseSessionKeepsOtherSessionLiveLeases();
    testTombstoneIdentityClassificationBoundary();
    testReopenSameSessionEpochBoundaryPublishesLateTerminal();
    testGenerationBoundariesAndCrossSessionIsolation();
    return captraw::protocol::test::summary("captraw_protocol_intent_coordinator");
}
