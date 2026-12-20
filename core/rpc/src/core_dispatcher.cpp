// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/rpc/core_dispatcher.hpp"

#include "captraw/rpc/terminal_codec.hpp"

#include <cmath>
#include <exception>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace captraw::rpc {
namespace {

[[nodiscard]] std::string invalidIntent(const nlohmann::json& id,
                                        std::string message) {
    return encodeError(id, CodecErrorCode::InvalidRequest, message);
}

bool hasNonFiniteNumber(const nlohmann::json& value) {
    if (value.is_number_float()) {
        return !std::isfinite(value.get<double>());
    }
    if (value.is_array()) {
        for (const auto& element : value) {
            if (hasNonFiniteNumber(element)) {
                return true;
            }
        }
    } else if (value.is_object()) {
        for (const auto& item : value.items()) {
            if (hasNonFiniteNumber(item.value())) {
                return true;
            }
        }
    }
    return false;
}

protocol::JobPriority toJobPriority(RenderPriorityV2 priority) noexcept {
    switch (priority) {
    case RenderPriorityV2::Interactive:
        return protocol::JobPriority::Interactive;
    case RenderPriorityV2::Detail:
        return protocol::JobPriority::Detail;
    case RenderPriorityV2::Background:
        return protocol::JobPriority::Background;
    }
    return protocol::JobPriority::Interactive;
}

} // namespace

std::string CoreRpcDispatcher::handleLine(std::string_view line) {
    const auto decoded = decodeRequestLine(line);
    if (const auto* error = std::get_if<CodecError>(&decoded)) {
        return encodeError(*error);
    }
    return handleDecoded(std::get<DecodedRequestV2>(decoded));
}

std::string CoreRpcDispatcher::handleDecoded(
    const DecodedRequestV2& request, const AcceptedIntentResponse* accepted) {
    if (const auto* intent = std::get_if<RenderIntentV2>(&request.payload)) {
        return handleIntent(request.id, *intent, accepted);
    }
    return handleAck(request.id, std::get<FrameAckV2>(request.payload));
}

std::string CoreRpcDispatcher::handleIntent(const nlohmann::json& id,
                                            const RenderIntentV2& intent,
                                            const AcceptedIntentResponse* accepted) {
    // Build and encode the prospective success response BEFORE submitIntent:
    // validation of caller-supplied context must not throw after the watermark
    // has advanced and old-generation leases have been cancelled.
    RenderIntentResultV2 prospective;
    prospective.sessionId = intent.sessionId;
    prospective.generation = intent.generation;
    prospective.artProfile = accepted != nullptr && accepted->artProfile.has_value()
                                 ? *accepted->artProfile
                                 : intent.artProfile.value_or(std::string{});
    if (accepted != nullptr) {
        prospective.lensStatus = accepted->lensStatus;
        prospective.geometry = accepted->geometry;
    }
    std::optional<std::string> preEncodedResult;
    try {
        if (prospective.lensStatus &&
            (!prospective.lensStatus->is_object() ||
             hasNonFiniteNumber(*prospective.lensStatus))) {
            throw std::invalid_argument("lensStatus must be a finite JSON object");
        }
        if (prospective.geometry &&
            (!prospective.geometry->is_object() ||
             hasNonFiniteNumber(*prospective.geometry))) {
            throw std::invalid_argument("geometry must be a finite JSON object");
        }
        preEncodedResult = encodeRenderIntentResult(id, prospective);
    } catch (const std::exception&) {
        return encodeError(
            id, "internal_error",
            "render.intent: invalid accepted response context (must be valid "
            "UTF-8 JSON objects with finite numbers)");
    }

    // Queue the preview job before committing the coordinator watermark. The
    // snapshot is restored with a noexcept swap if the coordinator rejects the
    // intent (including its allocation-failure path).
    std::optional<protocol::JobScheduler> schedulerSnapshot;
    std::optional<std::string> supersededEvent;
    if (scheduler_ != nullptr) {
        try {
            schedulerSnapshot.emplace(*scheduler_);
        } catch (const std::bad_alloc&) {
            return encodeError(id, "internal_error",
                               "render.intent: scheduler snapshot allocation failed");
        }
        protocol::JobSubmitResult scheduled;
        try {
            scheduled = scheduler_->submit(
                intent.sessionId, intent.kind(), intent.generation,
                toJobPriority(intent.effectivePriority()));
        } catch (const std::bad_alloc&) {
            scheduler_->swap(*schedulerSnapshot);
            return encodeError(id, "internal_error",
                               "render.intent: scheduler allocation failed");
        }
        using protocol::JobSubmitStatus;
        switch (scheduled.status) {
        case JobSubmitStatus::Accepted:
            break;
        case JobSubmitStatus::Stale:
            return encodeError(
                id, "stale_generation",
                "render.intent.generation: generation is not greater than the "
                "accepted watermark of this stream");
        case JobSubmitStatus::SessionNotOpen:
            return invalidIntent(id,
                                 "render.intent.sessionId: session is not open");
        case JobSubmitStatus::InvalidSessionId:
            return invalidIntent(id,
                                 "render.intent.sessionId: invalid session id");
        case JobSubmitStatus::InvalidKind:
            return invalidIntent(id, "render.intent.view.kind: invalid stream kind");
        case JobSubmitStatus::InvalidGeneration:
            return invalidIntent(id,
                                 "render.intent.generation: invalid generation");
        case JobSubmitStatus::InvalidPriority:
            return invalidIntent(id, "render.intent.priority: invalid priority");
        case JobSubmitStatus::AllocationFailed:
            return encodeError(id, "internal_error",
                               "render.intent: scheduler allocation failed");
        }
        if (scheduled.cancellation &&
            scheduled.cancellation->reason ==
                protocol::CancelReason::Superseded) {
            if (renderEvents_.size() >= ::captraw::rpc::CoreRpcDispatcher::
                                            kRenderEventCapacity) {
                scheduler_->swap(*schedulerSnapshot);
                return encodeError(id, "internal_error",
                                   "render.intent: render event queue full");
            }
            RenderSupersededV2 event;
            event.sessionId = intent.sessionId;
            event.generation = scheduled.cancellation->job.generation;
            event.jobId =
                "core-job-" + std::to_string(scheduled.cancellation->job.id);
            event.kind = scheduled.cancellation->job.kind;
            event.supersededBy = intent.generation;
            try {
                supersededEvent = encodeRenderSupersededV2(event);
                renderEvents_.reserve(renderEvents_.size() + 1u);
            } catch (const std::exception&) {
                scheduler_->swap(*schedulerSnapshot);
                return encodeError(id, "internal_error",
                                   "render.intent: event allocation failed");
            }
        }
    }

    const protocol::IntentSubmitResult submitted =
        coordinator_.submitIntent(intent.sessionId, intent.kind(),
                                  intent.generation);
    using protocol::IntentSubmitStatus;
    if (submitted.status != IntentSubmitStatus::Accepted &&
        scheduler_ != nullptr) {
        scheduler_->swap(*schedulerSnapshot);
    }
    switch (submitted.status) {
    case IntentSubmitStatus::Accepted: {
        // preEncodedResult was produced successfully above; moving the string
        // is noexcept and cannot fail after the coordinator changed state.
        // Capacity for a supersession event was reserved before submitIntent.
        if (supersededEvent.has_value()) {
            renderEvents_.push_back(std::move(*supersededEvent));
        }
        return *std::move(preEncodedResult);
    }
    case IntentSubmitStatus::Stale:
        return encodeError(
            id, "stale_generation",
            "render.intent.generation: generation is not greater than the "
            "accepted watermark of this stream");
    case IntentSubmitStatus::SessionNotOpen:
        return invalidIntent(id,
                             "render.intent.sessionId: session is not open");
    case IntentSubmitStatus::InvalidSessionId:
        return invalidIntent(id,
                             "render.intent.sessionId: invalid session id");
    case IntentSubmitStatus::InvalidKind:
        return invalidIntent(id, "render.intent.view.kind: invalid stream kind");
    case IntentSubmitStatus::InvalidGeneration:
        return invalidIntent(
            id, "render.intent.generation: invalid generation");
    case IntentSubmitStatus::AllocationFailed:
        return encodeError(id, "internal_error",
                           "render.intent: allocation failed");
    }
    return encodeError(id, "internal_error",
                       "render.intent: unexpected coordinator status");
}

std::string CoreRpcDispatcher::handleAck(const nlohmann::json& id,
                                         const FrameAckV2& ack) {
    const protocol::AckResult result = coordinator_.ackFrame(
        protocol::FrameAck{ack.leaseId, ack.sessionId, ack.generation});
    using protocol::AckStatus;
    switch (result.status) {
    case AckStatus::InvalidLeaseId:
        return encodeError(id, CodecErrorCode::InvalidRequest,
                           "frame.ack.leaseId: invalid lease id");
    case AckStatus::InvalidSessionId:
        return encodeError(id, CodecErrorCode::InvalidRequest,
                           "frame.ack.sessionId: invalid session id");
    case AckStatus::InvalidGeneration:
        return encodeError(id, CodecErrorCode::InvalidRequest,
                           "frame.ack.generation: invalid generation");
    case AckStatus::Acknowledged:
    case AckStatus::AlreadyAcknowledged:
    case AckStatus::Expired:
    case AckStatus::Released:
    case AckStatus::UnknownLease:
    case AckStatus::IdentityMismatch:
        return encodeFrameAckResult(id, ack.leaseId, result.acknowledged);
    }
    return encodeError(id, "internal_error",
                       "frame.ack: unexpected coordinator status");
}

std::vector<std::string> CoreRpcDispatcher::takeRenderEvents() {
    std::vector<std::string> drained = std::move(renderEvents_);
    renderEvents_.clear();
    return drained;
}

JobFailureStatus CoreRpcDispatcher::failJob(
    std::uint64_t jobId, std::string_view code, std::string_view message,
    std::optional<bool> retryable) {
    if (scheduler_ == nullptr) return JobFailureStatus::InvalidState;
    const protocol::RenderJob* running = scheduler_->job(jobId);
    if (running == nullptr) return JobFailureStatus::NotFound;
    if (!scheduler_->isRunning(jobId)) {
        return JobFailureStatus::InvalidState;
    }
    if (renderEvents_.size() >= kRenderEventCapacity) {
        return JobFailureStatus::QueueFull;
    }
    RenderErrorV2 event;
    std::string encoded;
    try {
        event.sessionId = running->sessionId;
        event.generation = running->generation;
        event.jobId = "core-job-" + std::to_string(running->id);
        event.kind = running->kind;
        event.code.assign(code.data(), code.size());
        event.message.assign(message.data(), message.size());
        event.retryable = retryable;
        encoded = encodeRenderErrorV2(event);
        renderEvents_.reserve(renderEvents_.size() + 1u);
    } catch (const std::invalid_argument&) {
        return JobFailureStatus::InvalidArgument;
    } catch (const std::bad_alloc&) {
        return JobFailureStatus::AllocationFailed;
    }
    if (scheduler_->completeJob(jobId) !=
        protocol::JobCompleteStatus::Completed) {
        return JobFailureStatus::InvalidState;
    }
    renderEvents_.push_back(std::move(encoded));
    return JobFailureStatus::Queued;
}

} // namespace captraw::rpc
