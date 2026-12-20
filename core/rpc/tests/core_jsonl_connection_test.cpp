// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/rpc/core_jsonl_connection.hpp"

#include "captraw/rpc/terminal_bridge.hpp"
#include "captraw/rpc/terminal_codec.hpp"

#include "test_support.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <sstream>
#include <streambuf>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace {

class ToggleOutputBuf : public std::streambuf {
public:
    std::string bytes;
    bool fail = false;

protected:
    int_type overflow(int_type ch) override {
        if (fail) return traits_type::eof();
        if (!traits_type::eq_int_type(ch, traits_type::eof())) {
            bytes.push_back(static_cast<char>(traits_type::to_char_type(ch)));
        }
        return ch;
    }
    std::streamsize xsputn(const char* data, std::streamsize size) override {
        if (fail) return 0;
        bytes.append(data, static_cast<std::size_t>(size));
        return size;
    }
    int sync() override { return fail ? -1 : 0; }
};

using captraw::protocol::LeaseAttachment;
using captraw::protocol::LeaseReadStatus;
using captraw::protocol::LeaseRole;
using captraw::protocol::SessionOpenStatus;
using captraw::protocol::StreamKind;
using captraw::protocol::TerminalSubmission;
using captraw::rpc::AcceptedIntentResponse;
using captraw::rpc::CoreControlPlane;
using captraw::rpc::CoreJsonlConnection;
using captraw::rpc::decodeRenderTerminalV2;
using captraw::rpc::FrameColorSpaceV2;
using captraw::rpc::FrameEncodingV2;
using captraw::rpc::JsonlConnectionStatus;
using captraw::rpc::JsonlStepResult;
using captraw::rpc::RenderTerminalV2;
using captraw::rpc::TerminalBridgeResult;
using captraw::rpc::TerminalEventMetadata;
using captraw::rpc::TerminalLeaseLayout;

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
                    {"adjustments", {{"exposure", 0.4}}},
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

[[nodiscard]] TerminalSubmission submissionFor(const std::string& session,
                                               long long generation) {
    TerminalSubmission submission;
    submission.sessionId = session;
    submission.kind = StreamKind::Fit;
    submission.generation = generation;
    LeaseAttachment base;
    base.role = LeaseRole::Base;
    base.payload = {9, 8, 7, 255, 6, 5, 4, 255};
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
    metadata.jobId = "conn-job";
    metadata.fullWidth = 2;
    metadata.fullHeight = 1;
    return metadata;
}

void testRequestEventAckCycle() {
    CoreControlPlane plane;
    CAPTRAW_CHECK(plane.openSession("session-conn") == SessionOpenStatus::Opened);
    std::stringstream input;
    std::ostringstream output;
    input << intentLine("conn-intent", "session-conn", 3) << "\n";
    CoreJsonlConnection connection(plane, input, output);

    AcceptedIntentResponse context;
    context.artProfile = "Connection Rendered";
    JsonlStepResult step = connection.serveNextLine(&context);
    CAPTRAW_CHECK(step.status == JsonlConnectionStatus::ResponseWritten);
    CAPTRAW_CHECK(step.lineBytes == intentLine("conn-intent", "session-conn", 3).size());
    const std::string firstOutput = output.str();
    CAPTRAW_CHECK(!firstOutput.empty() && firstOutput.back() == '\n');
    CAPTRAW_CHECK(firstOutput.find('\r') == std::string::npos);
    const nlohmann::json firstJson = parse(firstOutput);
    CAPTRAW_CHECK(firstJson.at("id") == "conn-intent");
    CAPTRAW_CHECK(firstJson.at("result").at("artProfile") == "Connection Rendered");
    CAPTRAW_CHECK(plane.coordinator().shouldPublish("session-conn", StreamKind::Fit, 3));

    const TerminalBridgeResult published = plane.publishTerminal(
        submissionFor("session-conn", 3), {layoutFor()}, metaFor());
    CAPTRAW_CHECK(published.event.has_value() && published.event->leases.size() == 1);
    if (!published.event.has_value() || published.event->leases.size() != 1 ||
        !published.eventLine.has_value()) {
        return;
    }
    const std::string leaseId = published.event->leases[0].leaseId;
    CAPTRAW_CHECK(connection.writeEvent(*published.eventLine));
    CAPTRAW_CHECK(!connection.writeEvent(*published.eventLine + "\nextra"));
    CAPTRAW_CHECK(plane.readLease(leaseId).status == LeaseReadStatus::Ok);

    input.clear();
    input.seekp(0, std::ios::end);
    input << ackLine("conn-ack", leaseId, "session-conn", 3) << "\n";
    step = connection.serveNextLine();
    CAPTRAW_CHECK(step.status == JsonlConnectionStatus::ResponseWritten);
    const std::string transcript = output.str();
    std::istringstream lines(transcript);
    std::vector<std::string> framed;
    std::string line;
    while (std::getline(lines, line)) {
        framed.push_back(line);
    }
    CAPTRAW_CHECK(framed.size() == 3);
    if (framed.size() != 3) {
        return;
    }
    const nlohmann::json eventJson = parse(framed[1]);
    CAPTRAW_CHECK(eventJson.at("event") == "render.terminal");
    CAPTRAW_CHECK(eventJson.at("leases").at(0).at("leaseId") == leaseId);
    CAPTRAW_CHECK(std::holds_alternative<RenderTerminalV2>(decodeRenderTerminalV2(eventJson)));
    const nlohmann::json ackJson = parse(framed[2]);
    CAPTRAW_CHECK(ackJson.at("id") == "conn-ack");
    CAPTRAW_CHECK(ackJson.at("result").at("acknowledged") == true);
    CAPTRAW_CHECK(plane.readLease(leaseId).status == LeaseReadStatus::NotFound);
    CAPTRAW_CHECK(plane.metrics().liveCount == 0);

    step = connection.serveNextLine();
    CAPTRAW_CHECK(step.status == JsonlConnectionStatus::Eof);
    CAPTRAW_CHECK(step.lineBytes == 0);
    const std::string afterEof = output.str();
    CAPTRAW_CHECK(afterEof == transcript);
}

void testTooLongAndRecovery() {
    CoreControlPlane plane;
    CAPTRAW_CHECK(plane.openSession("session-long") == SessionOpenStatus::Opened);
    const std::string unknown = R"({"id":"u","method":"unknown","params":{}})";
    const std::string longLine =
        intentLine("long-intent", "session-long", 99) + std::string(600, ' ');
    std::istringstream input(longLine + "\n" + unknown + "\n");
    std::ostringstream output;
    CoreJsonlConnection connection(plane, input, output, 512);
    JsonlStepResult step = connection.serveNextLine();
    CAPTRAW_CHECK(step.status == JsonlConnectionStatus::TooLongRejected);
    CAPTRAW_CHECK(step.lineBytes == longLine.size());
    const std::string firstLine = output.str();
    CAPTRAW_CHECK(!firstLine.empty() && firstLine.back() == '\n');
    const nlohmann::json first = parse(firstLine);
    CAPTRAW_CHECK(first.at("id").is_null());
    CAPTRAW_CHECK(first.at("error").at("code") == "parse_error");
    CAPTRAW_CHECK(first.at("error").at("message") == "request line exceeds maximum length");
    CAPTRAW_CHECK(plane.metrics().added == 0);
    CAPTRAW_CHECK(!plane.coordinator().shouldPublish("session-long", StreamKind::Fit, 99));
    step = connection.serveNextLine();
    CAPTRAW_CHECK(step.status == JsonlConnectionStatus::ResponseWritten);
    CAPTRAW_CHECK(step.lineBytes == unknown.size());
    const std::string all = output.str();
    CAPTRAW_CHECK(all.size() > firstLine.size());
    const nlohmann::json second = parse(all.substr(firstLine.size()));
    CAPTRAW_CHECK(second.at("id") == "u");
    CAPTRAW_CHECK(second.at("error").at("code") == "unknown_method");
    step = connection.serveNextLine();
    CAPTRAW_CHECK(step.status == JsonlConnectionStatus::Eof);
    CAPTRAW_CHECK(output.str() == all);
}

void testTruncatedAndIoFailures() {
    CoreControlPlane plane;
    std::istringstream truncated("{\"id\":");
    std::ostringstream output;
    CoreJsonlConnection connection(plane, truncated, output);
    JsonlStepResult step = connection.serveNextLine();
    CAPTRAW_CHECK(step.status == JsonlConnectionStatus::Unterminated);
    CAPTRAW_CHECK(step.lineBytes == 6);
    CAPTRAW_CHECK(output.str().empty());
    CAPTRAW_CHECK(plane.metrics().added == 0);
    step = connection.serveNextLine();
    CAPTRAW_CHECK(step.status == JsonlConnectionStatus::Eof);

    std::istringstream badInput;
    badInput.setstate(std::ios::badbit);
    std::ostringstream out2;
    CoreJsonlConnection badConnection(plane, badInput, out2);
    step = badConnection.serveNextLine();
    CAPTRAW_CHECK(step.status == JsonlConnectionStatus::IoError);
    CAPTRAW_CHECK(out2.str().empty());
}

void testFailBitOnlyIsIoError() {
    CoreControlPlane plane;
    CAPTRAW_CHECK(plane.openSession("session-fail") == SessionOpenStatus::Opened);
    std::istringstream input(intentLine("fail-intent", "session-fail", 1) + "\n");
    input.setstate(std::ios::failbit);
    std::ostringstream output;
    CoreJsonlConnection connection(plane, input, output);
    JsonlStepResult step = connection.serveNextLine();
    CAPTRAW_CHECK(step.status == JsonlConnectionStatus::IoError);
    CAPTRAW_CHECK(step.lineBytes == 0);
    CAPTRAW_CHECK(output.str().empty());
    CAPTRAW_CHECK(!plane.coordinator().shouldPublish("session-fail", StreamKind::Fit, 1));
    input.clear();
    step = connection.serveNextLine();
    CAPTRAW_CHECK(step.status == JsonlConnectionStatus::ResponseWritten);
    CAPTRAW_CHECK(plane.coordinator().shouldPublish("session-fail", StreamKind::Fit, 1));
    CAPTRAW_CHECK(parse(output.str()).at("id") == "fail-intent");
}

void testWriteFailureAndEmptyLines() {
    CoreControlPlane plane;
    CAPTRAW_CHECK(plane.openSession("session-w") == SessionOpenStatus::Opened);
    std::istringstream emptyInput("\n" + intentLine("w-intent", "session-w", 1) + "\n");
    std::ostringstream output;
    CoreJsonlConnection connection(plane, emptyInput, output, 512);
    JsonlStepResult step = connection.serveNextLine();
    CAPTRAW_CHECK(step.status == JsonlConnectionStatus::ResponseWritten);
    CAPTRAW_CHECK(step.lineBytes == 0);
    CAPTRAW_CHECK(parse(output.str()).at("error").at("code") == "parse_error");
    CAPTRAW_CHECK(plane.metrics().added == 0);
    step = connection.serveNextLine();
    CAPTRAW_CHECK(step.status == JsonlConnectionStatus::ResponseWritten);
    CAPTRAW_CHECK(plane.coordinator().shouldPublish("session-w", StreamKind::Fit, 1));

    std::ostringstream failing;
    failing.setstate(std::ios::badbit);
    std::istringstream retryInput(intentLine("w-intent2", "session-w", 2) + "\n");
    CoreJsonlConnection failingConnection(plane, retryInput, failing);
    step = failingConnection.serveNextLine();
    CAPTRAW_CHECK(step.status == JsonlConnectionStatus::WriteFailed);
    CAPTRAW_CHECK(plane.coordinator().shouldPublish("session-w", StreamKind::Fit, 2));
    CAPTRAW_CHECK(!failingConnection.writeEvent("{}"));
}

void testRenderSupersededFlush() {
    CoreControlPlane plane;
    CAPTRAW_CHECK(plane.openSession("session-flush") == SessionOpenStatus::Opened);
    std::stringstream input;
    std::ostringstream output;
    input << intentLine("flush-1", "session-flush", 1) << "\n"
          << intentLine("flush-2", "session-flush", 2) << "\n";
    CoreJsonlConnection connection(plane, input, output);
    CAPTRAW_CHECK(connection.flushRenderEvents().eventsWritten == 0u);

    JsonlStepResult step = connection.serveNextLine();
    CAPTRAW_CHECK(step.status == JsonlConnectionStatus::ResponseWritten);
    captraw::protocol::RenderJob running;
    CAPTRAW_CHECK(plane.jobScheduler().acquireNext(running) ==
                  captraw::protocol::JobAcquireStatus::Started);
    CAPTRAW_CHECK(running.generation == 1);
    CAPTRAW_CHECK(connection.flushRenderEvents().eventsWritten == 0u);

    // Accepting generation 2 while generation 1 is running queues one
    // render.superseded event; serveNextLine still writes only its response.
    step = connection.serveNextLine();
    CAPTRAW_CHECK(step.status == JsonlConnectionStatus::ResponseWritten);
    const std::string beforeFlush = output.str();
    CAPTRAW_CHECK(std::count(beforeFlush.begin(), beforeFlush.end(), '\n') == 2);
    CAPTRAW_CHECK(plane.jobScheduler().cancelRequested(running.id));
    const captraw::rpc::JsonlEventFlushResult flushed =
        connection.flushRenderEvents();
    CAPTRAW_CHECK(!flushed.writeFailed && flushed.eventsWritten == 1u);
    CAPTRAW_CHECK(connection.flushRenderEvents().eventsWritten == 0u);

    const std::string transcript = output.str();
    CAPTRAW_CHECK(transcript.find('\r') == std::string::npos);
    std::istringstream lines(transcript);
    std::vector<std::string> framed;
    std::string line;
    while (std::getline(lines, line)) {
        framed.push_back(line);
    }
    CAPTRAW_CHECK(framed.size() == 3u);
    if (framed.size() != 3u) {
        return;
    }
    CAPTRAW_CHECK(parse(framed[0]).at("id") == "flush-1");
    CAPTRAW_CHECK(parse(framed[1]).at("id") == "flush-2");
    const nlohmann::json event = parse(framed[2]);
    CAPTRAW_CHECK(event.at("event") == "render.superseded");
    CAPTRAW_CHECK(event.at("sessionId") == "session-flush");
    CAPTRAW_CHECK(event.at("generation") == 1);
    CAPTRAW_CHECK(event.at("supersededBy") == 2);
    CAPTRAW_CHECK(event.at("kind") == "fit");
    CAPTRAW_CHECK(event.at("jobId") ==
                  "core-job-" + std::to_string(running.id));
    CAPTRAW_CHECK(std::holds_alternative<captraw::rpc::RenderSupersededV2>(
        captraw::rpc::decodeRenderSupersededV2(event)));

    CAPTRAW_CHECK(plane.jobScheduler().acknowledgeCancel(running.id) ==
                  captraw::protocol::JobAckStatus::Acknowledged);
    captraw::protocol::RenderJob next;
    CAPTRAW_CHECK(plane.jobScheduler().acquireNext(next) ==
                  captraw::protocol::JobAcquireStatus::Started);
    CAPTRAW_CHECK(next.generation == 2);
    CAPTRAW_CHECK(plane.jobScheduler().completeJob(next.id) ==
                  captraw::protocol::JobCompleteStatus::Completed);
}

void testServeNextLineAndFlushEvents() {
    CoreControlPlane plane;
    CAPTRAW_CHECK(plane.openSession("session-auto") == SessionOpenStatus::Opened);
    std::stringstream input;
    std::ostringstream output;
    input << intentLine("auto-1", "session-auto", 1) << "\n"
          << intentLine("auto-2", "session-auto", 2) << "\n";
    CoreJsonlConnection connection(plane, input, output);
    std::size_t events = 99u;
    JsonlStepResult step = connection.serveNextLineAndFlushEvents(nullptr, &events);
    CAPTRAW_CHECK(step.status == JsonlConnectionStatus::ResponseWritten);
    CAPTRAW_CHECK(events == 0u);
    CAPTRAW_CHECK(plane.jobScheduler().queuedCount() == 1u);
    captraw::protocol::RenderJob running;
    CAPTRAW_CHECK(plane.jobScheduler().acquireNext(running) ==
                  captraw::protocol::JobAcquireStatus::Started);
    CAPTRAW_CHECK(running.generation == 1);
    events = 99u;
    step = connection.serveNextLineAndFlushEvents(nullptr, &events);
    CAPTRAW_CHECK(step.status == JsonlConnectionStatus::ResponseWritten);
    CAPTRAW_CHECK(events == 1u);
    const std::string transcript = output.str();
    CAPTRAW_CHECK(transcript.find('\r') == std::string::npos);
    std::istringstream lines(transcript);
    std::vector<std::string> framed;
    std::string line;
    while (std::getline(lines, line)) framed.push_back(line);
    CAPTRAW_CHECK(framed.size() == 3u);
    if (framed.size() == 3u) {
        CAPTRAW_CHECK(parse(framed[0]).at("id") == "auto-1");
        CAPTRAW_CHECK(parse(framed[1]).at("id") == "auto-2");
        const nlohmann::json event = parse(framed[2]);
        CAPTRAW_CHECK(event.at("event") == "render.superseded");
        CAPTRAW_CHECK(event.at("generation") == 1);
        CAPTRAW_CHECK(event.at("supersededBy") == 2);
        CAPTRAW_CHECK(event.at("jobId") ==
                      "core-job-" + std::to_string(running.id));
        CAPTRAW_CHECK(std::holds_alternative<captraw::rpc::RenderSupersededV2>(
            captraw::rpc::decodeRenderSupersededV2(event)));
    }
    CAPTRAW_CHECK(plane.jobScheduler().acknowledgeCancel(running.id) ==
                  captraw::protocol::JobAckStatus::Acknowledged);
    captraw::protocol::RenderJob next;
    CAPTRAW_CHECK(plane.jobScheduler().acquireNext(next) ==
                  captraw::protocol::JobAcquireStatus::Started);
    CAPTRAW_CHECK(plane.jobScheduler().completeJob(next.id) ==
                  captraw::protocol::JobCompleteStatus::Completed);
    events = 99u;
    step = connection.serveNextLineAndFlushEvents(nullptr, &events);
    CAPTRAW_CHECK(step.status == JsonlConnectionStatus::Eof);
    CAPTRAW_CHECK(events == 0u);
}

void testEventWriteFailureRetainsDeferredTail() {
    CoreControlPlane plane(1u);
    auto& scheduler = plane.jobScheduler();
    CAPTRAW_CHECK(plane.openSession("s") == SessionOpenStatus::Opened);
    CAPTRAW_CHECK(!parse(plane.handleLine(intentLine("d1", "s", 1))).contains("error"));
    captraw::protocol::RenderJob running;
    CAPTRAW_CHECK(scheduler.acquireNext(running) ==
                  captraw::protocol::JobAcquireStatus::Started);
    for (long long generation = 2; generation <= 4; ++generation) {
        CAPTRAW_CHECK(!parse(plane.handleLine(
            intentLine("dx", "s", generation))).contains("error"));
        CAPTRAW_CHECK(plane.pendingRenderEventCount() ==
                      static_cast<std::size_t>(generation - 1));
        if (generation < 4) {
            CAPTRAW_CHECK(scheduler.acknowledgeCancel(running.id) ==
                          captraw::protocol::JobAckStatus::Acknowledged);
            CAPTRAW_CHECK(scheduler.acquireNext(running) ==
                          captraw::protocol::JobAcquireStatus::Started);
            CAPTRAW_CHECK(running.generation == generation);
        }
    }
    ToggleOutputBuf buffer;
    std::ostream output(&buffer);
    std::istringstream input;
    CoreJsonlConnection connection(plane, input, output);
    CAPTRAW_CHECK(connection.deferredRenderEventCount() == 0u);
    buffer.fail = true;
    const auto failed = connection.flushRenderEvents();
    CAPTRAW_CHECK(failed.writeFailed && failed.eventsWritten == 0u);
    // The failing first line is dropped; the two unwritten lines are kept.
    CAPTRAW_CHECK(connection.deferredRenderEventCount() == 2u);
    CAPTRAW_CHECK(plane.pendingRenderEventCount() == 0u);
    CAPTRAW_CHECK(buffer.bytes.empty());

    buffer.fail = false;
    output.clear();
    const auto recovered = connection.flushRenderEvents();
    CAPTRAW_CHECK(!recovered.writeFailed && recovered.eventsWritten == 2u);
    CAPTRAW_CHECK(connection.deferredRenderEventCount() == 0u);
    CAPTRAW_CHECK(buffer.bytes.find('\r') == std::string::npos);
    std::istringstream lines(buffer.bytes);
    std::vector<std::string> framed;
    std::string line;
    while (std::getline(lines, line)) framed.push_back(line);
    CAPTRAW_CHECK(framed.size() == 2u);
    if (framed.size() == 2u) {
        const auto first = parse(framed[0]);
        const auto second = parse(framed[1]);
        CAPTRAW_CHECK(first.at("event") == "render.superseded");
        CAPTRAW_CHECK(first.at("generation") == 2);
        CAPTRAW_CHECK(first.at("supersededBy") == 3);
        CAPTRAW_CHECK(second.at("event") == "render.superseded");
        CAPTRAW_CHECK(second.at("generation") == 3);
        CAPTRAW_CHECK(second.at("supersededBy") == 4);
    }
    const auto empty = connection.flushRenderEvents();
    CAPTRAW_CHECK(!empty.writeFailed && empty.eventsWritten == 0u);
}
} // namespace

int main() {
    testRequestEventAckCycle();
    testTooLongAndRecovery();
    testTruncatedAndIoFailures();
    testFailBitOnlyIsIoError();
    testWriteFailureAndEmptyLines();
    testRenderSupersededFlush();
    testServeNextLineAndFlushEvents();
    testEventWriteFailureRetainsDeferredTail();
    return captraw::rpc::test::summary("captraw_rpc_core_jsonl_connection");
}
