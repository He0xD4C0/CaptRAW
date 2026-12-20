// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// CaptRAW Shell-Core v2 JSON codec and strict validation for the
// `render.terminal` event and the FrameLeaseV2 attachments it carries.
// This is a pure in-memory, single-threaded value codec: it never performs
// I/O, never emits or delivers events, never talks to IntentCoordinator, and
// never touches sessions, lease tables, timers, rendering, pixels or files.
//
// Source of truth: packages/contracts/render-v2.ts (validateFrameLease,
// validateHistogram, validateTrace, validateCurveHistogram, the terminal
// branch of parseRenderEventV2) and docs/PROTOCOL-V2.md "render.terminal 与
// 多附件 FrameLeaseV2". See README.md for the validation table and the
// documented differences (Unicode trim, English diagnostics, nlohmann typing).
#ifndef CAPTRAW_RPC_TERMINAL_CODEC_HPP
#define CAPTRAW_RPC_TERMINAL_CODEC_HPP

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

#include "captraw/protocol/common.hpp"
#include "captraw/rpc/json_codec.hpp"

namespace captraw::rpc {

// Histogram shape fixed by the contract: 3 channels (R, G, B), 256 bins each.
inline constexpr std::size_t kHistogramChannelsV2 = 3;
inline constexpr std::size_t kHistogramBinsV2 = 256;

// FrameLeaseV2.encoding / colorSpace (wire strings via toWire below).
enum class FrameEncodingV2 : std::uint8_t {
    Rgba8,          // "rgba8": 4 tightly packed bytes per pixel
    Rgba16floatLe   // "rgba16float-le": 8 bytes per pixel, little-endian half floats
};

// The contract's FrameColorSpaceV2 set. OutputPreviewColorSpaceV2 (from
// json_codec.hpp) is a different, wider set used only for lease.outputProfile.
enum class FrameColorSpaceV2 : std::uint8_t {
    Srgb,            // "srgb"
    DisplayP3,       // "display-p3"
    DisplayP3Linear, // "display-p3-linear"
    Rec709Linear     // "rec709-linear"
};

// Wire strings for the enums added here. protocol::LeaseRole and
// protocol::StreamKind reuse the protocol spelling. An out-of-range enum cast
// maps to an empty string; the encoders reject such values.
std::string_view toWire(FrameEncodingV2 value) noexcept;
std::string_view toWire(FrameColorSpaceV2 value) noexcept;
std::string_view toWire(protocol::LeaseRole value) noexcept;

// Bytes per pixel for each encoding (4 or 8). Out-of-range casts return 0.
[[nodiscard]] constexpr std::uint32_t frameBytesPerPixel(FrameEncodingV2 encoding) noexcept {
    return encoding == FrameEncodingV2::Rgba8
               ? 4u
               : (encoding == FrameEncodingV2::Rgba16floatLe ? 8u : 0u);
}

// docs/PROTOCOL-V2.md compatibility table: rgba8 -> srgb only;
// rgba16float-le -> display-p3 / display-p3-linear / rec709-linear.
[[nodiscard]] bool isFrameColorSpaceCompatible(FrameEncodingV2 encoding,
                                               FrameColorSpaceV2 colorSpace) noexcept;

// Exactly 3 channels (R, G, B) of exactly 256 non-negative safe-integer
// counts. Indexed [channel][bin].
using HistogramV2 = std::vector<std::vector<std::int64_t>>;

// Terminal curveHistogram. The outer std::optional distinguishes an omitted
// field (nullopt) from an explicit JSON null (engaged outer optional holding
// an empty inner optional). An inner optional holding a vector is a JSON
// number[] (an empty vector is the valid empty array; TS imposes no length
// limit).
using CurveHistogramV2 = std::optional<std::vector<double>>;

// Terminal trace: metric name -> finite non-negative JS number. Names are
// open; an empty map is the valid empty object. Values are stored as C++
// double (JS Number), so a JSON integer metric such as 30 re-encodes as 30.0.
using PreviewTraceV2 = std::map<std::string, double>;

// Decoded FrameLeaseV2 (also used as input to encodeFrameLeaseV2).
// Optional fields keep missing vs present distinct: nullopt = omitted.
// Explicit JSON null for maskId/outputProfile/histogram is rejected and is
// never representable here.
struct FrameLeaseV2 {
    std::string leaseId;                        // required, non-blank after JS trim
    std::string sessionId;                      // required, non-blank after JS trim
    std::int64_t generation = 0;                // required, 1 .. 2^53-1
    protocol::StreamKind kind = protocol::StreamKind::Fit; // required, fit | detail
    protocol::LeaseRole role = protocol::LeaseRole::Base;  // required, base | mask | luminance | linear
    std::int64_t x = 0;                         // required, 0 .. 2^53-1
    std::int64_t y = 0;                         // required, 0 .. 2^53-1
    std::int64_t width = 0;                     // required, 1 .. 2^53-1
    std::int64_t height = 0;                    // required, 1 .. 2^53-1
    std::int64_t rowBytes = 0;                  // required, positive, == width * bytesPerPixel
    FrameEncodingV2 encoding = FrameEncodingV2::Rgba8;         // required
    FrameColorSpaceV2 colorSpace = FrameColorSpaceV2::Srgb;    // required, compatible with encoding
    std::optional<std::string> maskId;          // optional; only role=mask; non-blank when present
    std::optional<OutputPreviewColorSpaceV2> outputProfile; // optional; only role=linear
    std::optional<HistogramV2> histogram;       // optional; 3 x 256 non-negative safe-integer counts
    // Whole lease object as decoded (debug / pass-through). Ignored by the
    // encoder, which rebuilds the wire object from the typed fields above.
    nlohmann::json raw;
};

// Decoded render.terminal event (also used as input to encodeRenderTerminalV2).
struct RenderTerminalV2 {
    std::string sessionId;                      // required, non-blank; must match every lease
    std::int64_t generation = 0;                // required, 1 .. 2^53-1; must match every lease
    std::string jobId;                          // required, non-blank
    protocol::StreamKind kind = protocol::StreamKind::Fit; // required; must match every lease
    std::int64_t fullWidth = 0;                 // required, 1 .. 2^53-1
    std::int64_t fullHeight = 0;                // required, 1 .. 2^53-1
    std::vector<FrameLeaseV2> leases;           // required, non-empty, exactly one Base, each other role at most once, any order
    std::optional<double> elapsedMs;            // optional, finite non-negative (omitted = nullopt)
    std::optional<CurveHistogramV2> curveHistogram; // optional; nullopt = omitted, engaged+nullopt = JSON null
    std::optional<PreviewTraceV2> trace;        // optional, object with finite non-negative values (empty object valid)
    nlohmann::json raw;                         // whole event object as decoded; ignored by the encoder
};

// Decoded render.error event (TS RenderErrorEventV2). kind and retryable are
// optional: nullopt means the member was omitted; explicit JSON null is
// rejected and never representable.
struct RenderErrorV2 {
    std::string sessionId;                      // required, non-blank after JS trim
    std::int64_t generation = 0;                // required, 1 .. 2^53-1
    std::string jobId;                          // required, non-blank
    std::optional<protocol::StreamKind> kind;   // optional; if present must be fit or detail
    std::string code;                           // required, non-blank (preserved verbatim)
    std::string message;                        // required, non-blank (preserved verbatim)
    std::optional<bool> retryable;              // optional boolean; omitted = nullopt
    nlohmann::json raw;                         // whole event object as decoded; ignored by encoder
};

// Decoded render.superseded event (TS RenderSupersededEventV2).
struct RenderSupersededV2 {
    std::string sessionId;                      // required, non-blank
    std::int64_t generation = 0;                // required, 1 .. 2^53-1 (replaced generation)
    std::string jobId;                          // required, non-blank
    protocol::StreamKind kind = protocol::StreamKind::Fit; // required
    std::int64_t supersededBy = 0;              // required, > generation and <= 2^53-1
    nlohmann::json raw;                         // whole event object as decoded; ignored by encoder
};

using RenderEventV2 = std::variant<RenderTerminalV2, RenderErrorV2, RenderSupersededV2>;

// ---------------------------------------------------------------------------
// Decoders: never throw for malformed input values; invalid shapes return a
// CodecError with code InvalidRequest, id null, and an English diagnostic
// "<path>: <reason>". Path roots: standalone lease "frame.lease" (matching
// parseFrameLeaseV2); terminal "render.terminal", each nested lease
// "render.terminal.leases[i]", histogram bins "....histogram[c][b]", trace
// metrics "render.terminal.trace.<key>"; error "render.error"; superseded
// "render.superseded"; generic dispatcher root "render.event". Validation
// order mirrors the TS functions; see README.md.
// ---------------------------------------------------------------------------

// Validate a standalone FrameLeaseV2 value (path root "frame.lease").
[[nodiscard]] CodecResult<FrameLeaseV2> decodeFrameLeaseV2(const nlohmann::json& value);

// Validate a render.terminal event (path root "render.terminal"). The event
// member must be exactly the string "render.terminal"; only the terminal
// event shape is handled here (use decodeRenderErrorV2 /
// decodeRenderSupersededV2 or the generic decodeRenderEventV2 for all three).
[[nodiscard]] CodecResult<RenderTerminalV2> decodeRenderTerminalV2(const nlohmann::json& value);

// Alias of decodeRenderTerminalV2 (same semantics and diagnostics).
[[nodiscard]] CodecResult<RenderTerminalV2> decodeRenderTerminalEvent(const nlohmann::json& value);

// Validate a render.error event (path root "render.error").
[[nodiscard]] CodecResult<RenderErrorV2> decodeRenderErrorV2(const nlohmann::json& value);

// Validate a render.superseded event (path root "render.superseded").
[[nodiscard]] CodecResult<RenderSupersededV2> decodeRenderSupersededV2(const nlohmann::json& value);

// Generic event decoder mirroring TS parseRenderEventV2: non-object root ->
// "render.event"; missing/unknown event -> "render.event.event"; then
// dispatches to the matching dedicated decoder (whose child paths are kept).
[[nodiscard]] CodecResult<RenderEventV2> decodeRenderEventV2(const nlohmann::json& value);

// ---------------------------------------------------------------------------
// Encoders: compact single-line UTF-8 JSON (no whitespace, no trailing
// newline), member order is nlohmann's lexicographic key order and is not part
// of the wire contract. Strings are escaped by nlohmann::json, so caller text
// cannot inject fields or line breaks. The wire object is rebuilt from the
// typed fields (raw is ignored), then checked with the same decoder: any
// protocol-invalid programmer input throws std::invalid_argument with the
// decoder's path-prefixed diagnostic. Hand-built strings containing malformed
// UTF-8 are not converted: nlohmann::json::dump() rejects them with
// nlohmann::json::type_error. Optional nullopt fields are omitted; an engaged
// curveHistogram holding nullopt encodes as JSON null. Allocation failure
// propagates as std::bad_alloc.
// ---------------------------------------------------------------------------

// Encode one FrameLeaseV2 object as compact JSON.
[[nodiscard]] std::string encodeFrameLeaseV2(const FrameLeaseV2& lease);

// Encode one render.terminal event as compact JSON.
[[nodiscard]] std::string encodeRenderTerminalV2(const RenderTerminalV2& event);

// Alias of encodeRenderTerminalV2.
[[nodiscard]] std::string encodeRenderTerminalEvent(const RenderTerminalV2& event);

// Encode one render.error event as compact JSON; protocol-invalid typed input
// throws std::invalid_argument with "encodeRenderErrorV2: " + decoder message.
// Hand-built malformed UTF-8 strings are rejected by dump() as type_error.
[[nodiscard]] std::string encodeRenderErrorV2(const RenderErrorV2& event);

// Encode one render.superseded event as compact JSON; protocol-invalid typed
// input throws std::invalid_argument with "encodeRenderSupersededV2: " + message.
// Hand-built malformed UTF-8 strings are rejected by dump() as type_error.
[[nodiscard]] std::string encodeRenderSupersededV2(const RenderSupersededV2& event);

} // namespace captraw::rpc

#endif // CAPTRAW_RPC_TERMINAL_CODEC_HPP
