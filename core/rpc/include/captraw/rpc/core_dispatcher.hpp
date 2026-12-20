// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// In-process v2 request dispatcher: JSON Lines codec -> IntentCoordinator.
// It is still transport-free (one input line in, one response line out); the
// caller owns line framing, session lifetime and rendering.
#ifndef CAPTRAW_RPC_CORE_DISPATCHER_HPP
#define CAPTRAW_RPC_CORE_DISPATCHER_HPP

#include "captraw/protocol/intent_coordinator.hpp"
#include "captraw/protocol/job_scheduler.hpp"
#include "captraw/rpc/json_codec.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace captraw::rpc {

enum class JobFailureStatus : std::uint8_t {
    Queued = 0,           // job completed and render.error queued
    NotFound = 1,         // no such scheduler job
    InvalidState = 2,     // job is not Running (or no scheduler configured)
    InvalidArgument = 3,  // blank/invalid error code or message
    AllocationFailed = 4, // no scheduler/event state change
    QueueFull = 5,        // event queue at capacity; job left Running
};

// Optional fields supplied by the future renderer for a successful
// render.intent response. sessionId and generation always come from the
// decoded request. If artProfile is omitted, the requested artProfile is
// echoed unchanged (or an empty string when the request omitted it).
// lensStatus/geometry, when present, must be JSON objects.
struct AcceptedIntentResponse {
    std::optional<std::string> artProfile;
    std::optional<nlohmann::json> lensStatus;
    std::optional<nlohmann::json> geometry;
};

// A synchronous, single-threaded dispatcher over an external
// IntentCoordinator. It performs no I/O, starts no work and creates no
// threads. The caller opens sessions through coordinator() before sending
// render.intent requests and keeps the coordinator alive while using this
// object.
//
// handleLine()/handleDecoded() return one compact JSON response line (without
// a trailing newline), never a pixel and never an event. Invalid JSON and
// invalid request shapes are converted to error envelopes with the codec's
// parse_error/invalid_request/unknown_method codes. A stale intent is a
// stale_generation error envelope. A frame.ack whose shape is valid always
// returns a FrameAckResultV2, including acknowledged:false for repeated,
// expired, unknown or mismatching leases. No coordinator state changes on a
// decode error.
//
// This layer has no renderer: on Accepted render.intent it returns a
// structurally valid RenderIntentResultV2 using either the optional
// AcceptedIntentResponse or the request's artProfile/empty string. That is a
// protocol-dispatch placeholder, not proof that pixels were rendered. An
// allocation failure in the coordinator is reported as internal_error; a
// session that has not been opened is invalid_request because the v2 protocol
// defines no session_open RPC in this scope.
// A caller-supplied AcceptedIntentResponse is validated and its prospective
// success envelope is encoded before submitIntent. Non-object/non-finite
// lensStatus/geometry or non-UTF-8 strings return an internal_error envelope
// without calling the coordinator, so they cannot throw or advance state.
class CoreRpcDispatcher {
public:
    // Hard bound on queued wire-encoded render events. A request that would
    // enqueue a new event while the queue is full is rejected atomically
    // (scheduler snapshot restored, coordinator untouched). Draining events
    // via takeRenderEvents()/flushRenderEvents() makes room again.
    static constexpr std::size_t kRenderEventCapacity = 1024u;

    // When `scheduler` is supplied, an Accepted render.intent is atomically
    // queued in it (priority mapped from RenderIntentV2::effectivePriority)
    // before submitIntent; a later coordinator rejection restores the entire
    // scheduler snapshot via noexcept swap. The caller must keep session
    // open/close mirrored in both objects. A null scheduler preserves the
    // legacy dispatcher-only behavior.
    explicit CoreRpcDispatcher(
        protocol::IntentCoordinator& coordinator,
        protocol::JobScheduler* scheduler = nullptr) noexcept
        : coordinator_(coordinator), scheduler_(scheduler) {}

    // Decode one JSON Lines request (without the trailing newline) and route
    // it. The response is a compact single-line JSON string without '\n'.
    [[nodiscard]] std::string handleLine(std::string_view line);

    // Route a request that was decoded by core/rpc's codec. `accepted` is
    // used only if the intent is Accepted; it is an optional renderer-supplied
    // result context and is ignored for Stale requests and for frame.ack.
    [[nodiscard]] std::string handleDecoded(
        const DecodedRequestV2& request,
        const AcceptedIntentResponse* accepted = nullptr);

    [[nodiscard]] protocol::IntentCoordinator& coordinator() noexcept {
        return coordinator_;
    }
    [[nodiscard]] const protocol::IntentCoordinator& coordinator() const noexcept {
        return coordinator_;
    }
    [[nodiscard]] protocol::JobScheduler* jobScheduler() const noexcept {
        return scheduler_;
    }

    // Wire-encoded render.superseded events produced by Accepted intents that
    // actually requested cancellation of a running same-stream job. The
    // prototype job id is "core-job-" + JobScheduler numeric job id; future
    // renderers must echo the same jobId in their terminal/error events.
    // Events stay queued until the caller drains them here.
    [[nodiscard]] std::vector<std::string> takeRenderEvents();
    [[nodiscard]] std::size_t pendingRenderEventCount() const noexcept {
        return renderEvents_.size();
    }

    // Fails one Running scheduler job: pre-validates and encodes render.error
    // (jobId "core-job-"+numeric id, event session/generation/kind from the
    // job), checks the shared event queue bound, reserves capacity, then
    // completes the job and enqueues the event. When the shared queue is full
    // (including events produced by Accepted intents) returns QueueFull with
    // the job still Running and no event queued; draining events via
    // takeRenderEvents()/flushRenderEvents() makes room. All other fallible
    // work happens before completeJob(); failure leaves scheduler and event
    // queue unchanged. Null scheduler -> InvalidState.
    [[nodiscard]] JobFailureStatus failJob(
        std::uint64_t jobId, std::string_view code, std::string_view message,
        std::optional<bool> retryable = std::nullopt);

private:
    [[nodiscard]] std::string handleIntent(const nlohmann::json& id,
                                           const RenderIntentV2& intent,
                                           const AcceptedIntentResponse* accepted);
    [[nodiscard]] std::string handleAck(const nlohmann::json& id,
                                        const FrameAckV2& ack);

    protocol::IntentCoordinator& coordinator_;
    protocol::JobScheduler* scheduler_ = nullptr;
    std::vector<std::string> renderEvents_;
};

} // namespace captraw::rpc

#endif // CAPTRAW_RPC_CORE_DISPATCHER_HPP
