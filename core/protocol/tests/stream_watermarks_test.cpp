// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/protocol/stream_watermarks.hpp"

#include "test_support.hpp"

#include <cstdint>
#include <limits>
#include <string>

using captraw::protocol::IntentAcceptStatus;
using captraw::protocol::kMaxGeneration;
using captraw::protocol::StreamKind;
using captraw::protocol::StreamWatermarkTable;

namespace {

const std::string kSessionA = "session-scan-1";
const std::string kSessionB = "session-scan-2";
const std::string kSessionC = "session-scan-3";

void testFirstAcceptAndPublishRule() {
    StreamWatermarkTable table;
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, StreamKind::Fit, 1));
    CAPTRAW_CHECK(table.sessionCount() == 0);
    CAPTRAW_CHECK(table.streamCount() == 0);

    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Fit, 7) ==
                  IntentAcceptStatus::Accepted);
    CAPTRAW_CHECK(table.shouldPublish(kSessionA, StreamKind::Fit, 7));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, StreamKind::Detail, 7));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, StreamKind::Fit, 6));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, StreamKind::Fit, 8));
    CAPTRAW_CHECK(table.sessionCount() == 1);
    CAPTRAW_CHECK(table.streamCount() == 1);
}

void testFitAndDetailPublishIndependently() {
    StreamWatermarkTable table;
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Fit, 7) ==
                  IntentAcceptStatus::Accepted);
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Detail, 8) ==
                  IntentAcceptStatus::Accepted);
    // fit 7 and detail 8 are both current on their own streams.
    CAPTRAW_CHECK(table.shouldPublish(kSessionA, StreamKind::Fit, 7));
    CAPTRAW_CHECK(table.shouldPublish(kSessionA, StreamKind::Detail, 8));
    // A generation accepted on the other stream is not publishable here.
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, StreamKind::Fit, 8));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, StreamKind::Detail, 7));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, StreamKind::Detail, 9));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, StreamKind::Fit, 6));
    CAPTRAW_CHECK(table.sessionCount() == 1);
    CAPTRAW_CHECK(table.streamCount() == 2);

    std::int64_t fit = -5;
    std::int64_t detail = -5;
    CAPTRAW_CHECK(table.watermark(kSessionA, StreamKind::Fit, fit));
    CAPTRAW_CHECK(fit == 7);
    CAPTRAW_CHECK(table.watermark(kSessionA, StreamKind::Detail, detail));
    CAPTRAW_CHECK(detail == 8);
}

void testSameStreamRejectsOldAndEqualGenerations() {
    StreamWatermarkTable table;
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Fit, 7) ==
                  IntentAcceptStatus::Accepted);

    // Equal and older candidates are stale and must not lower/touch the mark.
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Fit, 7) ==
                  IntentAcceptStatus::Stale);
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Fit, 6) ==
                  IntentAcceptStatus::Stale);
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Fit, 1) ==
                  IntentAcceptStatus::Stale);
    CAPTRAW_CHECK(table.shouldPublish(kSessionA, StreamKind::Fit, 7));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, StreamKind::Fit, 6));
    CAPTRAW_CHECK(table.streamCount() == 1);

    // Strictly newer advances the mark; the previous generation stops publishing.
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Fit, 8) ==
                  IntentAcceptStatus::Accepted);
    CAPTRAW_CHECK(table.shouldPublish(kSessionA, StreamKind::Fit, 8));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, StreamKind::Fit, 7));
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Fit, 8) ==
                  IntentAcceptStatus::Stale);
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Fit, 7) ==
                  IntentAcceptStatus::Stale);
    CAPTRAW_CHECK(table.shouldPublish(kSessionA, StreamKind::Fit, 8));

    // The detail stream was never touched by the fit rejections/advances.
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, StreamKind::Detail, 8));
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Detail, 3) ==
                  IntentAcceptStatus::Accepted);
    CAPTRAW_CHECK(table.shouldPublish(kSessionA, StreamKind::Detail, 3));
    CAPTRAW_CHECK(table.shouldPublish(kSessionA, StreamKind::Fit, 8));
}

void testSameGenerationForBothStreamsOfOneEdit() {
    StreamWatermarkTable table;
    // One edit may submit the same new generation to both independent streams.
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Fit, 9) ==
                  IntentAcceptStatus::Accepted);
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Detail, 9) ==
                  IntentAcceptStatus::Accepted);
    CAPTRAW_CHECK(table.shouldPublish(kSessionA, StreamKind::Fit, 9));
    CAPTRAW_CHECK(table.shouldPublish(kSessionA, StreamKind::Detail, 9));

    // A detail-only pan advances detail and leaves fit untouched.
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Detail, 10) ==
                  IntentAcceptStatus::Accepted);
    CAPTRAW_CHECK(table.shouldPublish(kSessionA, StreamKind::Detail, 10));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, StreamKind::Detail, 9));
    CAPTRAW_CHECK(table.shouldPublish(kSessionA, StreamKind::Fit, 9));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, StreamKind::Fit, 10));

    // The next edit can advance both streams again.
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Fit, 11) ==
                  IntentAcceptStatus::Accepted);
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Detail, 11) ==
                  IntentAcceptStatus::Accepted);
    CAPTRAW_CHECK(table.shouldPublish(kSessionA, StreamKind::Fit, 11));
    CAPTRAW_CHECK(table.shouldPublish(kSessionA, StreamKind::Detail, 11));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, StreamKind::Fit, 9));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, StreamKind::Detail, 10));
}

void testCrossSessionIsolation() {
    StreamWatermarkTable table;
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Fit, 7) ==
                  IntentAcceptStatus::Accepted);
    // Same numeric generation in another session is a different stream.
    CAPTRAW_CHECK(!table.shouldPublish(kSessionB, StreamKind::Fit, 7));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionB, StreamKind::Detail, 7));

    CAPTRAW_CHECK(table.acceptIntent(kSessionB, StreamKind::Fit, 7) ==
                  IntentAcceptStatus::Accepted);
    CAPTRAW_CHECK(table.shouldPublish(kSessionA, StreamKind::Fit, 7));
    CAPTRAW_CHECK(table.shouldPublish(kSessionB, StreamKind::Fit, 7));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionB, StreamKind::Detail, 7));
    CAPTRAW_CHECK(table.sessionCount() == 2);
    CAPTRAW_CHECK(table.streamCount() == 2);

    // Advancing B's fit does not publish/advance A's fit or either detail stream.
    CAPTRAW_CHECK(table.acceptIntent(kSessionB, StreamKind::Fit, 8) ==
                  IntentAcceptStatus::Accepted);
    CAPTRAW_CHECK(table.shouldPublish(kSessionB, StreamKind::Fit, 8));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionB, StreamKind::Fit, 7));
    CAPTRAW_CHECK(table.shouldPublish(kSessionA, StreamKind::Fit, 7));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, StreamKind::Fit, 8));

    // An older generation in B is still stale for B but never affects A.
    CAPTRAW_CHECK(table.acceptIntent(kSessionB, StreamKind::Fit, 5) ==
                  IntentAcceptStatus::Stale);
    CAPTRAW_CHECK(table.acceptIntent(kSessionB, StreamKind::Detail, 5) ==
                  IntentAcceptStatus::Accepted);
    CAPTRAW_CHECK(table.shouldPublish(kSessionB, StreamKind::Detail, 5));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, StreamKind::Detail, 5));
}

void testResetSessionAndClear() {
    StreamWatermarkTable table;
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Fit, 7) ==
                  IntentAcceptStatus::Accepted);
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Detail, 8) ==
                  IntentAcceptStatus::Accepted);
    CAPTRAW_CHECK(table.acceptIntent(kSessionB, StreamKind::Fit, 3) ==
                  IntentAcceptStatus::Accepted);

    CAPTRAW_CHECK(table.resetSession(kSessionA) == 2);
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, StreamKind::Fit, 7));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, StreamKind::Detail, 8));
    CAPTRAW_CHECK(table.shouldPublish(kSessionB, StreamKind::Fit, 3));
    CAPTRAW_CHECK(table.sessionCount() == 1);
    CAPTRAW_CHECK(table.streamCount() == 1);
    std::int64_t out = -5;
    CAPTRAW_CHECK(!table.watermark(kSessionA, StreamKind::Fit, out));
    CAPTRAW_CHECK(out == -5);

    CAPTRAW_CHECK(table.resetSession(kSessionA) == 0);
    CAPTRAW_CHECK(table.resetSession("") == 0);
    CAPTRAW_CHECK(table.resetSession(" \t\n") == 0);
    CAPTRAW_CHECK(table.resetSession(kSessionC) == 0);
    CAPTRAW_CHECK(table.shouldPublish(kSessionB, StreamKind::Fit, 3));

    // A reset session starts from scratch: an equal/older generation can be
    // accepted again as the first candidate of the new session lifetime.
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Fit, 7) ==
                  IntentAcceptStatus::Accepted);
    CAPTRAW_CHECK(table.shouldPublish(kSessionA, StreamKind::Fit, 7));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, StreamKind::Detail, 7));
    CAPTRAW_CHECK(table.resetSession(kSessionA) == 1);

    CAPTRAW_CHECK(table.acceptIntent(kSessionB, StreamKind::Detail, 4) ==
                  IntentAcceptStatus::Accepted);
    CAPTRAW_CHECK(table.streamCount() == 2);
    table.clear();
    CAPTRAW_CHECK(table.sessionCount() == 0);
    CAPTRAW_CHECK(table.streamCount() == 0);
    CAPTRAW_CHECK(!table.shouldPublish(kSessionB, StreamKind::Fit, 3));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionB, StreamKind::Detail, 4));
    CAPTRAW_CHECK(!table.watermark(kSessionB, StreamKind::Fit, out));
    // After clear, any valid generation is a first candidate again.
    CAPTRAW_CHECK(table.acceptIntent(kSessionB, StreamKind::Fit, 1) ==
                  IntentAcceptStatus::Accepted);
    CAPTRAW_CHECK(table.shouldPublish(kSessionB, StreamKind::Fit, 1));
}

void testInvalidArgumentsAreRejectedWithoutStateChange() {
    StreamWatermarkTable table;
    // Validation order: sessionId -> kind -> generation.
    CAPTRAW_CHECK(table.acceptIntent("", static_cast<StreamKind>(9), 0) ==
                  IntentAcceptStatus::InvalidSessionId);
    CAPTRAW_CHECK(table.acceptIntent(" \t\r\n\f\v", StreamKind::Fit, 1) ==
                  IntentAcceptStatus::InvalidSessionId);
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, static_cast<StreamKind>(9), 0) ==
                  IntentAcceptStatus::InvalidKind);
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Fit, 0) ==
                  IntentAcceptStatus::InvalidGeneration);
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Fit, -1) ==
                  IntentAcceptStatus::InvalidGeneration);
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Fit, kMaxGeneration + 1) ==
                  IntentAcceptStatus::InvalidGeneration);
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Detail,
                                     std::numeric_limits<std::int64_t>::min()) ==
                  IntentAcceptStatus::InvalidGeneration);
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Detail,
                                     std::numeric_limits<std::int64_t>::max()) ==
                  IntentAcceptStatus::InvalidGeneration);
    CAPTRAW_CHECK(table.sessionCount() == 0);
    CAPTRAW_CHECK(table.streamCount() == 0);

    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Fit, 7) ==
                  IntentAcceptStatus::Accepted);
    // Rejected candidates on other sessions/streams never create watermarks.
    CAPTRAW_CHECK(table.acceptIntent("", StreamKind::Fit, 100) ==
                  IntentAcceptStatus::InvalidSessionId);
    CAPTRAW_CHECK(table.acceptIntent("   ", StreamKind::Fit, 100) ==
                  IntentAcceptStatus::InvalidSessionId);
    CAPTRAW_CHECK(table.acceptIntent(kSessionB, StreamKind::Fit, 0) ==
                  IntentAcceptStatus::InvalidGeneration);
    CAPTRAW_CHECK(table.acceptIntent(kSessionB, StreamKind::Fit, -3) ==
                  IntentAcceptStatus::InvalidGeneration);
    CAPTRAW_CHECK(table.acceptIntent(kSessionB, StreamKind::Fit, kMaxGeneration + 1) ==
                  IntentAcceptStatus::InvalidGeneration);
    CAPTRAW_CHECK(table.acceptIntent(kSessionB, static_cast<StreamKind>(2), 3) ==
                  IntentAcceptStatus::InvalidKind);
    CAPTRAW_CHECK(table.sessionCount() == 1);
    CAPTRAW_CHECK(table.streamCount() == 1);
    CAPTRAW_CHECK(table.shouldPublish(kSessionA, StreamKind::Fit, 7));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionB, StreamKind::Fit, 3));

    // shouldPublish / watermark reject invalid input by returning false.
    CAPTRAW_CHECK(!table.shouldPublish("", StreamKind::Fit, 7));
    CAPTRAW_CHECK(!table.shouldPublish("  ", StreamKind::Fit, 7));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, static_cast<StreamKind>(9), 7));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, StreamKind::Fit, 0));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, StreamKind::Fit, -7));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, StreamKind::Fit, kMaxGeneration + 1));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, StreamKind::Detail, 7));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionC, StreamKind::Fit, 7));
    CAPTRAW_CHECK(table.shouldPublish(kSessionA, StreamKind::Fit, 7));

    std::int64_t out = 123;
    CAPTRAW_CHECK(!table.watermark("", StreamKind::Fit, out));
    CAPTRAW_CHECK(!table.watermark(kSessionA, static_cast<StreamKind>(9), out));
    CAPTRAW_CHECK(!table.watermark(kSessionB, StreamKind::Fit, out));
    CAPTRAW_CHECK(!table.watermark(kSessionA, StreamKind::Detail, out));
    CAPTRAW_CHECK(out == 123);
}

void testGenerationBoundaries() {
    StreamWatermarkTable table;
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Fit, kMaxGeneration) ==
                  IntentAcceptStatus::Accepted);
    CAPTRAW_CHECK(table.shouldPublish(kSessionA, StreamKind::Fit, kMaxGeneration));
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Fit, kMaxGeneration) ==
                  IntentAcceptStatus::Stale);
    CAPTRAW_CHECK(table.acceptIntent(kSessionA, StreamKind::Fit, kMaxGeneration + 1) ==
                  IntentAcceptStatus::InvalidGeneration);
    CAPTRAW_CHECK(table.shouldPublish(kSessionA, StreamKind::Fit, kMaxGeneration));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionA, StreamKind::Fit, kMaxGeneration + 1));

    // Generation 1 is valid only as the first accepted value of a stream.
    CAPTRAW_CHECK(table.acceptIntent(kSessionB, StreamKind::Detail, 1) ==
                  IntentAcceptStatus::Accepted);
    CAPTRAW_CHECK(table.shouldPublish(kSessionB, StreamKind::Detail, 1));
    CAPTRAW_CHECK(table.acceptIntent(kSessionB, StreamKind::Detail, 2) ==
                  IntentAcceptStatus::Accepted);
    CAPTRAW_CHECK(table.acceptIntent(kSessionB, StreamKind::Detail, 1) ==
                  IntentAcceptStatus::Stale);
    CAPTRAW_CHECK(table.shouldPublish(kSessionB, StreamKind::Detail, 2));
    CAPTRAW_CHECK(!table.shouldPublish(kSessionB, StreamKind::Detail, 1));
}

}  // namespace

int main() {
    testFirstAcceptAndPublishRule();
    testFitAndDetailPublishIndependently();
    testSameStreamRejectsOldAndEqualGenerations();
    testSameGenerationForBothStreamsOfOneEdit();
    testCrossSessionIsolation();
    testResetSessionAndClear();
    testInvalidArgumentsAreRejectedWithoutStateChange();
    testGenerationBoundaries();
    return captraw::protocol::test::summary("captraw_protocol_stream_watermarks");
}
