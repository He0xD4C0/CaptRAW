// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Diagnostic (NOT a renderer) JSON Lines host for CoreControlPlane. It accepts
// render.intent/frame.ack over stdin/stdout, publishes a synthetic terminal
// lease through the real TerminalEventBridge/IntentCoordinator path for every
// accepted intent, writes that lease's fixed 2x2 RGBA8 payload to
// <lease-dir>/<leaseId>.bin before emitting the event line, and removes the
// sidecar file when the real coordinator acknowledges the lease.
#include "captraw/rpc/core_control_plane.hpp"
#include "captraw/rpc/json_codec.hpp"
#include "captraw/rpc/jsonl_transport.hpp"
#include "captraw/rpc/terminal_codec.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace {

using captraw::protocol::LeaseAttachment;
using captraw::protocol::LeaseRole;
using captraw::protocol::SessionOpenStatus;
using captraw::protocol::StreamKind;
using captraw::protocol::TerminalSubmission;
using captraw::rpc::CoreControlPlane;
using captraw::rpc::DecodedRequestV2;
using captraw::rpc::FrameAckV2;
using captraw::rpc::FrameColorSpaceV2;
using captraw::rpc::FrameEncodingV2;
using captraw::rpc::JsonlLineReader;
using captraw::rpc::JsonlReadStatus;
using captraw::rpc::RenderIntentV2;
using captraw::rpc::TerminalBridgeResult;
using captraw::rpc::TerminalEventMetadata;
using captraw::rpc::TerminalLeaseLayout;
using captraw::rpc::writeJsonlLine;

void printUsage(std::ostream &out) {
    out << "usage: captraw_rpc_terminal_probe --session <non-empty-id> "
           "--lease-dir <directory>\n"
           "       captraw_rpc_terminal_probe --help\n";
}

struct Options {
    std::string session;
    std::filesystem::path leaseDir;
    bool help = false;
};

bool parseArgs(int argc, char **argv, Options &options) {
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument(argv[index]);
        if (argument == "--help" || argument == "-h") {
            options.help = true;
            return true;
        }
        if (argument == "--session") {
            if (!options.session.empty() || index + 1 >= argc) {
                return false;
            }
            options.session = argv[++index];
            continue;
        }
        if (argument == "--lease-dir") {
            if (!options.leaseDir.empty() || index + 1 >= argc) {
                return false;
            }
            options.leaseDir = argv[++index];
            continue;
        }
        return false;
    }
    return options.help ||
           (!options.session.empty() && !options.leaseDir.empty());
}

bool safeLeaseId(std::string_view leaseId) {
    if (leaseId.empty() || leaseId == "." || leaseId == "..") {
        return false;
    }
    for (const char character : leaseId) {
        if (character == '/' || character == '\\' || character == ':' ||
            static_cast<unsigned char>(character) < 0x20u) {
            return false;
        }
    }
    return true;
}

std::filesystem::path leasePath(const std::filesystem::path &directory,
                                const std::string &leaseId) {
    return directory / (leaseId + ".bin");
}

bool writeLeaseFile(const std::filesystem::path &directory,
                    const std::string &leaseId,
                    const std::vector<std::uint8_t> &payload) {
    if (!safeLeaseId(leaseId)) {
        return false;
    }
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error) {
        return false;
    }
    const std::filesystem::path path = leasePath(directory, leaseId);
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) {
        return false;
    }
    output.write(reinterpret_cast<const char *>(payload.data()),
                 static_cast<std::streamsize>(payload.size()));
    output.close();
    return static_cast<bool>(output);
}

void removeLeaseFile(const std::filesystem::path &directory,
                     const std::string &leaseId) {
    if (!safeLeaseId(leaseId)) {
        return;
    }
    std::error_code error;
    std::filesystem::remove(leasePath(directory, leaseId), error);
}

std::vector<std::uint8_t> fixedPayload() {
    return std::vector<std::uint8_t>{
        10, 20, 30, 255, 40, 50, 60, 255,
        70, 80, 90, 255, 100, 110, 120, 255,
    };
}

bool parseResponse(const std::string &response, nlohmann::json &parsed) {
    try {
        parsed = nlohmann::json::parse(response);
    } catch (const nlohmann::json::exception &) {
        return false;
    }
    return parsed.is_object();
}

bool responseHasResult(const std::string &response) {
    nlohmann::json parsed;
    return parseResponse(response, parsed) && parsed.contains("result") &&
           !parsed.contains("error");
}

bool responseAcknowledged(const std::string &response) {
    nlohmann::json parsed;
    if (!parseResponse(response, parsed) || !parsed.contains("result")) {
        return false;
    }
    const nlohmann::json &result = parsed.at("result");
    if (!result.is_object()) {
        return false;
    }
    const auto acknowledged = result.find("acknowledged");
    return acknowledged != result.end() && acknowledged->is_boolean() &&
           acknowledged->get<bool>();
}

bool emitPublishedTerminal(CoreControlPlane &plane,
                           const RenderIntentV2 &intent,
                           const std::filesystem::path &leaseDir,
                           std::vector<std::string> &createdLeaseIds) {
    std::vector<std::uint8_t> payload = fixedPayload();
    TerminalSubmission submission;
    submission.sessionId = intent.sessionId;
    submission.kind = intent.kind();
    submission.generation = intent.generation;
    LeaseAttachment base;
    base.role = LeaseRole::Base;
    base.payload = payload;
    submission.attachments.push_back(std::move(base));

    TerminalLeaseLayout layout;
    layout.x = 0;
    layout.y = 0;
    layout.width = 2;
    layout.height = 2;
    layout.rowBytes = 8;
    layout.encoding = FrameEncodingV2::Rgba8;
    layout.colorSpace = FrameColorSpaceV2::Srgb;

    TerminalEventMetadata metadata;
    const std::string kind =
        intent.kind() == StreamKind::Fit ? "fit" : "detail";
    metadata.jobId =
        "probe-" + kind + "-" + std::to_string(intent.generation);
    metadata.fullWidth = 2;
    metadata.fullHeight = 2;

    const TerminalBridgeResult published = plane.publishTerminal(
        std::move(submission), {layout}, metadata);
    if (!published.published() || !published.event.has_value() ||
        !published.eventLine.has_value() ||
        published.event->leases.size() != 1u) {
        std::cerr << "terminal_probe: publishTerminal failed: "
                  << published.error << '\n';
        return false;
    }
    const std::string &leaseId = published.event->leases[0].leaseId;
    if (!writeLeaseFile(leaseDir, leaseId, payload)) {
        std::cerr << "terminal_probe: cannot write lease file\n";
        return false;
    }
    createdLeaseIds.push_back(leaseId);
    // The response line has already been written; the sidecar exists before
    // the terminal event line becomes visible to the Shell.
    if (!writeJsonlLine(std::cout, *published.eventLine)) {
        return false;
    }
    return true;
}

void cleanupLeaseFiles(const std::filesystem::path &leaseDir,
                       const std::vector<std::string> &leaseIds) {
    for (const std::string &leaseId : leaseIds) {
        removeLeaseFile(leaseDir, leaseId);
    }
}

} // namespace

int main(int argc, char **argv) {
    Options options;
    if (!parseArgs(argc, argv, options)) {
        printUsage(std::cerr);
        return 2;
    }
    if (options.help) {
        printUsage(std::cout);
        return 0;
    }

#ifdef _WIN32
    (void)_setmode(_fileno(stdin), _O_BINARY);
    (void)_setmode(_fileno(stdout), _O_BINARY);
#endif

    CoreControlPlane plane;
    if (plane.openSession(options.session) != SessionOpenStatus::Opened) {
        std::cerr << "terminal_probe: cannot open session\n";
        return 1;
    }
    std::vector<std::string> createdLeaseIds;
    JsonlLineReader reader;
    for (;;) {
        captraw::rpc::JsonlReadResult read = reader.readLine(std::cin);
        if (read.status == JsonlReadStatus::Eof) {
            cleanupLeaseFiles(options.leaseDir, createdLeaseIds);
            return 0;
        }
        if (read.status == JsonlReadStatus::Unterminated) {
            cleanupLeaseFiles(options.leaseDir, createdLeaseIds);
            std::cerr << "terminal_probe: unterminated trailing input line\n";
            return 1;
        }
        if (read.status == JsonlReadStatus::IoError) {
            cleanupLeaseFiles(options.leaseDir, createdLeaseIds);
            std::cerr << "terminal_probe: input stream error\n";
            return 1;
        }
        if (read.status == JsonlReadStatus::TooLong) {
            const std::string errorLine =
                R"({"id":null,"error":{"code":"parse_error","message":"request line exceeds maximum length"}})";
            if (!writeJsonlLine(std::cout, errorLine) || !std::cout.flush()) {
                cleanupLeaseFiles(options.leaseDir, createdLeaseIds);
                std::cerr << "terminal_probe: output write failed\n";
                return 1;
            }
            continue;
        }

        std::string line = std::move(read.line);
        const auto decoded = captraw::rpc::decodeRequestLine(line);
        bool isIntent = false;
        RenderIntentV2 intent;
        std::string ackLeaseId;
        if (std::holds_alternative<DecodedRequestV2>(decoded)) {
            const DecodedRequestV2 &request =
                std::get<DecodedRequestV2>(decoded);
            if (std::holds_alternative<RenderIntentV2>(request.payload)) {
                isIntent = true;
                intent = std::get<RenderIntentV2>(request.payload);
            } else {
                ackLeaseId = std::get<FrameAckV2>(request.payload).leaseId;
            }
        }

        const std::string response = plane.handleLine(line);
        if (!writeJsonlLine(std::cout, response)) {
            cleanupLeaseFiles(options.leaseDir, createdLeaseIds);
            std::cerr << "terminal_probe: output write failed\n";
            return 1;
        }
        if (isIntent && responseHasResult(response)) {
            if (!emitPublishedTerminal(plane, intent, options.leaseDir,
                                       createdLeaseIds)) {
                cleanupLeaseFiles(options.leaseDir, createdLeaseIds);
                return 1;
            }
        } else if (!ackLeaseId.empty() && responseAcknowledged(response)) {
            removeLeaseFile(options.leaseDir, ackLeaseId);
        }
        if (!std::cout.flush() || !std::cout) {
            cleanupLeaseFiles(options.leaseDir, createdLeaseIds);
            std::cerr << "terminal_probe: output write failed\n";
            return 1;
        }
    }
}
