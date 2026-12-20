// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Transport probe for the Core v2 JSON Lines control plane. It is deliberately
// not a renderer: accepted intents receive the dispatcher's placeholder result
// and no render.terminal event is ever emitted. With --simulate-start it marks
// queued jobs as running (without rendering or completing them), which lets
// two same-stream generations exercise real scheduler cancellation and
// render.superseded flushing. With --simulate-fail (mutually exclusive) each
// started job is immediately failed through failRenderJob, exercising
// render.error events. With --simulate-terminal (also exclusive) each started
// job is completed through completeRenderJob with a synthetic 2x2 RGBA Base
// attachment, publishing real coordinator leases and a render.terminal line
// (the probe never acks them). The probe exists to exercise real OS framing without
// pretending to be a product renderer.
#include "captraw/rpc/core_jsonl_connection.hpp"

#include <utility>
#include <vector>

#include <iostream>
#include <string>
#include <string_view>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace {

void printUsage(std::ostream& out) {
    out << "usage: captraw_rpc_stdio_probe --session <non-empty-session-id>\n"
           "       captraw_rpc_stdio_probe --session <id> --simulate-start\n"
           "       captraw_rpc_stdio_probe --session <id> --simulate-fail\n"
           "       captraw_rpc_stdio_probe --session <id> --simulate-terminal\n"
           "       captraw_rpc_stdio_probe --help\n";
}

} // namespace

int main(int argc, char** argv) {
    std::string session;
    bool simulateStart = false;
    bool simulateFail = false;
    bool simulateTerminal = false;
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument(argv[index]);
        if (argument == "--help" || argument == "-h") {
            printUsage(std::cout);
            return 0;
        }
        if (argument == "--session") {
            if (!session.empty() || index + 1 >= argc) {
                printUsage(std::cerr);
                return 2;
            }
            session = argv[++index];
            continue;
        }
        if (argument == "--simulate-start") {
            simulateStart = true;
            continue;
        }
        if (argument == "--simulate-fail") {
            simulateFail = true;
            continue;
        }
        if (argument == "--simulate-terminal") {
            simulateTerminal = true;
            continue;
        }
        printUsage(std::cerr);
        return 2;
    }
    if (session.empty()) {
        printUsage(std::cerr);
        return 2;
    }
    if (static_cast<int>(simulateStart) + static_cast<int>(simulateFail) +
            static_cast<int>(simulateTerminal) > 1) {
        printUsage(std::cerr);
        return 2;
    }

#ifdef _WIN32
    // Strict JSON Lines uses LF and never translates line endings. Binary stdio
    // also preserves any caller-supplied CR so the codec can reject/validate it.
    (void)_setmode(_fileno(stdin), _O_BINARY);
    (void)_setmode(_fileno(stdout), _O_BINARY);
#endif

    captraw::rpc::CoreControlPlane plane;
    if (plane.openSession(session) != captraw::protocol::SessionOpenStatus::Opened) {
        std::cerr << "stdio_probe: cannot open session\n";
        return 1;
    }
    captraw::rpc::CoreJsonlConnection connection(plane, std::cin, std::cout);
    for (;;) {
        const captraw::rpc::JsonlStepResult step = connection.serveNextLine();
        switch (step.status) {
            case captraw::rpc::JsonlConnectionStatus::ResponseWritten:
            case captraw::rpc::JsonlConnectionStatus::TooLongRejected:
                if (simulateTerminal &&
                    step.status ==
                        captraw::rpc::JsonlConnectionStatus::ResponseWritten) {
                    captraw::protocol::RenderJob job;
                    while (plane.jobScheduler().acquireNext(job) ==
                           captraw::protocol::JobAcquireStatus::Started) {
                        captraw::protocol::TerminalSubmission submission;
                        submission.sessionId = job.sessionId;
                        submission.kind = job.kind;
                        submission.generation = job.generation;
                        captraw::protocol::LeaseAttachment attachment;
                        attachment.role = captraw::protocol::LeaseRole::Base;
                        attachment.payload = {10, 20, 30, 255, 40, 50, 60, 255,
                                              70, 80, 90, 255, 100, 110, 120, 255};
                        submission.attachments.push_back(std::move(attachment));
                        captraw::rpc::TerminalLeaseLayout layout;
                        layout.x = 0;
                        layout.y = 0;
                        layout.width = 2;
                        layout.height = 2;
                        layout.rowBytes = 8;
                        layout.encoding = captraw::rpc::FrameEncodingV2::Rgba8;
                        layout.colorSpace = captraw::rpc::FrameColorSpaceV2::Srgb;
                        std::vector<captraw::rpc::TerminalLeaseLayout> layouts{
                            layout};
                        captraw::rpc::TerminalEventMetadata metadata;
                        metadata.jobId =
                            "core-job-" + std::to_string(job.id);
                        metadata.fullWidth = 2;
                        metadata.fullHeight = 2;
                        captraw::rpc::JobCompletionResult completed =
                            plane.completeRenderJob(
                                job.id, std::move(submission), layouts,
                                metadata);
                        if (completed.status !=
                                captraw::rpc::JobCompletionStatus::
                                    PublishedAndCompleted ||
                            !completed.terminal.eventLine.has_value() ||
                            !connection.writeEvent(
                                *completed.terminal.eventLine)) {
                            std::cerr << "stdio_probe: cannot complete job\n";
                            return 1;
                        }
                    }
                } else if (simulateFail &&
                    step.status ==
                        captraw::rpc::JsonlConnectionStatus::ResponseWritten) {
                    captraw::protocol::RenderJob job;
                    while (plane.jobScheduler().acquireNext(job) ==
                           captraw::protocol::JobAcquireStatus::Started) {
                        if (plane.failRenderJob(
                                job.id, "diagnostic_error",
                                "simulated renderer failure", false) !=
                            captraw::rpc::JobFailureStatus::Queued) {
                            std::cerr << "stdio_probe: cannot fail started job\n";
                            return 1;
                        }
                    }
                } else if (simulateStart &&
                           step.status ==
                               captraw::rpc::JsonlConnectionStatus::ResponseWritten) {
                    captraw::protocol::RenderJob job;
                    while (plane.jobScheduler().acquireNext(job) ==
                           captraw::protocol::JobAcquireStatus::Started) {
                        // Diagnostic host only: no pixels, completion or acks.
                    }
                }
                if (connection.flushRenderEvents().writeFailed) {
                    std::cerr << "stdio_probe: event write failed\n";
                    return 1;
                }
                std::cout.flush();
                if (!std::cout) {
                    std::cerr << "stdio_probe: output write failed\n";
                    return 1;
                }
                continue;
            case captraw::rpc::JsonlConnectionStatus::Eof:
                return 0;
            case captraw::rpc::JsonlConnectionStatus::Unterminated:
                std::cerr << "stdio_probe: unterminated trailing input line\n";
                return 1;
            case captraw::rpc::JsonlConnectionStatus::IoError:
                std::cerr << "stdio_probe: input stream error\n";
                return 1;
            case captraw::rpc::JsonlConnectionStatus::WriteFailed:
                std::cerr << "stdio_probe: output write failed\n";
                return 1;
        }
        std::cerr << "stdio_probe: unexpected connection status\n";
        return 1;
    }
}
