// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/protocol/lease_table.hpp"

#include "test_support.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using captraw::protocol::kMaxGeneration;
using captraw::protocol::LeaseAddStatus;
using captraw::protocol::LeaseBatchAddResult;
using captraw::protocol::LeaseMetrics;
using captraw::protocol::LeaseReadResult;
using captraw::protocol::LeaseReadStatus;
using captraw::protocol::LeaseRole;
using captraw::protocol::LeaseSpec;
using captraw::protocol::LeaseTable;
using captraw::protocol::LeaseView;
using captraw::protocol::StreamKind;

namespace {

const std::string kSessionA = "session-scan-1";
const std::string kSessionB = "session-scan-2";

LeaseSpec makeSpec(const std::string& sessionId,
                   std::int64_t generation,
                   StreamKind kind,
                   LeaseRole role,
                   std::vector<std::uint8_t> payload,
                   std::optional<std::string> maskId = std::nullopt) {
    LeaseSpec spec;
    spec.sessionId = sessionId;
    spec.generation = generation;
    spec.kind = kind;
    spec.role = role;
    spec.maskId = std::move(maskId);
    spec.payload = std::move(payload);
    return spec;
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

void testAddReadAndUniqueIds() {
    LeaseTable table;
    LeaseMetrics metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.added == 0 && metrics.released == 0);
    CAPTRAW_CHECK(table.read("lease-1").status == LeaseReadStatus::NotFound);

    const std::vector<std::uint8_t> p1{1, 2, 3, 4};
    const std::vector<std::uint8_t> p2{0x00, 0xFF, 0x7F, 0x80, 0x55};
    const std::vector<std::uint8_t> p3(1024, 0xAB);

    const auto r1 = table.add(makeSpec(kSessionA, 9, StreamKind::Fit, LeaseRole::Base, p1));
    const auto r2 = table.add(
        makeSpec(kSessionA, 9, StreamKind::Fit, LeaseRole::Luminance, p2));
    const auto r3 = table.add(
        makeSpec(kSessionB, 1, StreamKind::Detail, LeaseRole::Linear, p3));
    CAPTRAW_CHECK(r1.status == LeaseAddStatus::Ok);
    CAPTRAW_CHECK(r2.status == LeaseAddStatus::Ok);
    CAPTRAW_CHECK(r3.status == LeaseAddStatus::Ok);
    // Unique, opaque, monotonically allocated IDs; never based on metadata.
    CAPTRAW_CHECK(r1.leaseId == "lease-1");
    CAPTRAW_CHECK(r2.leaseId == "lease-2");
    CAPTRAW_CHECK(r3.leaseId == "lease-3");
    CAPTRAW_CHECK(r1.leaseId != r2.leaseId && r1.leaseId != r3.leaseId &&
                  r2.leaseId != r3.leaseId);
    CAPTRAW_CHECK(r1.bytes == 4);
    CAPTRAW_CHECK(r2.bytes == 5);
    CAPTRAW_CHECK(r3.bytes == 1024);

    metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 3);
    CAPTRAW_CHECK(metrics.liveBytes == 1033);
    CAPTRAW_CHECK(metrics.peakLiveCount == 3);
    CAPTRAW_CHECK(metrics.peakLiveBytes == 1033);
    CAPTRAW_CHECK(metrics.added == 3);
    CAPTRAW_CHECK(metrics.acks == 0 && metrics.released == 0);
    CAPTRAW_CHECK(metrics.doubleAck == 0 && metrics.unknownAck == 0 &&
                  metrics.staleAck == 0);
    checkAccounting(metrics);

    const LeaseReadResult v1 = table.read(r1.leaseId);
    CAPTRAW_CHECK(v1.status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(v1.view.leaseId == r1.leaseId);
    CAPTRAW_CHECK(v1.view.sessionId == kSessionA);
    CAPTRAW_CHECK(v1.view.generation == 9);
    CAPTRAW_CHECK(v1.view.kind == StreamKind::Fit);
    CAPTRAW_CHECK(v1.view.role == LeaseRole::Base);
    CAPTRAW_CHECK(!v1.view.maskId.has_value());
    CAPTRAW_CHECK(v1.view.bytes == 4);
    CAPTRAW_CHECK(sameBytes(v1.view, p1));

    const LeaseReadResult v2 = table.read(r2.leaseId);
    CAPTRAW_CHECK(v2.status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(v2.view.role == LeaseRole::Luminance);
    CAPTRAW_CHECK(sameBytes(v2.view, p2));

    const LeaseReadResult v3 = table.read(r3.leaseId);
    CAPTRAW_CHECK(v3.status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(v3.view.sessionId == kSessionB);
    CAPTRAW_CHECK(v3.view.generation == 1);
    CAPTRAW_CHECK(v3.view.kind == StreamKind::Detail);
    CAPTRAW_CHECK(v3.view.role == LeaseRole::Linear);
    CAPTRAW_CHECK(sameBytes(v3.view, p3));

    // Unknown lookup is an explicit, empty failure.
    const LeaseReadResult missing = table.read("lease-999");
    CAPTRAW_CHECK(missing.status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(isFailureViewEmpty(missing));
}

void testRolesShareOneGeneration() {
    LeaseTable table;
    const std::string session = "session-7f3a";
    const std::vector<std::uint8_t> base{10, 20, 30, 40};
    const std::vector<std::uint8_t> mask{1, 2, 3, 4, 5, 6, 7, 8};
    const std::vector<std::uint8_t> luminance(12, 7);
    const std::vector<std::uint8_t> linear(16, 9);

    const auto b = table.add(makeSpec(session, 42, StreamKind::Detail, LeaseRole::Base, base));
    const auto m = table.add(makeSpec(session, 42, StreamKind::Detail, LeaseRole::Mask, mask,
                                      std::string("mask-17")));
    const auto l = table.add(
        makeSpec(session, 42, StreamKind::Detail, LeaseRole::Luminance, luminance));
    const auto g = table.add(
        makeSpec(session, 42, StreamKind::Detail, LeaseRole::Linear, linear));
    CAPTRAW_CHECK(b.status == LeaseAddStatus::Ok);
    CAPTRAW_CHECK(m.status == LeaseAddStatus::Ok);
    CAPTRAW_CHECK(l.status == LeaseAddStatus::Ok);
    CAPTRAW_CHECK(g.status == LeaseAddStatus::Ok);
    CAPTRAW_CHECK(b.leaseId != m.leaseId && m.leaseId != l.leaseId && l.leaseId != g.leaseId);

    LeaseMetrics metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 4);
    CAPTRAW_CHECK(metrics.liveBytes == 40);
    CAPTRAW_CHECK(metrics.peakLiveCount == 4);
    CAPTRAW_CHECK(metrics.peakLiveBytes == 40);
    checkAccounting(metrics);

    const LeaseReadResult rb = table.read(b.leaseId);
    CAPTRAW_CHECK(rb.status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(rb.view.role == LeaseRole::Base);
    CAPTRAW_CHECK(rb.view.generation == 42 && rb.view.kind == StreamKind::Detail);
    CAPTRAW_CHECK(!rb.view.maskId.has_value());
    CAPTRAW_CHECK(sameBytes(rb.view, base));

    const LeaseReadResult rm = table.read(m.leaseId);
    CAPTRAW_CHECK(rm.status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(rm.view.role == LeaseRole::Mask);
    CAPTRAW_CHECK(rm.view.maskId.has_value());
    CAPTRAW_CHECK(rm.view.maskId.has_value() && *rm.view.maskId == "mask-17");
    CAPTRAW_CHECK(sameBytes(rm.view, mask));

    const LeaseReadResult rl = table.read(l.leaseId);
    CAPTRAW_CHECK(rl.status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(rl.view.role == LeaseRole::Luminance);
    CAPTRAW_CHECK(!rl.view.maskId.has_value());
    CAPTRAW_CHECK(sameBytes(rl.view, luminance));

    const LeaseReadResult rg = table.read(g.leaseId);
    CAPTRAW_CHECK(rg.status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(rg.view.role == LeaseRole::Linear);
    CAPTRAW_CHECK(!rg.view.maskId.has_value());
    CAPTRAW_CHECK(sameBytes(rg.view, linear));

    // Acking one role frees only that payload; the other roles stay readable.
    CAPTRAW_CHECK(table.ack(b.leaseId));
    const LeaseReadResult rbAfter = table.read(b.leaseId);
    CAPTRAW_CHECK(rbAfter.status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(isFailureViewEmpty(rbAfter));
    metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 3);
    CAPTRAW_CHECK(metrics.liveBytes == 36);
    CAPTRAW_CHECK(metrics.acks == 1 && metrics.released == 1);
    CAPTRAW_CHECK(table.read(m.leaseId).status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(table.read(l.leaseId).status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(table.read(g.leaseId).status == LeaseReadStatus::Ok);

    CAPTRAW_CHECK(table.ack(m.leaseId));
    CAPTRAW_CHECK(table.ack(l.leaseId));
    CAPTRAW_CHECK(table.ack(g.leaseId));
    metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0);
    CAPTRAW_CHECK(metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.peakLiveCount == 4);
    CAPTRAW_CHECK(metrics.peakLiveBytes == 40);
    CAPTRAW_CHECK(metrics.acks == 4 && metrics.released == 4);
    CAPTRAW_CHECK(metrics.added == 4);
    checkAccounting(metrics);
}

void testAckIdempotenceAndUnknownAcks() {
    LeaseTable table;
    const auto live = table.add(makeSpec(kSessionA, 1, StreamKind::Fit, LeaseRole::Base, {1, 2, 3}));
    CAPTRAW_CHECK(live.status == LeaseAddStatus::Ok);

    // First ack: releases the payload and succeeds.
    CAPTRAW_CHECK(table.ack(live.leaseId));
    const LeaseReadResult afterAck = table.read(live.leaseId);
    CAPTRAW_CHECK(afterAck.status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(isFailureViewEmpty(afterAck));

    // Duplicate acks are idempotent false; nothing is freed twice.
    CAPTRAW_CHECK(!table.ack(live.leaseId));
    CAPTRAW_CHECK(!table.ack(live.leaseId));

    const auto other = table.add(
        makeSpec(kSessionA, 1, StreamKind::Fit, LeaseRole::Luminance, {4, 5, 6, 7}));
    CAPTRAW_CHECK(other.status == LeaseAddStatus::Ok);

    // Never-issued, empty and whitespace-only IDs are rejected without throwing.
    CAPTRAW_CHECK(!table.ack("lease-does-not-exist"));
    CAPTRAW_CHECK(!table.ack(""));
    CAPTRAW_CHECK(!table.ack("   \t"));

    // Failed acks never touch other live leases.
    const LeaseReadResult still = table.read(other.leaseId);
    CAPTRAW_CHECK(still.status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(sameBytes(still.view, {4, 5, 6, 7}));

    LeaseMetrics metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 1);
    CAPTRAW_CHECK(metrics.liveBytes == 4);
    CAPTRAW_CHECK(metrics.acks == 1 && metrics.released == 1);
    CAPTRAW_CHECK(metrics.doubleAck == 2);
    CAPTRAW_CHECK(metrics.unknownAck == 3);
    CAPTRAW_CHECK(metrics.staleAck == 0);
    checkAccounting(metrics);

    CAPTRAW_CHECK(table.ack(other.leaseId));
    metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.acks == 2 && metrics.released == 2);
    // The two leases were never live at the same time: peak is 1 lease / 4 bytes.
    CAPTRAW_CHECK(metrics.peakLiveCount == 1 && metrics.peakLiveBytes == 4);

    // Previously acked IDs stay "double ack", never "unknown ack".
    CAPTRAW_CHECK(!table.ack(other.leaseId));
    CAPTRAW_CHECK(!table.ack(live.leaseId));
    metrics = table.metrics();
    CAPTRAW_CHECK(metrics.doubleAck == 4);
    CAPTRAW_CHECK(metrics.unknownAck == 3);
    CAPTRAW_CHECK(metrics.acks == 2 && metrics.released == 2);
    checkAccounting(metrics);
}

void testValidationAndZeroBytePolicy() {
    LeaseTable table;
    // Zero-byte payload is rejected by policy; no ID and no metric is consumed.
    const auto zero = table.add(makeSpec(kSessionA, 1, StreamKind::Fit, LeaseRole::Base, {}));
    CAPTRAW_CHECK(zero.status == LeaseAddStatus::EmptyPayload);
    CAPTRAW_CHECK(zero.leaseId.empty());
    CAPTRAW_CHECK(zero.bytes == 0);

    const std::vector<std::uint8_t> payload{9, 8, 7};

    const auto emptySession = table.add(makeSpec("", 1, StreamKind::Fit, LeaseRole::Base, payload));
    CAPTRAW_CHECK(emptySession.status == LeaseAddStatus::InvalidSessionId);
    CAPTRAW_CHECK(emptySession.leaseId.empty() && emptySession.bytes == 0);
    const auto wsSession =
        table.add(makeSpec(" \t\n", 1, StreamKind::Fit, LeaseRole::Base, payload));
    CAPTRAW_CHECK(wsSession.status == LeaseAddStatus::InvalidSessionId);

    // generation: 0, negative and beyond 2^53 - 1 are rejected.
    CAPTRAW_CHECK(table.add(makeSpec(kSessionA, 0, StreamKind::Fit, LeaseRole::Base, payload)).status ==
                  LeaseAddStatus::InvalidGeneration);
    CAPTRAW_CHECK(table.add(makeSpec(kSessionA, -1, StreamKind::Fit, LeaseRole::Base, payload)).status ==
                  LeaseAddStatus::InvalidGeneration);
    CAPTRAW_CHECK(table.add(makeSpec(kSessionA, kMaxGeneration + 1, StreamKind::Fit,
                                     LeaseRole::Base, payload)).status ==
                  LeaseAddStatus::InvalidGeneration);
    CAPTRAW_CHECK(table.add(makeSpec(kSessionA, std::numeric_limits<std::int64_t>::min(),
                                     StreamKind::Fit, LeaseRole::Base, payload)).status ==
                  LeaseAddStatus::InvalidGeneration);

    // Invalid enum values (casts) are rejected.
    CAPTRAW_CHECK(table.add(makeSpec(kSessionA, 1, static_cast<StreamKind>(2), LeaseRole::Base,
                                     payload)).status == LeaseAddStatus::InvalidKind);
    CAPTRAW_CHECK(table.add(makeSpec(kSessionA, 1, static_cast<StreamKind>(255), LeaseRole::Base,
                                     payload)).status == LeaseAddStatus::InvalidKind);
    CAPTRAW_CHECK(table.add(makeSpec(kSessionA, 1, StreamKind::Fit, static_cast<LeaseRole>(4),
                                     payload)).status == LeaseAddStatus::InvalidRole);
    CAPTRAW_CHECK(table.add(makeSpec(kSessionA, 1, StreamKind::Fit, static_cast<LeaseRole>(255),
                                     payload)).status == LeaseAddStatus::InvalidRole);

    // maskId: only on role Mask, and only non-empty/non-whitespace.
    CAPTRAW_CHECK(table.add(makeSpec(kSessionA, 1, StreamKind::Fit, LeaseRole::Mask, payload,
                                     std::string())).status == LeaseAddStatus::InvalidMaskId);
    CAPTRAW_CHECK(table.add(makeSpec(kSessionA, 1, StreamKind::Fit, LeaseRole::Mask, payload,
                                     std::string("  \t"))).status == LeaseAddStatus::InvalidMaskId);
    CAPTRAW_CHECK(table.add(makeSpec(kSessionA, 1, StreamKind::Fit, LeaseRole::Base, payload,
                                     std::string("mask-1"))).status == LeaseAddStatus::InvalidMaskId);
    CAPTRAW_CHECK(table.add(makeSpec(kSessionA, 1, StreamKind::Fit, LeaseRole::Luminance, payload,
                                     std::string("mask-1"))).status == LeaseAddStatus::InvalidMaskId);
    CAPTRAW_CHECK(table.add(makeSpec(kSessionA, 1, StreamKind::Fit, LeaseRole::Linear, payload,
                                     std::string("mask-1"))).status == LeaseAddStatus::InvalidMaskId);

    // Validation order: sessionId -> generation -> kind -> role -> maskId -> payload.
    CAPTRAW_CHECK(table.add(makeSpec("", 0, static_cast<StreamKind>(9), static_cast<LeaseRole>(9),
                                     {}, std::string())).status == LeaseAddStatus::InvalidSessionId);

    LeaseMetrics metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.added == 0 && metrics.released == 0);
    CAPTRAW_CHECK(metrics.peakLiveCount == 0 && metrics.peakLiveBytes == 0);
    CAPTRAW_CHECK(metrics.acks == 0 && metrics.doubleAck == 0 && metrics.unknownAck == 0 &&
                  metrics.staleAck == 0);
    CAPTRAW_CHECK(table.read("lease-1").status == LeaseReadStatus::NotFound);

    // Mask role without maskId is allowed; first valid add still gets lease-1.
    const auto maskNoId = table.add(makeSpec(kSessionA, 1, StreamKind::Fit, LeaseRole::Mask, payload));
    CAPTRAW_CHECK(maskNoId.status == LeaseAddStatus::Ok);
    CAPTRAW_CHECK(maskNoId.leaseId == "lease-1");
    const LeaseReadResult maskRead = table.read(maskNoId.leaseId);
    CAPTRAW_CHECK(maskRead.status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(maskRead.view.role == LeaseRole::Mask);
    CAPTRAW_CHECK(!maskRead.view.maskId.has_value());

    // Boundary generation is accepted and preserved.
    const auto maxGen = table.add(
        makeSpec(kSessionA, kMaxGeneration, StreamKind::Fit, LeaseRole::Base, payload));
    CAPTRAW_CHECK(maxGen.status == LeaseAddStatus::Ok);
    CAPTRAW_CHECK(maxGen.leaseId == "lease-2");
    const LeaseReadResult maxRead = table.read(maxGen.leaseId);
    CAPTRAW_CHECK(maxRead.status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(maxRead.view.generation == kMaxGeneration);
    checkAccounting(table.metrics());
}

void testReleaseSession() {
    LeaseTable table;
    // Session A: two roles at two generations; session B: one lease.
    const auto a1 = table.add(
        makeSpec(kSessionA, 1, StreamKind::Fit, LeaseRole::Base, std::vector<std::uint8_t>(10, 1)));
    const auto a2 = table.add(makeSpec(kSessionA, 2, StreamKind::Detail, LeaseRole::Mask,
                                       std::vector<std::uint8_t>(20, 2), std::string("mask-a")));
    const auto b1 = table.add(
        makeSpec(kSessionB, 1, StreamKind::Fit, LeaseRole::Base, std::vector<std::uint8_t>(5, 3)));
    CAPTRAW_CHECK(a1.status == LeaseAddStatus::Ok);
    CAPTRAW_CHECK(a2.status == LeaseAddStatus::Ok);
    CAPTRAW_CHECK(b1.status == LeaseAddStatus::Ok);

    CAPTRAW_CHECK(table.releaseSession(kSessionA) == 2);
    CAPTRAW_CHECK(table.read(a1.leaseId).status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(table.read(a2.leaseId).status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(table.read(b1.leaseId).status == LeaseReadStatus::Ok);

    LeaseMetrics metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 1);
    CAPTRAW_CHECK(metrics.liveBytes == 5);
    CAPTRAW_CHECK(metrics.peakLiveCount == 3 && metrics.peakLiveBytes == 35);
    CAPTRAW_CHECK(metrics.releasedBySession == 2);
    CAPTRAW_CHECK(metrics.released == 2);
    CAPTRAW_CHECK(metrics.acks == 0);
    checkAccounting(metrics);

    // Late acks of session-released leases are rejected as stale, not double.
    CAPTRAW_CHECK(!table.ack(a1.leaseId));
    CAPTRAW_CHECK(!table.ack(a2.leaseId));
    // Repeating the release / unknown / invalid sessions reclaim nothing.
    CAPTRAW_CHECK(table.releaseSession(kSessionA) == 0);
    CAPTRAW_CHECK(table.releaseSession("") == 0);
    CAPTRAW_CHECK(table.releaseSession("  ") == 0);
    CAPTRAW_CHECK(table.releaseSession("session-unknown") == 0);
    metrics = table.metrics();
    CAPTRAW_CHECK(metrics.staleAck == 2);
    CAPTRAW_CHECK(metrics.doubleAck == 0 && metrics.unknownAck == 0);
    CAPTRAW_CHECK(metrics.released == 2);
    CAPTRAW_CHECK(table.read(b1.leaseId).status == LeaseReadStatus::Ok);

    CAPTRAW_CHECK(table.ack(b1.leaseId));
    metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.peakLiveCount == 3 && metrics.peakLiveBytes == 35);
    CAPTRAW_CHECK(metrics.acks == 1 && metrics.released == 3);
    CAPTRAW_CHECK(metrics.acks + metrics.releasedBySession == 3);
    checkAccounting(metrics);
}

void testCancelGenerationKeepsOtherGenerations() {
    LeaseTable table;
    // Session A, fit: gen 9 has base + mask, gen 10 has base (newer, kept).
    // Session A, detail gen 9 and session B, fit gen 9 must not be touched.
    const auto a9b = table.add(
        makeSpec(kSessionA, 9, StreamKind::Fit, LeaseRole::Base, std::vector<std::uint8_t>(10, 1)));
    const auto a9m = table.add(makeSpec(kSessionA, 9, StreamKind::Fit, LeaseRole::Mask,
                                        std::vector<std::uint8_t>(20, 2), std::string("mask-9")));
    const auto a10 = table.add(
        makeSpec(kSessionA, 10, StreamKind::Fit, LeaseRole::Base, std::vector<std::uint8_t>(30, 3)));
    const auto d9 = table.add(
        makeSpec(kSessionA, 9, StreamKind::Detail, LeaseRole::Base, std::vector<std::uint8_t>(40, 4)));
    const auto b9 = table.add(
        makeSpec(kSessionB, 9, StreamKind::Fit, LeaseRole::Base, std::vector<std::uint8_t>(50, 5)));
    CAPTRAW_CHECK(a9b.status == LeaseAddStatus::Ok && a9m.status == LeaseAddStatus::Ok &&
                  a10.status == LeaseAddStatus::Ok && d9.status == LeaseAddStatus::Ok &&
                  b9.status == LeaseAddStatus::Ok);

    CAPTRAW_CHECK(table.cancelGeneration(kSessionA, StreamKind::Fit, 9) == 2);
    CAPTRAW_CHECK(table.read(a9b.leaseId).status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(table.read(a9m.leaseId).status == LeaseReadStatus::NotFound);
    // Newer generation of the same stream stays live and readable.
    const LeaseReadResult newer = table.read(a10.leaseId);
    CAPTRAW_CHECK(newer.status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(newer.view.generation == 10);
    CAPTRAW_CHECK(newer.view.role == LeaseRole::Base);
    // Other kind / other session at the same numeric generation stay live.
    CAPTRAW_CHECK(table.read(d9.leaseId).status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(table.read(b9.leaseId).status == LeaseReadStatus::Ok);

    LeaseMetrics metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 3);
    CAPTRAW_CHECK(metrics.liveBytes == 120);
    CAPTRAW_CHECK(metrics.peakLiveCount == 5 && metrics.peakLiveBytes == 150);
    CAPTRAW_CHECK(metrics.cancelledByGeneration == 2);
    CAPTRAW_CHECK(metrics.released == 2);
    checkAccounting(metrics);

    // Late ack of a cancelled lease is stale; repeating the cancel is a no-op.
    CAPTRAW_CHECK(!table.ack(a9b.leaseId));
    CAPTRAW_CHECK(table.cancelGeneration(kSessionA, StreamKind::Fit, 9) == 0);
    // Invalid arguments reclaim nothing.
    CAPTRAW_CHECK(table.cancelGeneration("", StreamKind::Fit, 10) == 0);
    CAPTRAW_CHECK(table.cancelGeneration("   ", StreamKind::Fit, 10) == 0);
    CAPTRAW_CHECK(table.cancelGeneration(kSessionA, static_cast<StreamKind>(9), 10) == 0);
    CAPTRAW_CHECK(table.cancelGeneration(kSessionA, StreamKind::Fit, 0) == 0);
    CAPTRAW_CHECK(table.cancelGeneration(kSessionA, StreamKind::Fit, -10) == 0);
    CAPTRAW_CHECK(table.cancelGeneration(kSessionA, StreamKind::Fit, kMaxGeneration + 1) == 0);
    CAPTRAW_CHECK(table.read(a10.leaseId).status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(table.read(d9.leaseId).status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(table.read(b9.leaseId).status == LeaseReadStatus::Ok);

    // Cancelling the newer generation afterwards only affects that generation.
    CAPTRAW_CHECK(table.cancelGeneration(kSessionA, StreamKind::Fit, 10) == 1);
    CAPTRAW_CHECK(table.read(a10.leaseId).status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(table.read(d9.leaseId).status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(table.read(b9.leaseId).status == LeaseReadStatus::Ok);

    CAPTRAW_CHECK(table.ack(d9.leaseId));
    CAPTRAW_CHECK(table.ack(b9.leaseId));
    metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.peakLiveCount == 5 && metrics.peakLiveBytes == 150);
    CAPTRAW_CHECK(metrics.acks == 2);
    CAPTRAW_CHECK(metrics.cancelledByGeneration == 3);
    CAPTRAW_CHECK(metrics.released == 5);
    CAPTRAW_CHECK(metrics.staleAck == 1);
    CAPTRAW_CHECK(metrics.doubleAck == 0 && metrics.unknownAck == 0);
    checkAccounting(metrics);
}

void testExpireAndReadErrorStates() {
    LeaseTable table;
    const auto first = table.add(
        makeSpec(kSessionA, 1, StreamKind::Fit, LeaseRole::Base, std::vector<std::uint8_t>(8, 1)));
    const auto second = table.add(
        makeSpec(kSessionA, 2, StreamKind::Fit, LeaseRole::Base, std::vector<std::uint8_t>(16, 2)));
    CAPTRAW_CHECK(first.status == LeaseAddStatus::Ok && second.status == LeaseAddStatus::Ok);

    CAPTRAW_CHECK(table.expire(first.leaseId));
    CAPTRAW_CHECK(!table.expire(first.leaseId));
    const LeaseReadResult expired = table.read(first.leaseId);
    CAPTRAW_CHECK(expired.status == LeaseReadStatus::Expired);
    CAPTRAW_CHECK(isFailureViewEmpty(expired));
    // Late ack after expiry returns false and is counted as stale, not double.
    CAPTRAW_CHECK(!table.ack(first.leaseId));

    LeaseMetrics metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 1 && metrics.liveBytes == 16);
    CAPTRAW_CHECK(metrics.peakLiveCount == 2 && metrics.peakLiveBytes == 24);
    CAPTRAW_CHECK(metrics.expired == 1 && metrics.released == 1);
    CAPTRAW_CHECK(metrics.staleAck == 1);
    CAPTRAW_CHECK(metrics.acks == 0);

    // Unknown, empty and whitespace-only lookups fail explicitly.
    const LeaseReadResult unknown = table.read("lease-unknown");
    CAPTRAW_CHECK(unknown.status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(isFailureViewEmpty(unknown));
    const LeaseReadResult emptyId = table.read("");
    CAPTRAW_CHECK(emptyId.status == LeaseReadStatus::InvalidLeaseId);
    CAPTRAW_CHECK(isFailureViewEmpty(emptyId));
    const LeaseReadResult wsId = table.read(" \t");
    CAPTRAW_CHECK(wsId.status == LeaseReadStatus::InvalidLeaseId);
    CAPTRAW_CHECK(isFailureViewEmpty(wsId));
    // expire() on unknown/invalid/non-live IDs is a harmless false.
    CAPTRAW_CHECK(!table.expire(""));
    CAPTRAW_CHECK(!table.expire("  "));
    CAPTRAW_CHECK(!table.expire("lease-unknown"));
    CAPTRAW_CHECK(table.read(second.leaseId).status == LeaseReadStatus::Ok);

    // After a normal first ack, read reports NotFound (not Expired).
    CAPTRAW_CHECK(table.ack(second.leaseId));
    const LeaseReadResult acked = table.read(second.leaseId);
    CAPTRAW_CHECK(acked.status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(isFailureViewEmpty(acked));
    CAPTRAW_CHECK(!table.expire(second.leaseId));
    CAPTRAW_CHECK(!table.ack(second.leaseId));

    metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.expired == 1 && metrics.acks == 1 && metrics.released == 2);
    CAPTRAW_CHECK(metrics.staleAck == 1 && metrics.doubleAck == 1);
    CAPTRAW_CHECK(metrics.unknownAck == 0);
    checkAccounting(metrics);
}

void testClearKeepsMetricsAndNeverReusesIds() {
    LeaseTable table;
    const auto l1 = table.add(
        makeSpec(kSessionA, 1, StreamKind::Fit, LeaseRole::Base, std::vector<std::uint8_t>(10, 1)));
    const auto l2 = table.add(makeSpec(kSessionA, 1, StreamKind::Fit, LeaseRole::Mask,
                                       std::vector<std::uint8_t>(20, 2), std::string("mask-1")));
    const auto l3 = table.add(
        makeSpec(kSessionB, 1, StreamKind::Fit, LeaseRole::Base, std::vector<std::uint8_t>(5, 3)));
    CAPTRAW_CHECK(l1.leaseId == "lease-1" && l2.leaseId == "lease-2" && l3.leaseId == "lease-3");
    CAPTRAW_CHECK(table.ack(l1.leaseId));

    LeaseMetrics metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 2 && metrics.liveBytes == 25);
    CAPTRAW_CHECK(metrics.peakLiveCount == 3 && metrics.peakLiveBytes == 35);

    CAPTRAW_CHECK(table.clear() == 2);
    metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.peakLiveCount == 3 && metrics.peakLiveBytes == 35);
    CAPTRAW_CHECK(metrics.cleared == 2);
    CAPTRAW_CHECK(metrics.released == 3 && metrics.acks == 1);
    CAPTRAW_CHECK(metrics.added == 3);
    checkAccounting(metrics);

    // Released leases are unreachable and expose no payload pointer.
    const LeaseReadResult cleared = table.read(l2.leaseId);
    CAPTRAW_CHECK(cleared.status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(isFailureViewEmpty(cleared));
    CAPTRAW_CHECK(table.read(l3.leaseId).status == LeaseReadStatus::NotFound);

    // Late acks are rejected without releasing anything twice; IDs stay known.
    CAPTRAW_CHECK(!table.ack(l2.leaseId));
    CAPTRAW_CHECK(!table.ack(l3.leaseId));
    CAPTRAW_CHECK(!table.ack(l1.leaseId));
    metrics = table.metrics();
    CAPTRAW_CHECK(metrics.staleAck == 2);
    CAPTRAW_CHECK(metrics.doubleAck == 1);
    CAPTRAW_CHECK(metrics.unknownAck == 0);
    CAPTRAW_CHECK(metrics.acks == 1 && metrics.released == 3);
    CAPTRAW_CHECK(table.clear() == 0);

    // IDs are never reused after clear, and metrics keep accumulating.
    const auto l4 = table.add(
        makeSpec(kSessionA, 1, StreamKind::Fit, LeaseRole::Base, std::vector<std::uint8_t>(7, 4)));
    CAPTRAW_CHECK(l4.status == LeaseAddStatus::Ok);
    CAPTRAW_CHECK(l4.leaseId == "lease-4");
    CAPTRAW_CHECK(l4.leaseId != l1.leaseId && l4.leaseId != l2.leaseId &&
                  l4.leaseId != l3.leaseId);
    metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 1 && metrics.liveBytes == 7 && metrics.added == 4);
    CAPTRAW_CHECK(metrics.peakLiveCount == 3 && metrics.peakLiveBytes == 35);
    CAPTRAW_CHECK(table.read(l4.leaseId).status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(table.ack(l4.leaseId));
    metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.acks == 2 && metrics.released == 4);
    CAPTRAW_CHECK(!table.ack("lease-never-issued"));
    metrics = table.metrics();
    CAPTRAW_CHECK(metrics.unknownAck == 1);
    checkAccounting(metrics);
}

void testPeakAndByteAccounting() {
    LeaseTable table;
    const auto a = table.add(
        makeSpec(kSessionA, 1, StreamKind::Fit, LeaseRole::Base, std::vector<std::uint8_t>(100, 1)));
    const auto b = table.add(makeSpec(kSessionA, 1, StreamKind::Fit, LeaseRole::Mask,
                                      std::vector<std::uint8_t>(50, 2), std::string("m")));
    LeaseMetrics metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 2 && metrics.liveBytes == 150);
    CAPTRAW_CHECK(metrics.peakLiveCount == 2 && metrics.peakLiveBytes == 150);

    CAPTRAW_CHECK(table.ack(a.leaseId));
    metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 1 && metrics.liveBytes == 50);
    CAPTRAW_CHECK(metrics.peakLiveCount == 2 && metrics.peakLiveBytes == 150);

    const auto c = table.add(
        makeSpec(kSessionA, 2, StreamKind::Fit, LeaseRole::Base, std::vector<std::uint8_t>(20, 3)));
    metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 2 && metrics.liveBytes == 70);
    CAPTRAW_CHECK(metrics.peakLiveCount == 2 && metrics.peakLiveBytes == 150);

    const auto d = table.add(
        makeSpec(kSessionA, 3, StreamKind::Fit, LeaseRole::Luminance, std::vector<std::uint8_t>(200, 4)));
    metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 3 && metrics.liveBytes == 270);
    CAPTRAW_CHECK(metrics.peakLiveCount == 3 && metrics.peakLiveBytes == 270);

    CAPTRAW_CHECK(table.expire(b.leaseId));
    metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 2 && metrics.liveBytes == 220);
    CAPTRAW_CHECK(metrics.expired == 1 && metrics.released == 2);
    CAPTRAW_CHECK(metrics.liveCount == 2 && metrics.liveBytes == 220);

    // Cancel only generation 2: the generation 3 lease must survive.
    CAPTRAW_CHECK(table.cancelGeneration(kSessionA, StreamKind::Fit, 2) == 1);
    metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 1 && metrics.liveBytes == 200);
    CAPTRAW_CHECK(metrics.cancelledByGeneration == 1);
    CAPTRAW_CHECK(metrics.released == 3);
    CAPTRAW_CHECK(table.read(c.leaseId).status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(table.read(d.leaseId).status == LeaseReadStatus::Ok);
    checkAccounting(metrics);

    CAPTRAW_CHECK(table.ack(d.leaseId));
    metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.peakLiveCount == 3 && metrics.peakLiveBytes == 270);
    CAPTRAW_CHECK(metrics.acks == 2 && metrics.expired == 1);
    CAPTRAW_CHECK(metrics.cancelledByGeneration == 1 && metrics.released == 4);
    CAPTRAW_CHECK(metrics.added == 4);
    CAPTRAW_CHECK(metrics.staleAck == 0 && metrics.doubleAck == 0 && metrics.unknownAck == 0);
    checkAccounting(metrics);
}

void testAddBatchIsAtomicAndOrdersIds() {
    LeaseTable table;
    // An empty batch is a valid no-op.
    const LeaseBatchAddResult emptyBatch = table.addBatch({});
    CAPTRAW_CHECK(emptyBatch.status == LeaseAddStatus::Ok);
    CAPTRAW_CHECK(emptyBatch.leases.empty());
    CAPTRAW_CHECK(table.metrics().added == 0 && table.metrics().liveCount == 0);

    std::vector<LeaseSpec> batch;
    batch.push_back(makeSpec(kSessionA, 9, StreamKind::Fit, LeaseRole::Base, {1, 2, 3, 4}));
    batch.push_back(makeSpec(kSessionA, 9, StreamKind::Fit, LeaseRole::Mask, {5, 6},
                             std::string("mask-9")));
    batch.push_back(makeSpec(kSessionA, 9, StreamKind::Fit, LeaseRole::Linear,
                             std::vector<std::uint8_t>(8, 7)));
    const LeaseBatchAddResult added = table.addBatch(std::move(batch));
    CAPTRAW_CHECK(added.status == LeaseAddStatus::Ok);
    CAPTRAW_CHECK(added.leases.size() == 3);
    CAPTRAW_CHECK(added.leases[0].status == LeaseAddStatus::Ok &&
                  added.leases[1].status == LeaseAddStatus::Ok &&
                  added.leases[2].status == LeaseAddStatus::Ok);
    CAPTRAW_CHECK(added.leases[0].leaseId == "lease-1");
    CAPTRAW_CHECK(added.leases[1].leaseId == "lease-2");
    CAPTRAW_CHECK(added.leases[2].leaseId == "lease-3");
    CAPTRAW_CHECK(added.leases[0].bytes == 4 && added.leases[1].bytes == 2 &&
                  added.leases[2].bytes == 8);
    LeaseMetrics metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 3 && metrics.liveBytes == 14);
    CAPTRAW_CHECK(metrics.added == 3 && metrics.peakLiveCount == 3 &&
                  metrics.peakLiveBytes == 14);
    const LeaseReadResult maskRead = table.read("lease-2");
    CAPTRAW_CHECK(maskRead.status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(maskRead.view.role == LeaseRole::Mask);
    CAPTRAW_CHECK(maskRead.view.maskId.has_value() && *maskRead.view.maskId == "mask-9");
    CAPTRAW_CHECK(sameBytes(maskRead.view, {5, 6}));
    checkAccounting(metrics);

    // The second spec is invalid: neither the first nor the third may be
    // added, no ID is consumed, and live metrics stay exactly at 3/14.
    std::vector<LeaseSpec> badBatch;
    badBatch.push_back(makeSpec(kSessionA, 10, StreamKind::Fit, LeaseRole::Base, {1}));
    badBatch.push_back(makeSpec(kSessionA, 10, StreamKind::Fit, LeaseRole::Mask, {}));
    badBatch.push_back(makeSpec(kSessionA, 10, StreamKind::Fit, LeaseRole::Luminance, {2}));
    const LeaseBatchAddResult rejected = table.addBatch(std::move(badBatch));
    CAPTRAW_CHECK(rejected.status == LeaseAddStatus::EmptyPayload);
    CAPTRAW_CHECK(rejected.failedIndex == 1);
    CAPTRAW_CHECK(rejected.leases.empty());
    metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 3 && metrics.liveBytes == 14);
    CAPTRAW_CHECK(metrics.added == 3 && metrics.released == 0);
    CAPTRAW_CHECK(metrics.peakLiveCount == 3 && metrics.peakLiveBytes == 14);
    CAPTRAW_CHECK(table.read("lease-4").status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(table.read("lease-1").status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(table.read("lease-2").status == LeaseReadStatus::Ok);
    CAPTRAW_CHECK(table.read("lease-3").status == LeaseReadStatus::Ok);

    // The failed batch did not consume an ID: the next successful lease is 4.
    const auto next = table.add(makeSpec(kSessionA, 10, StreamKind::Fit, LeaseRole::Base, {9}));
    CAPTRAW_CHECK(next.status == LeaseAddStatus::Ok);
    CAPTRAW_CHECK(next.leaseId == "lease-4");
    metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 4 && metrics.liveBytes == 15);
    CAPTRAW_CHECK(metrics.added == 4);

    // First failing spec in input order wins with the same validation order
    // as add(); all leases remain untouched.
    std::vector<LeaseSpec> ordered;
    ordered.push_back(makeSpec(kSessionA, 11, StreamKind::Fit, LeaseRole::Base, {1}));
    ordered.push_back(makeSpec(" \t", 11, StreamKind::Fit, LeaseRole::Base, {1}));
    ordered.push_back(makeSpec(kSessionA, 0, StreamKind::Fit, LeaseRole::Linear, {1}));
    const LeaseBatchAddResult firstBad = table.addBatch(std::move(ordered));
    CAPTRAW_CHECK(firstBad.status == LeaseAddStatus::InvalidSessionId);
    CAPTRAW_CHECK(firstBad.failedIndex == 1);
    CAPTRAW_CHECK(firstBad.leases.empty());
    CAPTRAW_CHECK(table.metrics().liveCount == 4 && table.metrics().liveBytes == 15);
    CAPTRAW_CHECK(table.metrics().added == 4);
    CAPTRAW_CHECK(table.read("lease-5").status == LeaseReadStatus::NotFound);

    // Cleanup via batch-added leases still goes through the normal ack path.
    CAPTRAW_CHECK(table.ack("lease-1"));
    CAPTRAW_CHECK(table.ack("lease-2"));
    CAPTRAW_CHECK(table.ack("lease-3"));
    CAPTRAW_CHECK(table.ack("lease-4"));
    metrics = table.metrics();
    CAPTRAW_CHECK(metrics.liveCount == 0 && metrics.liveBytes == 0);
    CAPTRAW_CHECK(metrics.acks == 4 && metrics.released == 4);
    checkAccounting(metrics);
}

}  // namespace

int main() {
    testAddReadAndUniqueIds();
    testRolesShareOneGeneration();
    testAckIdempotenceAndUnknownAcks();
    testValidationAndZeroBytePolicy();
    testReleaseSession();
    testCancelGenerationKeepsOtherGenerations();
    testExpireAndReadErrorStates();
    testClearKeepsMetricsAndNeverReusesIds();
    testPeakAndByteAccounting();
    testAddBatchIsAtomicAndOrdersIds();
    return captraw::protocol::test::summary("captraw_protocol_lease_table");
}
