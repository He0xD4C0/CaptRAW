// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/rpc/core_jsonl_connection.hpp"

#include "captraw/rpc/json_codec.hpp"

#include <nlohmann/json.hpp>

#include <string>

namespace captraw::rpc {
namespace {

struct BatchFlush {
    std::size_t written = 0;
    bool failed = false;
};

// Writes lines from front; on failure drops only the failing line (possible
// partial output is not retried) and leaves the unwritten tail in `queue`.
BatchFlush writeEventBatch(std::ostream& output,
                           std::vector<std::string>& queue) {
    BatchFlush result;
    while (!queue.empty()) {
        if (!writeJsonlLine(output, queue.front())) {
            result.failed = true;
            queue.erase(queue.begin());
            break;
        }
        ++result.written;
        queue.erase(queue.begin());
    }
    return result;
}

} // namespace

JsonlStepResult CoreJsonlConnection::serveNextLine(
    const AcceptedIntentResponse* accepted) {
    const JsonlReadResult read = reader_.readLine(input_);
    JsonlStepResult result;
    result.lineBytes = read.lineBytes;
    switch (read.status) {
        case JsonlReadStatus::Line: {
            const std::string response = plane_.handleLine(read.line, accepted);
            if (!writeJsonlLine(output_, response)) {
                result.status = JsonlConnectionStatus::WriteFailed;
                return result;
            }
            result.status = JsonlConnectionStatus::ResponseWritten;
            return result;
        }
        case JsonlReadStatus::TooLong: {
            const std::string response =
                encodeError(nlohmann::json(nullptr), CodecErrorCode::ParseError,
                            "request line exceeds maximum length");
            if (!writeJsonlLine(output_, response)) {
                result.status = JsonlConnectionStatus::WriteFailed;
                return result;
            }
            result.status = JsonlConnectionStatus::TooLongRejected;
            return result;
        }
        case JsonlReadStatus::Unterminated:
            result.status = JsonlConnectionStatus::Unterminated;
            return result;
        case JsonlReadStatus::IoError:
            result.status = JsonlConnectionStatus::IoError;
            return result;
        case JsonlReadStatus::Eof:
            result.status = JsonlConnectionStatus::Eof;
            return result;
    }
    result.status = JsonlConnectionStatus::IoError;
    return result;
}

bool CoreJsonlConnection::writeEvent(std::string_view eventLine) {
    return writeJsonlLine(output_, eventLine);
}

JsonlEventFlushResult CoreJsonlConnection::flushRenderEvents() {
    JsonlEventFlushResult result;
    if (!deferredEvents_.empty()) {
        const BatchFlush deferred = writeEventBatch(output_, deferredEvents_);
        result.eventsWritten += deferred.written;
        if (deferred.failed) {
            result.writeFailed = true;
            return result;
        }
    }
    std::vector<std::string> batch = plane_.takeRenderEvents();
    const BatchFlush fresh = writeEventBatch(output_, batch);
    result.eventsWritten += fresh.written;
    if (fresh.failed) {
        deferredEvents_ = std::move(batch);
        result.writeFailed = true;
    }
    return result;
}

JsonlStepResult CoreJsonlConnection::serveNextLineAndFlushEvents(
    const AcceptedIntentResponse* accepted, std::size_t* eventsWritten) {
    if (eventsWritten != nullptr) *eventsWritten = 0u;
    JsonlStepResult step = serveNextLine(accepted);
    if (step.status != JsonlConnectionStatus::ResponseWritten &&
        step.status != JsonlConnectionStatus::TooLongRejected) {
        return step;
    }
    const JsonlEventFlushResult flushed = flushRenderEvents();
    if (eventsWritten != nullptr) *eventsWritten = flushed.eventsWritten;
    if (flushed.writeFailed) {
        step.status = JsonlConnectionStatus::WriteFailed;
    }
    return step;
}

} // namespace captraw::rpc
