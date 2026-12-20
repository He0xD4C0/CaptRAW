// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#ifndef CAPTRAW_PROTOCOL_LEASE_TABLE_HPP
#define CAPTRAW_PROTOCOL_LEASE_TABLE_HPP

#include "captraw/protocol/common.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace captraw::protocol {

// Result of LeaseTable::add. On any non-Ok status leaseId is empty, bytes is 0
// and the table is unchanged (no ID consumed, no metric changed).
enum class LeaseAddStatus : std::uint8_t {
    Ok = 0,
    InvalidSessionId = 1,
    InvalidGeneration = 2,
    InvalidKind = 3,
    InvalidRole = 4,
    // maskId is set but empty/whitespace-only, or is set on role != Mask.
    InvalidMaskId = 5,
    // Zero-byte payloads are rejected by policy (see README).
    EmptyPayload = 6,
    // Adding the payload would overflow the 64-bit live byte counter.
    SizeOverflow = 7,
    // A standard container allocation failed; the table is unchanged.
    AllocationFailed = 8
};

// Input for LeaseTable::add. metadata mirrors the FrameLeaseV2 identity and
// role fields; payload is the leased byte buffer, moved into the table.
struct LeaseSpec {
    std::string sessionId;
    std::int64_t generation = 0;
    StreamKind kind = StreamKind::Fit;
    LeaseRole role = LeaseRole::Base;
    // Optional; allowed only when role == Mask (PROTOCOL-V2 maskId rule).
    std::optional<std::string> maskId;
    // Must be non-empty. The buffer is owned by the table until released.
    std::vector<std::uint8_t> payload;
};

struct LeaseAddResult {
    LeaseAddStatus status = LeaseAddStatus::InvalidSessionId;
    std::string leaseId;      // unique "lease-<n>"; empty unless status == Ok
    std::uint64_t bytes = 0;  // payload size; 0 unless status == Ok
};

// Result of LeaseTable::addBatch. All specs are validated and prepared before
// any table state changes. On Ok, leases has one Ok result per input spec in
// input order. On failure, leases is empty and no lease, ID or metric changed.
// failedIndex identifies the rejected spec / the spec whose aggregate byte
// addition overflowed only when validation fails (Invalid* or SizeOverflow);
// for AllocationFailed it is unspecified and must not be relied upon. An empty
// batch succeeds with no state change.
struct LeaseBatchAddResult {
    LeaseAddStatus status = LeaseAddStatus::InvalidSessionId;
    std::vector<LeaseAddResult> leases;
    std::size_t failedIndex = 0;
};

// Result of LeaseTable::read. Maps to the transport error codes of
// docs/PROTOCOL-V2.md: NotFound -> lease_not_found, Expired -> lease_expired.
// InvalidLeaseId is a malformed argument (the RPC layer rejects it earlier
// as invalid_request); it is never produced for a non-empty leaseId.
enum class LeaseReadStatus : std::uint8_t {
    Ok = 0,
    InvalidLeaseId = 1,
    // Unknown leaseId, or already acked / released by session / cancelled by
    // generation / cleared. No payload is reachable in any of these states.
    NotFound = 2,
    // Reclaimed explicitly by expire(); distinct from NotFound so the transport
    // can report lease_expired. The payload has been freed.
    Expired = 3
};

// Non-owning view of a live lease. `data`/`bytes` point into the lease payload.
// Valid until that lease is released (ack, expire, releaseSession,
// cancelGeneration, clear) or the table is destroyed. Adding or reading other
// leases does not invalidate it. On any read failure `data == nullptr`,
// `bytes == 0` and all string views are empty.
struct LeaseView {
    std::string_view leaseId;
    std::string_view sessionId;
    std::int64_t generation = 0;
    StreamKind kind = StreamKind::Fit;
    LeaseRole role = LeaseRole::Base;
    std::optional<std::string_view> maskId;
    const std::uint8_t* data = nullptr;
    std::size_t bytes = 0;
};

struct LeaseReadResult {
    LeaseReadStatus status = LeaseReadStatus::NotFound;
    LeaseView view{};
};

// Cumulative lease metrics. liveCount/liveBytes return to 0 when every lease
// has been released; peak* and all counters are monotonic and survive clear().
// Invariant: released == acks + expired + releasedBySession +
// cancelledByGeneration + cleared. Failed acks are partitioned into doubleAck
// (leaseId was previously acked), unknownAck (leaseId never issued, or empty /
// whitespace-only argument) and staleAck (known leaseId already reclaimed by
// expire, releaseSession, cancelGeneration or clear, but never acked).
struct LeaseMetrics {
    std::uint64_t liveCount = 0;           // currently live leases
    std::uint64_t liveBytes = 0;           // sum of live payload bytes
    std::uint64_t peakLiveCount = 0;       // maximum liveCount ever reached
    std::uint64_t peakLiveBytes = 0;       // maximum liveBytes ever reached
    std::uint64_t added = 0;               // successful adds
    std::uint64_t acks = 0;                // successful first acks (acked payloads)
    std::uint64_t doubleAck = 0;           // acks on an already-acked leaseId
    std::uint64_t unknownAck = 0;          // acks on never-issued/invalid leaseIds
    std::uint64_t staleAck = 0;            // acks on expired/released/cancelled/cleared leases
    std::uint64_t released = 0;            // total payloads reclaimed (sum below)
    std::uint64_t expired = 0;             // payloads reclaimed by expire()
    std::uint64_t releasedBySession = 0;   // sum returned by releaseSession()
    std::uint64_t cancelledByGeneration = 0;  // sum returned by cancelGeneration()
    std::uint64_t cleared = 0;             // sum returned by clear()
};

// Core-side registry of issued FrameLease buffers. It models the lifecycle
// state machine only: it stores payload bytes in memory instead of cache files
// and has no transport, JSON, timer or thread. Single-threaded.
//
// Multi-consumer rule (docs/PROTOCOL-V2.md, lease lifecycle): the table does
// NOT reference-count consumers. The Shell copies the bytes or waits until all
// of its consumers are done and then sends one ack. The first valid ack frees
// the payload immediately; read() fails afterwards and a repeated ack never
// frees anything twice.
class LeaseTable {
public:
    // Assigns a unique leaseId ("lease-1", "lease-2", ...; monotonic for the
    // lifetime of the table and never reused, including after clear()).
    // Validates in this order: sessionId, generation, kind, role, maskId,
    // payload emptiness, byte overflow. Business failures are reported through
    // LeaseAddStatus; no exception escapes add().
    [[nodiscard]] LeaseAddResult add(LeaseSpec spec);

    // All-or-nothing registration of several leases (for one multi-attachment
    // render.terminal event). Validates every spec with the same order and
    // cumulative byte-overflow rule as add(), in input order. IDs are assigned
    // contiguously in input order only when every spec succeeds. On any
    // failure no ID is consumed, no payload stays live and no metric changes.
    [[nodiscard]] LeaseBatchAddResult addBatch(std::vector<LeaseSpec> specs);

    // Returns a non-owning view of the live payload and its metadata.
    // Never throws; failure is explicit through LeaseReadStatus and no payload
    // pointer is exposed on failure. Empty/whitespace-only leaseId returns
    // InvalidLeaseId. The payload is never copied.
    [[nodiscard]] LeaseReadResult read(const std::string& leaseId) const noexcept;

    // First ack of a live lease: frees the payload, removes the lease from the
    // live set, increments acks/released and returns true. Every other case
    // returns false without throwing or changing lease state:
    //  - previously acked leaseId           -> doubleAck++
    //  - never issued or invalid leaseId    -> unknownAck++
    //  - expired/session-released/cancelled/cleared leaseId -> staleAck++
    bool ack(const std::string& leaseId) noexcept;

    // Explicit timeout hook: reclaims a live lease's payload and marks it
    // Expired so later read() returns LeaseReadStatus::Expired and late acks
    // are rejected. Returns true only for a live lease; unknown/expired/non-live
    // leaseIds and invalid arguments return false without changing metrics.
    bool expire(const std::string& leaseId) noexcept;

    // Reclaims every live lease of sessionId, returns the number reclaimed.
    // Invalid, empty or whitespace-only sessionId reclaims nothing and returns 0.
    std::size_t releaseSession(const std::string& sessionId) noexcept;

    // Reclaims live leases whose (sessionId, kind, generation) match all three
    // arguments exactly and returns the number reclaimed. Other generations
    // (old or new) and other kinds/sessions are kept. Invalid arguments return 0.
    std::size_t cancelGeneration(const std::string& sessionId,
                                 StreamKind kind,
                                 std::int64_t generation) noexcept;

    // Reclaims every live lease and returns the number reclaimed. Metrics
    // (including peak values) and the ID/known-ID history are kept, so a late
    // ack still reports doubleAck/staleAck rather than unknownAck.
    std::size_t clear() noexcept;

    [[nodiscard]] LeaseMetrics metrics() const noexcept { return metrics_; }

private:
    enum class State : std::uint8_t {
        Live,
        Acked,
        Expired,
        ReleasedBySession,
        CancelledByGeneration,
        Cleared
    };

    struct Entry {
        std::string sessionId;
        std::int64_t generation = 0;
        StreamKind kind = StreamKind::Fit;
        LeaseRole role = LeaseRole::Base;
        std::optional<std::string> maskId;
        std::vector<std::uint8_t> payload;
        State state = State::Live;
    };

    static void freePayload(Entry& entry) noexcept;

    // Node-based map: entries and their metadata stay at stable addresses when
    // other leases are added; tombstones remain after release to distinguish
    // doubleAck / staleAck / unknownAck and to keep Expired observable.
    std::map<std::string, Entry> entries_;
    std::uint64_t nextLeaseNumber_ = 1;
    LeaseMetrics metrics_{};
};

}  // namespace captraw::protocol

#endif  // CAPTRAW_PROTOCOL_LEASE_TABLE_HPP
