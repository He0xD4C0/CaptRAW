// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/protocol/stream_watermarks.hpp"

#include <cstddef>

namespace captraw::protocol {

namespace {

std::size_t kindIndex(StreamKind kind) noexcept {
    return static_cast<std::size_t>(kind);
}

}  // namespace

IntentAcceptStatus StreamWatermarkTable::acceptIntent(const std::string& sessionId,
                                                      StreamKind kind,
                                                      std::int64_t generation) {
    if (!isValidIdentifier(sessionId)) {
        return IntentAcceptStatus::InvalidSessionId;
    }
    if (!isValidStreamKind(kind)) {
        return IntentAcceptStatus::InvalidKind;
    }
    if (!isValidGeneration(generation)) {
        return IntentAcceptStatus::InvalidGeneration;
    }
    try {
        // try_emplace has the strong guarantee: if allocation fails the map is
        // unchanged. An existing session does not allocate here.
        const auto result = streams_.try_emplace(sessionId);
        std::int64_t& mark = result.first->second.byKind[kindIndex(kind)];
        if (mark != 0 && generation <= mark) {
            return IntentAcceptStatus::Stale;
        }
        mark = generation;
        return IntentAcceptStatus::Accepted;
    } catch (...) {
        return IntentAcceptStatus::AllocationFailed;
    }
}

bool StreamWatermarkTable::shouldPublish(const std::string& sessionId,
                                         StreamKind kind,
                                         std::int64_t generation) const noexcept {
    if (!isValidIdentifier(sessionId) || !isValidStreamKind(kind) ||
        !isValidGeneration(generation)) {
        return false;
    }
    const auto it = streams_.find(sessionId);
    if (it == streams_.end()) {
        return false;
    }
    const std::int64_t mark = it->second.byKind[kindIndex(kind)];
    return mark != 0 && mark == generation;
}

bool StreamWatermarkTable::watermark(const std::string& sessionId,
                                     StreamKind kind,
                                     std::int64_t& outGeneration) const noexcept {
    if (!isValidIdentifier(sessionId) || !isValidStreamKind(kind)) {
        return false;
    }
    const auto it = streams_.find(sessionId);
    if (it == streams_.end()) {
        return false;
    }
    const std::int64_t mark = it->second.byKind[kindIndex(kind)];
    if (mark == 0) {
        return false;
    }
    outGeneration = mark;
    return true;
}

std::size_t StreamWatermarkTable::resetSession(const std::string& sessionId) noexcept {
    const auto it = streams_.find(sessionId);
    if (it == streams_.end()) {
        return 0;
    }
    std::size_t removed = 0;
    for (const std::int64_t mark : it->second.byKind) {
        if (mark != 0) {
            ++removed;
        }
    }
    streams_.erase(it);
    return removed;
}

void StreamWatermarkTable::clear() noexcept {
    streams_.clear();
}

std::size_t StreamWatermarkTable::streamCount() const noexcept {
    std::size_t count = 0;
    for (const auto& item : streams_) {
        for (const std::int64_t mark : item.second.byKind) {
            if (mark != 0) {
                ++count;
            }
        }
    }
    return count;
}

}  // namespace captraw::protocol
