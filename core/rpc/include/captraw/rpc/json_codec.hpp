// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// CaptRAW Shell-Core v2 JSON Lines request codec and shape validation layer.
// This is a pure in-memory, single-threaded value codec: it parses and
// validates JSON text/values and encodes JSON text. It never performs I/O,
// never emits events, never talks to IntentCoordinator, and never touches
// sessions, leases, rendering, pixels or files.
//
// Source of truth: docs/PROTOCOL-V2.md and packages/contracts/render-v2.ts
// (parseRenderIntentV2 / parseFrameAckV2 / parseRenderIntentResultV2 /
// parseFrameAckResultV2). See README.md for the validation table and the
// documented differences (Unicode trim, English diagnostics, nlohmann typing).
#ifndef CAPTRAW_RPC_JSON_CODEC_HPP
#define CAPTRAW_RPC_JSON_CODEC_HPP

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include <nlohmann/json.hpp>

#include "captraw/protocol/common.hpp"

namespace captraw::rpc {

inline constexpr std::int32_t kProtocolMajorV2 = 2;

// JavaScript Number.MAX_SAFE_INTEGER == 2^53 - 1. Identical to
// captraw::protocol::kMaxGeneration, kept here so the codec documents its own
// numeric bound.
inline constexpr std::int64_t kMaxSafeInteger = 9007199254740991LL;

static_assert(kMaxSafeInteger == protocol::kMaxGeneration,
              "codec safe-integer bound must match the protocol generation bound");

// Wire strings are returned by toWire(); enum numeric values are internal.
enum class DisplayColorSpaceV2 : std::uint8_t {
    Srgb,            // "srgb"
    DisplayP3,       // "display-p3"
    DisplayP3Linear, // "display-p3-linear"
    Rec709Linear     // "rec709-linear"
};

enum class OutputPreviewColorSpaceV2 : std::uint8_t {
    Srgb,         // "srgb"
    AdobeRgb,     // "adobe-rgb"
    ProphotoRgb,  // "prophoto-rgb"
    DisplayP3,    // "display-p3"
    Rec2020       // "rec2020"
};

enum class RenderPriorityV2 : std::uint8_t {
    Interactive, // "interactive"
    Detail,      // "detail"
    Background   // "background"
};

// Stable error codes of this codec. Upper protocol layers use the generic
// encodeError(id, code, message) overload for their own codes such as
// "stale_generation", "lease_not_found" or "lease_expired".
enum class CodecErrorCode : std::uint8_t {
    ParseError,     // "parse_error": line is not one complete JSON value
    InvalidRequest, // "invalid_request": envelope or params shape invalid
    UnknownMethod   // "unknown_method": method is not render.intent/frame.ack
};

std::string_view toWire(DisplayColorSpaceV2 value) noexcept;
std::string_view toWire(OutputPreviewColorSpaceV2 value) noexcept;
std::string_view toWire(RenderPriorityV2 value) noexcept;
std::string_view toWire(CodecErrorCode value) noexcept;
std::string_view toWire(protocol::StreamKind value) noexcept;

// Default priority derived from the view kind when the intent omits priority:
// fit -> interactive, detail -> detail. Invalid enum values map to interactive.
inline constexpr RenderPriorityV2 defaultPriorityV2(protocol::StreamKind kind) noexcept {
    return kind == protocol::StreamKind::Detail ? RenderPriorityV2::Detail
                                                : RenderPriorityV2::Interactive;
}

// A request id is echoed verbatim. Accepted JSON types: any string (including
// the empty string) or any safe integer in [-(2^53-1), 2^53-1]. Fractions,
// booleans, null, arrays, objects and out-of-range numbers are rejected.
[[nodiscard]] bool isValidRequestId(const nlohmann::json& value) noexcept;

// Decode/validation failure. `code` is stable; `message` is diagnostic
// (English, "<path>: <reason>", e.g. "render.intent.generation: ...").
// `id` is the request id to echo in an error envelope: a valid string/safe
// integer id when one could be determined, otherwise JSON null. Direct
// decoders (decodeRenderIntentV2, decodeFrameAckV2, ...) always leave it null
// because they do not see an envelope.
struct CodecError {
    CodecErrorCode code = CodecErrorCode::InvalidRequest;
    std::string message;
    nlohmann::json id = nullptr;
};

// Result of a decode/validation call: exactly one of T or CodecError.
template <typename T>
using CodecResult = std::variant<T, CodecError>;

// RenderIntentV2.view. `x/y/width/height` are meaningful only for
// protocol::StreamKind::Detail; for Fit they are zero.
struct RenderViewV2 {
    protocol::StreamKind kind = protocol::StreamKind::Fit;
    std::int64_t x = 0;      // detail: non-negative safe integer
    std::int64_t y = 0;      // detail: non-negative safe integer
    std::int64_t width = 0;  // detail: positive safe integer
    std::int64_t height = 0; // detail: positive safe integer
};

// RenderIntentV2.layers. Each field keeps missing vs false distinct
// (nullopt = omitted, false/true = explicit boolean); both missing and false
// mean "layer not requested". `sampling` only toggles sampling mode; sample
// values still travel through the separate sample* RPCs.
struct RenderLayersV2 {
    std::optional<bool> mask;
    std::optional<bool> luminance;
    std::optional<bool> sampling;
};

// Decoded RenderIntentV2 (params of `render.intent`).
struct RenderIntentV2 {
    std::string sessionId;                       // required, non-blank after JS trim
    std::int64_t generation = 0;                 // required, 1 .. 2^53-1
    nlohmann::json adjustments;                  // required JSON object, opaque snapshot
    std::optional<std::string> artProfile;       // optional, non-blank string
    RenderViewV2 view;                           // required object
    DisplayColorSpaceV2 displayColorSpace = DisplayColorSpaceV2::Srgb; // required
    std::optional<OutputPreviewColorSpaceV2> outputPreview;
    std::optional<RenderLayersV2> layers;
    std::optional<std::string> maskId;           // optional, non-blank string
    std::optional<RenderPriorityV2> priority;    // explicit only; omitted = derived
    // Whole params object exactly as decoded (debug / pass-through). The
    // adjustments member is the validated opaque snapshot to forward.
    nlohmann::json raw;

    // Stream/view kind (fit or detail).
    [[nodiscard]] protocol::StreamKind kind() const noexcept { return view.kind; }

    // Explicit priority when present, otherwise the kind default (fit ->
    // interactive, detail -> detail).
    [[nodiscard]] RenderPriorityV2 effectivePriority() const noexcept {
        return priority.value_or(defaultPriorityV2(view.kind));
    }
};

// Decoded FrameAckV2 (params of `frame.ack`). Exactly leaseId, sessionId and
// generation; a valid shape is accepted even if it names an unknown, expired
// or mismatched lease (the coordinator answers acknowledged=false for those).
struct FrameAckV2 {
    std::string leaseId;           // required, non-blank string
    std::string sessionId;         // required, non-blank string
    std::int64_t generation = 0;   // required, 1 .. 2^53-1
    nlohmann::json raw;            // whole params object as decoded
};

// Decoded RenderIntentResultV2 (result of a successful `render.intent`).
// lensStatus and geometry are opaque JSON objects (v1 fields are not checked
// here), preserved verbatim so they can be re-encoded unchanged.
struct RenderIntentResultV2 {
    std::string sessionId;              // required, non-blank string
    std::int64_t generation = 0;        // required, 1 .. 2^53-1
    std::string artProfile;             // required, ANY string (empty allowed)
    std::optional<nlohmann::json> lensStatus; // optional JSON object
    std::optional<nlohmann::json> geometry;   // optional JSON object
};

// FrameAckResultV2 (result of a successful `frame.ack`).
struct FrameAckResultV2 {
    std::string leaseId;      // required, non-blank string
    bool acknowledged = false;
};

enum class RequestMethod : std::uint8_t {
    RenderIntent, // "render.intent"
    FrameAck      // "frame.ack"
};

std::string_view toWire(RequestMethod value) noexcept;

// One decoded request line `{ "id", "method", "params" }`. `payload`
// determines the method: holds RenderIntentV2 for render.intent and FrameAckV2
// for frame.ack.
struct DecodedRequestV2 {
    nlohmann::json id; // validated request id (string or safe integer), echoed verbatim
    std::variant<RenderIntentV2, FrameAckV2> payload;

    [[nodiscard]] RequestMethod method() const noexcept {
        return std::holds_alternative<RenderIntentV2>(payload)
                   ? RequestMethod::RenderIntent
                   : RequestMethod::FrameAck;
    }
};

// ---------------------------------------------------------------------------
// Decoders: never throw for malformed input values; invalid shapes return a
// CodecError with code InvalidRequest and a path-prefixed diagnostic.
// ---------------------------------------------------------------------------

// Validate params of `render.intent` (path root "render.intent").
[[nodiscard]] CodecResult<RenderIntentV2> decodeRenderIntentV2(const nlohmann::json& params);

// Validate params of `frame.ack` (path root "frame.ack").
[[nodiscard]] CodecResult<FrameAckV2> decodeFrameAckV2(const nlohmann::json& params);

// Validate result of `render.intent` (path root "render.intent.result").
[[nodiscard]] CodecResult<RenderIntentResultV2> decodeRenderIntentResultV2(
    const nlohmann::json& result);

// Validate result of `frame.ack` (path root "frame.ack.result").
[[nodiscard]] CodecResult<FrameAckResultV2> decodeFrameAckResultV2(
    const nlohmann::json& result);

// Decode one JSON Lines request string (the caller/transport is responsible
// for splitting lines and removing the trailing '\n'; a trailing '\r' from
// CRLF is plain JSON whitespace and accepted). The whole input must be one
// complete JSON value: trailing garbage, a second JSON value, empty input or
// JSON syntax errors yield ParseError with id null. Envelope shape errors
// yield InvalidRequest; unknown method names yield UnknownMethod. Both echo
// the request id when a valid one was present.
[[nodiscard]] CodecResult<DecodedRequestV2> decodeRequestLine(std::string_view line);

// ---------------------------------------------------------------------------
// Encoders: compact single-line UTF-8 JSON (no whitespace, no trailing
// newline). Strings are escaped by nlohmann::json, so caller text cannot
// inject fields or line breaks. Envelopes are built id-first; object member
// order is not part of the wire contract. Invalid programmer inputs throw
// std::invalid_argument (allocation failure propagates as std::bad_alloc).
// ---------------------------------------------------------------------------

// `{ "id": id, "result": result }`. `id` must be a string or safe integer.
[[nodiscard]] std::string encodeResult(const nlohmann::json& id, const nlohmann::json& result);

// `{ "id": id, "error": { "code": code, "message": message } }`. `id` may be
// a string, a safe integer, or null (unknown/missing request id). `code` and
// `message` must be non-blank strings.
[[nodiscard]] std::string encodeError(const nlohmann::json& id, std::string_view code,
                                      std::string_view message);
[[nodiscard]] std::string encodeError(const nlohmann::json& id, CodecErrorCode code,
                                      std::string_view message);
[[nodiscard]] std::string encodeError(const CodecError& error);

// `{ "id": id, "result": { "leaseId": leaseId, "acknowledged": bool } }`.
// `id` must be a string or safe integer; `leaseId` must be non-blank.
[[nodiscard]] std::string encodeFrameAckResult(const nlohmann::json& id,
                                               std::string_view leaseId,
                                               bool acknowledged);
[[nodiscard]] std::string encodeFrameAckResult(const nlohmann::json& id,
                                               const FrameAckResultV2& result);

// `{ "id": id, "result": RenderIntentResultV2 }`. The result is validated
// (sessionId non-blank, generation positive safe integer, artProfile any
// string, lensStatus/geometry JSON objects when present) and optional fields
// that are nullopt are omitted.
[[nodiscard]] std::string encodeRenderIntentResult(const nlohmann::json& id,
                                                   const RenderIntentResultV2& result);

} // namespace captraw::rpc

#endif // CAPTRAW_RPC_JSON_CODEC_HPP
