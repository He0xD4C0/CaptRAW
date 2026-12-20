// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/rpc/jsonl_transport.hpp"

#include "captraw/rpc/core_control_plane.hpp"
#include "captraw/rpc/terminal_bridge.hpp"
#include "captraw/rpc/terminal_codec.hpp"

#include "test_support.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <sstream>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace {

using captraw::protocol::LeaseAttachment;
using captraw::protocol::LeaseReadStatus;
using captraw::protocol::LeaseRole;
using captraw::protocol::SessionOpenStatus;
using captraw::protocol::StreamKind;
using captraw::protocol::TerminalSubmission;
using captraw::rpc::CoreControlPlane;
using captraw::rpc::decodeRenderTerminalV2;
using captraw::rpc::FrameColorSpaceV2;
using captraw::rpc::FrameEncodingV2;
using captraw::rpc::JsonlLineReader;
using captraw::rpc::JsonlReadResult;
using captraw::rpc::JsonlReadStatus;
using captraw::rpc::kDefaultMaxJsonLineBytes;
using captraw::rpc::RenderTerminalV2;
using captraw::rpc::TerminalBridgeResult;
using captraw::rpc::TerminalBridgeStatus;
using captraw::rpc::TerminalEventMetadata;
using captraw::rpc::TerminalLeaseLayout;
using captraw::rpc::writeJsonlLine;

[[nodiscard]] nlohmann::json parse(const std::string& text) {
    return nlohmann::json::parse(text);
}

[[nodiscard]] std::string intentLine(const char* id, const std::string& session,
                                     long long generation) {
    return nlohmann::json{
        {"id", id},
        {"method", "render.intent"},
        {"params", {{"sessionId", session},
                    {"generation", generation},
                    {"adjustments", {{"exposure", 0.5}}},
                    {"view", {{"kind", "fit"}}},
                    {"displayColorSpace", "srgb"}}}}.dump();
}

[[nodiscard]] std::string ackLine(const char* id, const std::string& leaseId,
                                  const std::string& session, long long generation) {
    return nlohmann::json{
        {"id", id},
        {"method", "frame.ack"},
        {"params", {{"leaseId", leaseId},
                    {"sessionId", session},
                    {"generation", generation}}}}
        .dump();
}

void testReadFramingAndBounds() {
    JsonlLineReader defaultReader;
    CAPTRAW_CHECK(defaultReader.maxLineBytes() == kDefaultMaxJsonLineBytes);
    CAPTRAW_CHECK(kDefaultMaxJsonLineBytes == 16u * 1024u * 1024u);

    JsonlLineReader reader(8);
    CAPTRAW_CHECK(reader.maxLineBytes() == 8);
    std::istringstream input("abc\n12345678\n123456789\nnext\n\r\nlast");
    JsonlReadResult result = reader.readLine(input);
    CAPTRAW_CHECK(result.status == JsonlReadStatus::Line);
    CAPTRAW_CHECK(result.line == "abc");
    CAPTRAW_CHECK(result.lineBytes == 3);
    result = reader.readLine(input);
    CAPTRAW_CHECK(result.status == JsonlReadStatus::Line);
    CAPTRAW_CHECK(result.line == "12345678");
    CAPTRAW_CHECK(result.lineBytes == 8);
    result = reader.readLine(input);
    CAPTRAW_CHECK(result.status == JsonlReadStatus::TooLong);
    CAPTRAW_CHECK(result.line.empty());
    CAPTRAW_CHECK(result.lineBytes == 9);
    result = reader.readLine(input);
    CAPTRAW_CHECK(result.status == JsonlReadStatus::Line);
    CAPTRAW_CHECK(result.line == "next");
    result = reader.readLine(input);
    CAPTRAW_CHECK(result.status == JsonlReadStatus::Line);
    CAPTRAW_CHECK(result.line == "\r");
    CAPTRAW_CHECK(result.lineBytes == 1);
    result = reader.readLine(input);
    CAPTRAW_CHECK(result.status == JsonlReadStatus::Unterminated);
    CAPTRAW_CHECK(result.line.empty());
    CAPTRAW_CHECK(result.lineBytes == 4);
    result = reader.readLine(input);
    CAPTRAW_CHECK(result.status == JsonlReadStatus::Eof);
    CAPTRAW_CHECK(result.line.empty());
    CAPTRAW_CHECK(result.lineBytes == 0);

    std::istringstream blanks("\n\n");
    JsonlLineReader blankReader;
    JsonlReadResult blank = blankReader.readLine(blanks);
    CAPTRAW_CHECK(blank.status == JsonlReadStatus::Line);
    CAPTRAW_CHECK(blank.line.empty());
    CAPTRAW_CHECK(blank.lineBytes == 0);
    blank = blankReader.readLine(blanks);
    CAPTRAW_CHECK(blank.status == JsonlReadStatus::Line);
    CAPTRAW_CHECK(blank.line.empty());
    CAPTRAW_CHECK(blankReader.readLine(blanks).status == JsonlReadStatus::Eof);

    std::istringstream failbitOnly("pending\n");
    failbitOnly.setstate(std::ios::failbit);
    JsonlLineReader pendingReader;
    result = pendingReader.readLine(failbitOnly);
    CAPTRAW_CHECK(result.status == JsonlReadStatus::IoError);
    CAPTRAW_CHECK(result.line.empty());
    CAPTRAW_CHECK(result.lineBytes == 0);
    failbitOnly.clear();
    result = pendingReader.readLine(failbitOnly);
    CAPTRAW_CHECK(result.status == JsonlReadStatus::Line);
    CAPTRAW_CHECK(result.line == "pending");
    CAPTRAW_CHECK(result.lineBytes == 7);

    std::istringstream overlongTail("abcd", std::ios::in | std::ios::binary);
    JsonlLineReader tiny(3);
    result = tiny.readLine(overlongTail);
    CAPTRAW_CHECK(result.status == JsonlReadStatus::TooLong);
    CAPTRAW_CHECK(result.line.empty());
    CAPTRAW_CHECK(result.lineBytes == 4);

    std::istringstream embedded(std::string("a\0b\n", 4), std::ios::in | std::ios::binary);
    JsonlLineReader lenient(16);
    result = lenient.readLine(embedded);
    CAPTRAW_CHECK(result.status == JsonlReadStatus::Line);
    CAPTRAW_CHECK(result.line.size() == 3);
    CAPTRAW_CHECK(result.line[1] == '\0');
    CAPTRAW_CHECK(result.lineBytes == 3);
}

void testWriteFraming() {
    std::ostringstream output;
    CAPTRAW_CHECK(writeJsonlLine(output, "one"));
    CAPTRAW_CHECK(writeJsonlLine(output, ""));
    CAPTRAW_CHECK(writeJsonlLine(output, "two"));
    CAPTRAW_CHECK(output.str() == "one\n\ntwo\n");
    CAPTRAW_CHECK(!writeJsonlLine(output, "bad\nline"));
    CAPTRAW_CHECK(!writeJsonlLine(output, "bad\rline"));
    CAPTRAW_CHECK(output.str() == "one\n\ntwo\n");

    std::ostringstream failed;
    failed.setstate(std::ios::badbit);
    CAPTRAW_CHECK(!writeJsonlLine(failed, "x"));
}

[[nodiscard]] TerminalSubmission submissionFor(const std::string& session,
                                               long long generation) {
    TerminalSubmission submission;
    submission.sessionId = session;
    submission.kind = StreamKind::Fit;
    submission.generation = generation;
    LeaseAttachment base;
    base.role = LeaseRole::Base;
    base.payload = {1, 2, 3, 255, 5, 6, 7, 255};
    submission.attachments.push_back(std::move(base));
    return submission;
}

[[nodiscard]] TerminalLeaseLayout layoutFor() {
    TerminalLeaseLayout layout;
    layout.x = 0;
    layout.y = 0;
    layout.width = 2;
    layout.height = 1;
    layout.rowBytes = 8;
    layout.encoding = FrameEncodingV2::Rgba8;
    layout.colorSpace = FrameColorSpaceV2::Srgb;
    return layout;
}

[[nodiscard]] TerminalEventMetadata metaFor() {
    TerminalEventMetadata metadata;
    metadata.jobId = "stream-job";
    metadata.fullWidth = 2;
    metadata.fullHeight = 1;
    return metadata;
}

void testControlPlaneOverStreams() {
    CoreControlPlane plane;
    CAPTRAW_CHECK(plane.openSession("s-stream") == SessionOpenStatus::Opened);
    std::istringstream intake(intentLine("stream-intent", "s-stream", 7) + "\n"
                              + "not json\n"
                              + "\n");
    std::ostringstream output;
    JsonlLineReader reader;
    JsonlReadResult line = reader.readLine(intake);
    CAPTRAW_CHECK(line.status == JsonlReadStatus::Line);
    const std::string intentResponse = plane.handleLine(line.line);
    CAPTRAW_CHECK(writeJsonlLine(output, intentResponse));

    line = reader.readLine(intake);
    CAPTRAW_CHECK(line.status == JsonlReadStatus::Line);
    const std::string badResponse = plane.handleLine(line.line);
    CAPTRAW_CHECK(writeJsonlLine(output, badResponse));
    line = reader.readLine(intake);
    CAPTRAW_CHECK(line.status == JsonlReadStatus::Line);
    const std::string blankResponse = plane.handleLine(line.line);
    CAPTRAW_CHECK(writeJsonlLine(output, blankResponse));
    CAPTRAW_CHECK(reader.readLine(intake).status == JsonlReadStatus::Eof);
    CAPTRAW_CHECK(!parse(intentResponse).contains("error"));
    CAPTRAW_CHECK(parse(badResponse).at("error").at("code") == "parse_error");
    CAPTRAW_CHECK(parse(blankResponse).at("error").at("code") == "parse_error");

    const TerminalBridgeResult published = plane.publishTerminal(
        submissionFor("s-stream", 7), {layoutFor()}, metaFor());
    CAPTRAW_CHECK(published.status == TerminalBridgeStatus::Published);
    CAPTRAW_CHECK(published.event.has_value() && published.event->leases.size() == 1);
    if (!published.event.has_value() || published.event->leases.size() != 1 ||
        !published.eventLine.has_value()) {
        return;
    }
    const std::string leaseId = published.event->leases[0].leaseId;
    CAPTRAW_CHECK(writeJsonlLine(output, *published.eventLine));
    CAPTRAW_CHECK(plane.readLease(leaseId).status == LeaseReadStatus::Ok);

    std::istringstream ackInput(ackLine("stream-ack", leaseId, "s-stream", 7) + "\n");
    line = reader.readLine(ackInput);
    CAPTRAW_CHECK(line.status == JsonlReadStatus::Line);
    CAPTRAW_CHECK(writeJsonlLine(output, plane.handleLine(line.line)));

    const std::string transcript = output.str();
    CAPTRAW_CHECK(transcript.back() == '\n');
    std::istringstream lines(transcript);
    std::vector<std::string> responses;
    std::string framed;
    while (std::getline(lines, framed)) {
        CAPTRAW_CHECK(!framed.empty());
        CAPTRAW_CHECK(framed.find('\r') == std::string::npos);
        responses.push_back(framed);
    }
    CAPTRAW_CHECK(responses.size() == 5);
    if (responses.size() != 5) {
        return;
    }
    CAPTRAW_CHECK(parse(responses[0]).at("id") == "stream-intent");
    CAPTRAW_CHECK(parse(responses[1]).at("error").at("code") == "parse_error");
    CAPTRAW_CHECK(parse(responses[2]).at("error").at("code") == "parse_error");
    const nlohmann::json eventJson = parse(responses[3]);
    CAPTRAW_CHECK(eventJson.at("event") == "render.terminal");
    CAPTRAW_CHECK(eventJson.at("leases").at(0).at("leaseId") == leaseId);
    CAPTRAW_CHECK(std::holds_alternative<RenderTerminalV2>(decodeRenderTerminalV2(eventJson)));
    CAPTRAW_CHECK(parse(responses[4]).at("result").at("acknowledged") == true);
    CAPTRAW_CHECK(plane.readLease(leaseId).status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(plane.metrics().liveCount == 0);
}

void testTooLongDrainAndRecovery() {
    CoreControlPlane plane;
    CAPTRAW_CHECK(plane.openSession("s-drain") == SessionOpenStatus::Opened);
    JsonlLineReader reader(512);
    std::ostringstream output;
    // A syntactically valid (whitespace-padded) intent line that exceeds the
    // bound must not reach the dispatcher or advance the watermark.
    const std::string longValid =
        intentLine("too-long", "s-drain", 99) + std::string(600, ' ');
    std::istringstream input(longValid + "\n"
                             + intentLine("after-long", "s-drain", 1) + "\n");
    JsonlReadResult result = reader.readLine(input);
    CAPTRAW_CHECK(result.status == JsonlReadStatus::TooLong);
    CAPTRAW_CHECK(result.line.empty());
    CAPTRAW_CHECK(result.lineBytes == longValid.size());
    CAPTRAW_CHECK(plane.metrics().added == 0);
    CAPTRAW_CHECK(!plane.coordinator().shouldPublish("s-drain", StreamKind::Fit, 99));
    result = reader.readLine(input);
    CAPTRAW_CHECK(result.status == JsonlReadStatus::Line);
    const std::string response = plane.handleLine(result.line);
    CAPTRAW_CHECK(writeJsonlLine(output, response));
    CAPTRAW_CHECK(parse(output.str()).at("id") == "after-long");
    CAPTRAW_CHECK(!parse(output.str()).contains("error"));
    CAPTRAW_CHECK(plane.coordinator().shouldPublish("s-drain", StreamKind::Fit, 1));
}

} // namespace

int main() {
    testReadFramingAndBounds();
    testWriteFraming();
    testControlPlaneOverStreams();
    testTooLongDrainAndRecovery();
    return captraw::rpc::test::summary("captraw_rpc_jsonl_transport");
}
