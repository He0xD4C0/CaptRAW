// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/protocol/lease_table.hpp"

#include <cstdint>
#include <limits>
#include <utility>

namespace captraw::protocol {

namespace {

LeaseAddStatus validateLeaseSpec(const LeaseSpec& spec,
                                 std::uint64_t liveBytesIncludingPending) noexcept {
    if (!isValidIdentifier(spec.sessionId)) {
        return LeaseAddStatus::InvalidSessionId;
    }
    if (!isValidGeneration(spec.generation)) {
        return LeaseAddStatus::InvalidGeneration;
    }
    if (!isValidStreamKind(spec.kind)) {
        return LeaseAddStatus::InvalidKind;
    }
    if (!isValidLeaseRole(spec.role)) {
        return LeaseAddStatus::InvalidRole;
    }
    if (spec.maskId.has_value()) {
        if (spec.role != LeaseRole::Mask || !isValidIdentifier(*spec.maskId)) {
            return LeaseAddStatus::InvalidMaskId;
        }
    }
    if (spec.payload.empty()) {
        return LeaseAddStatus::EmptyPayload;
    }
    const std::uint64_t bytes = static_cast<std::uint64_t>(spec.payload.size());
    if (bytes > std::numeric_limits<std::uint64_t>::max() - liveBytesIncludingPending) {
        return LeaseAddStatus::SizeOverflow;
    }
    return LeaseAddStatus::Ok;
}

}  // namespace

void LeaseTable::freePayload(Entry& entry) noexcept {
    // Swap with an empty vector so the capacity (the payload memory) is
    // actually released; clear() alone would keep the bytes allocated.
    std::vector<std::uint8_t>().swap(entry.payload);
}

LeaseAddResult LeaseTable::add(LeaseSpec spec) {
    if (!isValidIdentifier(spec.sessionId)) {
        return {LeaseAddStatus::InvalidSessionId, std::string(), 0};
    }
    if (!isValidGeneration(spec.generation)) {
        return {LeaseAddStatus::InvalidGeneration, std::string(), 0};
    }
    if (!isValidStreamKind(spec.kind)) {
        return {LeaseAddStatus::InvalidKind, std::string(), 0};
    }
    if (!isValidLeaseRole(spec.role)) {
        return {LeaseAddStatus::InvalidRole, std::string(), 0};
    }
    if (spec.maskId.has_value()) {
        if (spec.role != LeaseRole::Mask || !isValidIdentifier(*spec.maskId)) {
            return {LeaseAddStatus::InvalidMaskId, std::string(), 0};
        }
    }
    if (spec.payload.empty()) {
        return {LeaseAddStatus::EmptyPayload, std::string(), 0};
    }
    const std::uint64_t bytes = static_cast<std::uint64_t>(spec.payload.size());
    if (bytes > std::numeric_limits<std::uint64_t>::max() - metrics_.liveBytes) {
        return {LeaseAddStatus::SizeOverflow, std::string(), 0};
    }

    std::string leaseId;
    try {
        leaseId = "lease-" + std::to_string(nextLeaseNumber_);
        Entry entry;
        entry.sessionId = std::move(spec.sessionId);
        entry.generation = spec.generation;
        entry.kind = spec.kind;
        entry.role = spec.role;
        entry.maskId = std::move(spec.maskId);
        entry.payload = std::move(spec.payload);
        // The key is copied from leaseId so leaseId can still be returned.
        // If any allocation above throws, the map is untouched and the ID is
        // not consumed.
        const auto inserted = entries_.emplace(leaseId, std::move(entry));
        if (!inserted.second) {
            // Unreachable while IDs are monotonic; report rather than overwrite.
            return {LeaseAddStatus::AllocationFailed, std::string(), 0};
        }
    } catch (...) {
        return {LeaseAddStatus::AllocationFailed, std::string(), 0};
    }

    ++nextLeaseNumber_;
    ++metrics_.added;
    ++metrics_.liveCount;
    metrics_.liveBytes += bytes;
    if (metrics_.liveCount > metrics_.peakLiveCount) {
        metrics_.peakLiveCount = metrics_.liveCount;
    }
    if (metrics_.liveBytes > metrics_.peakLiveBytes) {
        metrics_.peakLiveBytes = metrics_.liveBytes;
    }
    return {LeaseAddStatus::Ok, std::move(leaseId), bytes};
}

LeaseBatchAddResult LeaseTable::addBatch(std::vector<LeaseSpec> specs) {
    LeaseBatchAddResult result;
    struct PendingEntry {
        std::string leaseId;
        Entry entry;
        std::uint64_t bytes = 0;
    };
    std::vector<PendingEntry> pending;
    try {
        // Prepare every entry and ID before touching entries_ or metrics_.
        // Any validation or allocation failure above the commit loop leaves
        // the table exactly as it was.
        pending.reserve(specs.size());
        result.leases.reserve(specs.size());
        std::uint64_t pendingBytes = 0;
        for (std::size_t index = 0; index < specs.size(); ++index) {
            LeaseSpec& spec = specs[index];
            const LeaseAddStatus status = validateLeaseSpec(spec, metrics_.liveBytes + pendingBytes);
            if (status != LeaseAddStatus::Ok) {
                result.status = status;
                result.failedIndex = index;
                result.leases.clear();
                return result;
            }
            const std::uint64_t bytes = static_cast<std::uint64_t>(spec.payload.size());
            PendingEntry p;
            p.leaseId = "lease-" + std::to_string(nextLeaseNumber_ + index);
            p.bytes = bytes;
            p.entry.sessionId = std::move(spec.sessionId);
            p.entry.generation = spec.generation;
            p.entry.kind = spec.kind;
            p.entry.role = spec.role;
            p.entry.maskId = std::move(spec.maskId);
            p.entry.payload = std::move(spec.payload);
            pending.push_back(std::move(p));
            LeaseAddResult added;
            added.status = LeaseAddStatus::Ok;
            added.leaseId = pending.back().leaseId;
            added.bytes = bytes;
            result.leases.push_back(std::move(added));
            pendingBytes += bytes;
        }

        // Commit: if inserting a node fails, erase the nodes already inserted.
        // IDs and metrics are updated only after every node is in the map.
        std::size_t inserted = 0;
        try {
            for (PendingEntry& p : pending) {
                const auto ins = entries_.emplace(p.leaseId, std::move(p.entry));
                if (!ins.second) {
                    for (std::size_t j = 0; j < inserted; ++j) {
                        entries_.erase(pending[j].leaseId);
                    }
                    result.leases.clear();
                    result.status = LeaseAddStatus::AllocationFailed;
                    return result;
                }
                ++inserted;
            }
        } catch (...) {
            for (std::size_t j = 0; j < inserted; ++j) {
                entries_.erase(pending[j].leaseId);
            }
            result.leases.clear();
            result.status = LeaseAddStatus::AllocationFailed;
            return result;
        }
    } catch (...) {
        result.leases.clear();
        result.status = LeaseAddStatus::AllocationFailed;
        result.failedIndex = 0;
        return result;
    }

    nextLeaseNumber_ += pending.size();
    for (const PendingEntry& p : pending) {
        ++metrics_.added;
        ++metrics_.liveCount;
        metrics_.liveBytes += p.bytes;
        if (metrics_.liveCount > metrics_.peakLiveCount) {
            metrics_.peakLiveCount = metrics_.liveCount;
        }
        if (metrics_.liveBytes > metrics_.peakLiveBytes) {
            metrics_.peakLiveBytes = metrics_.liveBytes;
        }
    }
    result.status = LeaseAddStatus::Ok;
    return result;
}

LeaseReadResult LeaseTable::read(const std::string& leaseId) const noexcept {
    if (!isValidIdentifier(leaseId)) {
        return {LeaseReadStatus::InvalidLeaseId, LeaseView{}};
    }
    const auto it = entries_.find(leaseId);
    if (it == entries_.end()) {
        return {LeaseReadStatus::NotFound, LeaseView{}};
    }
    const Entry& entry = it->second;
    if (entry.state == State::Expired) {
        return {LeaseReadStatus::Expired, LeaseView{}};
    }
    if (entry.state != State::Live) {
        return {LeaseReadStatus::NotFound, LeaseView{}};
    }
    LeaseView view;
    view.leaseId = it->first;
    view.sessionId = entry.sessionId;
    view.generation = entry.generation;
    view.kind = entry.kind;
    view.role = entry.role;
    if (entry.maskId.has_value()) {
        view.maskId = std::string_view(*entry.maskId);
    }
    view.data = entry.payload.data();
    view.bytes = entry.payload.size();
    return {LeaseReadStatus::Ok, view};
}

bool LeaseTable::ack(const std::string& leaseId) noexcept {
    if (!isValidIdentifier(leaseId)) {
        ++metrics_.unknownAck;
        return false;
    }
    const auto it = entries_.find(leaseId);
    if (it == entries_.end()) {
        ++metrics_.unknownAck;
        return false;
    }
    Entry& entry = it->second;
    switch (entry.state) {
        case State::Live: {
            const std::uint64_t bytes = static_cast<std::uint64_t>(entry.payload.size());
            freePayload(entry);
            entry.state = State::Acked;
            --metrics_.liveCount;
            metrics_.liveBytes -= bytes;
            ++metrics_.acks;
            ++metrics_.released;
            return true;
        }
        case State::Acked:
            ++metrics_.doubleAck;
            return false;
        case State::Expired:
        case State::ReleasedBySession:
        case State::CancelledByGeneration:
        case State::Cleared:
            ++metrics_.staleAck;
            return false;
    }
    return false;
}

bool LeaseTable::expire(const std::string& leaseId) noexcept {
    if (!isValidIdentifier(leaseId)) {
        return false;
    }
    const auto it = entries_.find(leaseId);
    if (it == entries_.end() || it->second.state != State::Live) {
        return false;
    }
    Entry& entry = it->second;
    const std::uint64_t bytes = static_cast<std::uint64_t>(entry.payload.size());
    freePayload(entry);
    entry.state = State::Expired;
    --metrics_.liveCount;
    metrics_.liveBytes -= bytes;
    ++metrics_.expired;
    ++metrics_.released;
    return true;
}

std::size_t LeaseTable::releaseSession(const std::string& sessionId) noexcept {
    if (!isValidIdentifier(sessionId)) {
        return 0;
    }
    std::size_t reclaimed = 0;
    for (auto& item : entries_) {
        Entry& entry = item.second;
        if (entry.state != State::Live || entry.sessionId != sessionId) {
            continue;
        }
        const std::uint64_t bytes = static_cast<std::uint64_t>(entry.payload.size());
        freePayload(entry);
        entry.state = State::ReleasedBySession;
        --metrics_.liveCount;
        metrics_.liveBytes -= bytes;
        ++reclaimed;
    }
    metrics_.releasedBySession += reclaimed;
    metrics_.released += reclaimed;
    return reclaimed;
}

std::size_t LeaseTable::cancelGeneration(const std::string& sessionId,
                                         StreamKind kind,
                                         std::int64_t generation) noexcept {
    if (!isValidIdentifier(sessionId) || !isValidStreamKind(kind) ||
        !isValidGeneration(generation)) {
        return 0;
    }
    std::size_t reclaimed = 0;
    for (auto& item : entries_) {
        Entry& entry = item.second;
        if (entry.state != State::Live || entry.sessionId != sessionId ||
            entry.kind != kind || entry.generation != generation) {
            continue;
        }
        const std::uint64_t bytes = static_cast<std::uint64_t>(entry.payload.size());
        freePayload(entry);
        entry.state = State::CancelledByGeneration;
        --metrics_.liveCount;
        metrics_.liveBytes -= bytes;
        ++reclaimed;
    }
    metrics_.cancelledByGeneration += reclaimed;
    metrics_.released += reclaimed;
    return reclaimed;
}

std::size_t LeaseTable::clear() noexcept {
    std::size_t reclaimed = 0;
    for (auto& item : entries_) {
        Entry& entry = item.second;
        if (entry.state != State::Live) {
            continue;
        }
        freePayload(entry);
        entry.state = State::Cleared;
        ++reclaimed;
    }
    metrics_.liveCount = 0;
    metrics_.liveBytes = 0;
    metrics_.cleared += reclaimed;
    metrics_.released += reclaimed;
    return reclaimed;
}

}  // namespace captraw::protocol
