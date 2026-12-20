// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/rpc/terminal_codec.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace captraw::rpc {
namespace {

using Json = nlohmann::json;

constexpr std::string_view kLeasePath = "frame.lease";
constexpr std::string_view kTerminalPath = "render.terminal";

CodecError invalidRequest(std::string_view path, std::string_view reason) {
    return CodecError{CodecErrorCode::InvalidRequest,
                      std::string(path) + ": " + std::string(reason), nullptr};
}

std::string childPath(std::string_view base, std::string_view key) {
    std::string path;
    path.reserve(base.size() + 1 + key.size());
    path.append(base);
    path.push_back('.');
    path.append(key);
    return path;
}

std::string indexPath(std::string_view base, std::size_t index) {
    std::string path(base);
    path.push_back('[');
    path.append(std::to_string(index));
    path.push_back(']');
    return path;
}

// ECMAScript WhiteSpace + LineTerminator code points, i.e. the set removed by
// String.prototype.trim(). String IDs must contain at least one code point
// outside this set. ASCII whitespace (space, \t, \n, \r, \f, \v) is a subset,
// so every identifier accepted here also passes IntentCoordinator's
// ASCII-whitespace identifier check.
bool isJsWhitespace(char32_t codePoint) noexcept {
    switch (codePoint) {
        case 0x0009: // TAB
        case 0x000A: // LF
        case 0x000B: // VT
        case 0x000C: // FF
        case 0x000D: // CR
        case 0x0020: // SPACE
        case 0x00A0: // NO-BREAK SPACE
        case 0x1680: // OGHAM SPACE MARK
        case 0x2028: // LINE SEPARATOR
        case 0x2029: // PARAGRAPH SEPARATOR
        case 0x202F: // NARROW NO-BREAK SPACE
        case 0x205F: // MEDIUM MATHEMATICAL SPACE
        case 0x3000: // IDEOGRAPHIC SPACE
        case 0xFEFF: // ZERO WIDTH NO-BREAK SPACE (BOM)
            return true;
        default:
            return codePoint >= 0x2000 && codePoint <= 0x200A; // EN QUAD .. HAIR SPACE
    }
}

// True when `value` contains at least one code point that JS trim() keeps.
// Strings arriving from nlohmann::json parsing are valid UTF-8. Malformed
// bytes are possible only for hand-built nlohmann values; this helper decodes
// them permissively (most count as content, but overlong encodings of a
// whitespace code point are treated as whitespace). Do not rely on that
// unspecified behavior for invalid UTF-8: encoders reject it through dump().
bool hasNonTrimmedContent(std::string_view value) noexcept {
    std::size_t index = 0;
    while (index < value.size()) {
        const unsigned char lead = static_cast<unsigned char>(value[index]);
        char32_t codePoint = 0;
        std::size_t length = 1;
        if (lead < 0x80) {
            codePoint = lead;
        } else if ((lead & 0xE0) == 0xC0) {
            codePoint = lead & 0x1F;
            length = 2;
        } else if ((lead & 0xF0) == 0xE0) {
            codePoint = lead & 0x0F;
            length = 3;
        } else if ((lead & 0xF8) == 0xF0) {
            codePoint = lead & 0x07;
            length = 4;
        } else {
            return true;
        }
        if (index + length > value.size()) {
            return true;
        }
        for (std::size_t offset = 1; offset < length; ++offset) {
            const unsigned char next = static_cast<unsigned char>(value[index + offset]);
            if ((next & 0xC0) != 0x80) {
                return true;
            }
            codePoint = (codePoint << 6) | (next & 0x3F);
        }
        if (!isJsWhitespace(codePoint)) {
            return true;
        }
        index += length;
    }
    return false;
}

// JS Number.isSafeInteger semantics after JSON parsing: the value must be a
// JSON number whose exact IEEE-754 double value is integral and lies in
// [minimum, 2^53-1]. Fractional tokens (1.5), out-of-range integers
// (2^53, uint64 values, ...) and non-numbers are rejected. Integral floats
// such as 7.0 or 1e3 are accepted, as in JS. The double is converted to
// int64 only after the range check, so no float-to-integer overflow occurs.
// NaN/Infinity cannot be produced by JSON text parsing (nlohmann rejects
// them), but hand-built nlohmann values are rejected here as well.
bool readSafeInteger(const nlohmann::json& value, std::int64_t minimum,
                     std::int64_t* output) noexcept {
    if (!value.is_number()) {
        return false;
    }
    if (value.is_number_unsigned()) {
        const std::uint64_t raw = value.get<std::uint64_t>();
        if (raw > static_cast<std::uint64_t>(kMaxSafeInteger)) {
            return false;
        }
        const std::int64_t parsed = static_cast<std::int64_t>(raw);
        if (parsed < minimum) {
            return false;
        }
        *output = parsed;
        return true;
    }
    if (value.is_number_integer()) {
        const std::int64_t parsed = value.get<std::int64_t>();
        if (parsed < minimum || parsed > kMaxSafeInteger) {
            return false;
        }
        *output = parsed;
        return true;
    }
    // number_float
    const double raw = value.get<double>();
    if (!std::isfinite(raw) || std::trunc(raw) != raw) {
        return false;
    }
    const double lower = static_cast<double>(minimum);
    const double upper = static_cast<double>(kMaxSafeInteger); // exact: 2^53 - 1
    if (raw < lower || raw > upper) {
        return false;
    }
    // raw is finite, integral and in [minimum, 2^53-1]; every integer in that
    // interval is exactly representable as int64, so the conversion is safe
    // and lossless.
    *output = static_cast<std::int64_t>(raw);
    return true;
}

bool isNonBlankString(const nlohmann::json& value) noexcept {
    return value.is_string() && hasNonTrimmedContent(value.get_ref<const std::string&>());
}

// Finite non-negative JS number: any JSON number type whose double value is
// finite and not less than zero. Negative zero passes (as in JS, -0 < 0 is
// false); NaN and +/-Infinity (hand-built values only) are rejected.
bool readNonNegativeFinite(const nlohmann::json& value, double* output) noexcept {
    if (!value.is_number()) {
        return false;
    }
    const double raw = value.get<double>();
    if (!std::isfinite(raw) || raw < 0.0) {
        return false;
    }
    *output = raw;
    return true;
}

std::optional<CodecError> checkOnlyKeys(const nlohmann::json& object,
                                        std::initializer_list<std::string_view> allowed,
                                        std::string_view path) {
    for (auto it = object.begin(); it != object.end(); ++it) {
        const std::string_view key = it.key();
        bool known = false;
        for (const std::string_view candidate : allowed) {
            if (key == candidate) {
                known = true;
                break;
            }
        }
        if (!known) {
            return invalidRequest(childPath(path, key),
                                  "unknown field not allowed by this protocol version");
        }
    }
    return std::nullopt;
}

std::optional<CodecError> readIntegerField(const nlohmann::json& object,
                                           std::string_view path, const char* key,
                                           std::int64_t minimum,
                                           std::int64_t& output) {
    const char* reason = minimum > 0
                             ? "must be a positive safe integer (1..2^53-1)"
                             : "must be a non-negative safe integer (0..2^53-1)";
    const auto it = object.find(key);
    if (it == object.end() || !readSafeInteger(*it, minimum, &output)) {
        return invalidRequest(childPath(path, key), reason);
    }
    return std::nullopt;
}

std::optional<protocol::StreamKind> parseStreamKind(std::string_view value) noexcept {
    if (value == "fit") return protocol::StreamKind::Fit;
    if (value == "detail") return protocol::StreamKind::Detail;
    return std::nullopt;
}

std::optional<protocol::LeaseRole> parseLeaseRole(std::string_view value) noexcept {
    if (value == "base") return protocol::LeaseRole::Base;
    if (value == "mask") return protocol::LeaseRole::Mask;
    if (value == "luminance") return protocol::LeaseRole::Luminance;
    if (value == "linear") return protocol::LeaseRole::Linear;
    return std::nullopt;
}

std::optional<FrameEncodingV2> parseEncoding(std::string_view value) noexcept {
    if (value == "rgba8") return FrameEncodingV2::Rgba8;
    if (value == "rgba16float-le") return FrameEncodingV2::Rgba16floatLe;
    return std::nullopt;
}

std::optional<FrameColorSpaceV2> parseColorSpace(std::string_view value) noexcept {
    if (value == "srgb") return FrameColorSpaceV2::Srgb;
    if (value == "display-p3") return FrameColorSpaceV2::DisplayP3;
    if (value == "display-p3-linear") return FrameColorSpaceV2::DisplayP3Linear;
    if (value == "rec709-linear") return FrameColorSpaceV2::Rec709Linear;
    return std::nullopt;
}

std::optional<OutputPreviewColorSpaceV2> parseOutputProfile(
    std::string_view value) noexcept {
    if (value == "srgb") return OutputPreviewColorSpaceV2::Srgb;
    if (value == "adobe-rgb") return OutputPreviewColorSpaceV2::AdobeRgb;
    if (value == "prophoto-rgb") return OutputPreviewColorSpaceV2::ProphotoRgb;
    if (value == "display-p3") return OutputPreviewColorSpaceV2::DisplayP3;
    if (value == "rec2020") return OutputPreviewColorSpaceV2::Rec2020;
    return std::nullopt;
}

// Builders use these strict wire mappings; an out-of-range enum cast maps to
// an empty string, which the decoder rejects (so the encoder throws).
std::string_view encodingWire(FrameEncodingV2 value) noexcept {
    switch (value) {
        case FrameEncodingV2::Rgba8: return "rgba8";
        case FrameEncodingV2::Rgba16floatLe: return "rgba16float-le";
    }
    return {};
}

std::string_view colorSpaceWire(FrameColorSpaceV2 value) noexcept {
    switch (value) {
        case FrameColorSpaceV2::Srgb: return "srgb";
        case FrameColorSpaceV2::DisplayP3: return "display-p3";
        case FrameColorSpaceV2::DisplayP3Linear: return "display-p3-linear";
        case FrameColorSpaceV2::Rec709Linear: return "rec709-linear";
    }
    return {};
}

std::string_view roleWire(protocol::LeaseRole value) noexcept {
    switch (value) {
        case protocol::LeaseRole::Base: return "base";
        case protocol::LeaseRole::Mask: return "mask";
        case protocol::LeaseRole::Luminance: return "luminance";
        case protocol::LeaseRole::Linear: return "linear";
    }
    return {};
}

std::string_view kindWire(protocol::StreamKind value) noexcept {
    switch (value) {
        case protocol::StreamKind::Fit: return "fit";
        case protocol::StreamKind::Detail: return "detail";
    }
    return {};
}

std::string_view outputProfileWire(OutputPreviewColorSpaceV2 value) noexcept {
    switch (value) {
        case OutputPreviewColorSpaceV2::Srgb: return "srgb";
        case OutputPreviewColorSpaceV2::AdobeRgb: return "adobe-rgb";
        case OutputPreviewColorSpaceV2::ProphotoRgb: return "prophoto-rgb";
        case OutputPreviewColorSpaceV2::DisplayP3: return "display-p3";
        case OutputPreviewColorSpaceV2::Rec2020: return "rec2020";
    }
    return {};
}

std::optional<CodecError> decodeHistogram(const nlohmann::json& value,
                                          std::string_view path,
                                          HistogramV2& output) {
    if (!value.is_array()) {
        return invalidRequest(path, "must be an array of 3 channels with 256 bins each");
    }
    if (value.size() != kHistogramChannelsV2) {
        return invalidRequest(path, "must contain exactly 3 channels");
    }
    HistogramV2 histogram(kHistogramChannelsV2);
    for (std::size_t channel = 0; channel < kHistogramChannelsV2; ++channel) {
        const std::string channelPath = indexPath(path, channel);
        const nlohmann::json& bins = value[channel];
        if (!bins.is_array()) {
            return invalidRequest(channelPath, "must be an array of 256 bins");
        }
        if (bins.size() != kHistogramBinsV2) {
            return invalidRequest(channelPath, "must contain exactly 256 bins");
        }
        std::vector<std::int64_t> counts(kHistogramBinsV2, 0);
        for (std::size_t bin = 0; bin < kHistogramBinsV2; ++bin) {
            if (!readSafeInteger(bins[bin], 0, &counts[bin])) {
                return invalidRequest(indexPath(channelPath, bin),
                                      "must be a non-negative safe integer count");
            }
        }
        histogram[channel] = std::move(counts);
    }
    output = std::move(histogram);
    return std::nullopt;
}

// Validate one lease at `path` (TS validateFrameLease order):
// object -> unknown keys -> leaseId -> sessionId -> generation -> kind -> role
// -> x -> y -> width -> height -> encoding -> colorSpace -> encoding/colorSpace
// compatibility -> rowBytes -> width*bytesPerPixel safe -> tight rowBytes ->
// rowBytes*height safe -> maskId (role, then non-blank) -> outputProfile (role,
// then enum) -> histogram.
std::optional<CodecError> decodeLeaseInto(const nlohmann::json& value,
                                          std::string_view path,
                                          FrameLeaseV2& output) {
    if (!value.is_object()) {
        return invalidRequest(path, "must be a JSON object");
    }
    if (auto error = checkOnlyKeys(value,
                                   {"leaseId", "sessionId", "generation", "kind", "role",
                                    "x", "y", "width", "height", "rowBytes", "encoding",
                                    "colorSpace", "maskId", "outputProfile", "histogram"},
                                   path)) {
        return error;
    }

    FrameLeaseV2 lease;

    const auto leaseIdIt = value.find("leaseId");
    if (leaseIdIt == value.end() || !isNonBlankString(*leaseIdIt)) {
        return invalidRequest(childPath(path, "leaseId"), "must be a non-empty string");
    }
    lease.leaseId = leaseIdIt->get<std::string>();

    const auto sessionIt = value.find("sessionId");
    if (sessionIt == value.end() || !isNonBlankString(*sessionIt)) {
        return invalidRequest(childPath(path, "sessionId"), "must be a non-empty string");
    }
    lease.sessionId = sessionIt->get<std::string>();

    const auto generationIt = value.find("generation");
    if (generationIt == value.end() ||
        !readSafeInteger(*generationIt, 1, &lease.generation)) {
        return invalidRequest(childPath(path, "generation"),
                              "generation must be a positive safe integer (1..2^53-1)");
    }

    const auto kindIt = value.find("kind");
    if (kindIt == value.end() || !kindIt->is_string()) {
        return invalidRequest(childPath(path, "kind"), "must be fit or detail");
    }
    const auto kind = parseStreamKind(kindIt->get_ref<const std::string&>());
    if (!kind) {
        return invalidRequest(childPath(path, "kind"), "must be fit or detail");
    }
    lease.kind = *kind;

    const auto roleIt = value.find("role");
    if (roleIt == value.end() || !roleIt->is_string()) {
        return invalidRequest(childPath(path, "role"),
                              "must be one of base / mask / luminance / linear");
    }
    const auto role = parseLeaseRole(roleIt->get_ref<const std::string&>());
    if (!role) {
        return invalidRequest(childPath(path, "role"),
                              "must be one of base / mask / luminance / linear");
    }
    lease.role = *role;

    if (auto error = readIntegerField(value, path, "x", 0, lease.x)) {
        return error;
    }
    if (auto error = readIntegerField(value, path, "y", 0, lease.y)) {
        return error;
    }
    if (auto error = readIntegerField(value, path, "width", 1, lease.width)) {
        return error;
    }
    if (auto error = readIntegerField(value, path, "height", 1, lease.height)) {
        return error;
    }

    const auto encodingIt = value.find("encoding");
    if (encodingIt == value.end() || !encodingIt->is_string()) {
        return invalidRequest(childPath(path, "encoding"),
                              "must be one of rgba8 / rgba16float-le");
    }
    const auto encoding = parseEncoding(encodingIt->get_ref<const std::string&>());
    if (!encoding) {
        return invalidRequest(childPath(path, "encoding"),
                              "must be one of rgba8 / rgba16float-le");
    }
    lease.encoding = *encoding;

    const auto colorIt = value.find("colorSpace");
    if (colorIt == value.end() || !colorIt->is_string()) {
        return invalidRequest(childPath(path, "colorSpace"),
                              "must be one of srgb / display-p3 / display-p3-linear / rec709-linear");
    }
    const auto colorSpace = parseColorSpace(colorIt->get_ref<const std::string&>());
    if (!colorSpace) {
        return invalidRequest(childPath(path, "colorSpace"),
                              "must be one of srgb / display-p3 / display-p3-linear / rec709-linear");
    }
    lease.colorSpace = *colorSpace;

    if (!isFrameColorSpaceCompatible(lease.encoding, lease.colorSpace)) {
        return invalidRequest(childPath(path, "colorSpace"),
                              std::string("encoding ") + std::string(encodingWire(lease.encoding)) +
                                  " does not accept " + std::string(colorSpaceWire(lease.colorSpace)));
    }

    if (auto error = readIntegerField(value, path, "rowBytes", 1, lease.rowBytes)) {
        return error;
    }

    const std::int64_t bytesPerPixel = static_cast<std::int64_t>(frameBytesPerPixel(lease.encoding));
    if (lease.width > kMaxSafeInteger / bytesPerPixel) {
        return invalidRequest(childPath(path, "width"),
                              "rowBytes = width * bytesPerPixel exceeds the safe integer range");
    }
    const std::int64_t expectedRowBytes = lease.width * bytesPerPixel;
    if (lease.rowBytes != expectedRowBytes) {
        return invalidRequest(childPath(path, "rowBytes"),
                              "must be tightly packed and equal width * bytesPerPixel (expected " +
                                  std::to_string(expectedRowBytes) + ")");
    }
    if (lease.rowBytes > kMaxSafeInteger / lease.height) {
        return invalidRequest(childPath(path, "height"),
                              "rowBytes * height exceeds the safe integer range");
    }

    if (const auto maskIt = value.find("maskId"); maskIt != value.end()) {
        if (lease.role != protocol::LeaseRole::Mask) {
            return invalidRequest(childPath(path, "maskId"),
                                  "maskId is only allowed on a role=mask lease");
        }
        if (!isNonBlankString(*maskIt)) {
            return invalidRequest(childPath(path, "maskId"), "must be a non-empty string");
        }
        lease.maskId = maskIt->get<std::string>();
    }

    if (const auto profileIt = value.find("outputProfile"); profileIt != value.end()) {
        if (lease.role != protocol::LeaseRole::Linear) {
            return invalidRequest(childPath(path, "outputProfile"),
                                  "outputProfile is only allowed on a role=linear lease");
        }
        if (!profileIt->is_string()) {
            return invalidRequest(childPath(path, "outputProfile"),
                                  "must be one of srgb / adobe-rgb / prophoto-rgb / display-p3 / rec2020");
        }
        const auto profile = parseOutputProfile(profileIt->get_ref<const std::string&>());
        if (!profile) {
            return invalidRequest(childPath(path, "outputProfile"),
                                  "must be one of srgb / adobe-rgb / prophoto-rgb / display-p3 / rec2020");
        }
        lease.outputProfile = *profile;
    }

    if (const auto histogramIt = value.find("histogram"); histogramIt != value.end()) {
        HistogramV2 histogram;
        if (auto error = decodeHistogram(*histogramIt, childPath(path, "histogram"), histogram)) {
            return error;
        }
        lease.histogram = std::move(histogram);
    }

    lease.raw = value;
    output = std::move(lease);
    return std::nullopt;
}

Json leaseToJson(const FrameLeaseV2& lease) {
    Json body = Json::object();
    body["leaseId"] = lease.leaseId;
    body["sessionId"] = lease.sessionId;
    body["generation"] = lease.generation;
    body["kind"] = std::string(kindWire(lease.kind));
    body["role"] = std::string(roleWire(lease.role));
    body["x"] = lease.x;
    body["y"] = lease.y;
    body["width"] = lease.width;
    body["height"] = lease.height;
    body["rowBytes"] = lease.rowBytes;
    body["encoding"] = std::string(encodingWire(lease.encoding));
    body["colorSpace"] = std::string(colorSpaceWire(lease.colorSpace));
    if (lease.maskId) {
        body["maskId"] = *lease.maskId;
    }
    if (lease.outputProfile) {
        body["outputProfile"] = std::string(outputProfileWire(*lease.outputProfile));
    }
    if (lease.histogram) {
        Json channels = Json::array();
        for (const auto& channel : *lease.histogram) {
            Json bins = Json::array();
            for (const std::int64_t count : channel) {
                bins.push_back(count);
            }
            channels.push_back(std::move(bins));
        }
        body["histogram"] = std::move(channels);
    }
    return body;
}

Json terminalToJson(const RenderTerminalV2& event) {
    Json body = Json::object();
    body["event"] = "render.terminal";
    body["sessionId"] = event.sessionId;
    body["generation"] = event.generation;
    body["jobId"] = event.jobId;
    body["kind"] = std::string(kindWire(event.kind));
    body["fullWidth"] = event.fullWidth;
    body["fullHeight"] = event.fullHeight;
    Json leases = Json::array();
    for (const FrameLeaseV2& lease : event.leases) {
        leases.push_back(leaseToJson(lease));
    }
    body["leases"] = std::move(leases);
    if (event.elapsedMs) {
        body["elapsedMs"] = *event.elapsedMs;
    }
    if (event.curveHistogram) {
        if (!event.curveHistogram->has_value()) {
            body["curveHistogram"] = nullptr; // explicit JSON null
        } else {
            Json samples = Json::array();
            for (const double sample : **event.curveHistogram) {
                samples.push_back(sample);
            }
            body["curveHistogram"] = std::move(samples);
        }
    }
    if (event.trace) {
        Json trace = Json::object();
        for (const auto& entry : *event.trace) {
            trace[entry.first] = entry.second;
        }
        body["trace"] = std::move(trace);
    }
    return body;
}

Json errorToJson(const RenderErrorV2& event) {
    Json body = Json::object();
    body["event"] = "render.error";
    body["sessionId"] = event.sessionId;
    body["generation"] = event.generation;
    body["jobId"] = event.jobId;
    if (event.kind) {
        body["kind"] = std::string(kindWire(*event.kind));
    }
    body["code"] = event.code;
    body["message"] = event.message;
    if (event.retryable) {
        body["retryable"] = *event.retryable;
    }
    return body;
}

Json supersededToJson(const RenderSupersededV2& event) {
    Json body = Json::object();
    body["event"] = "render.superseded";
    body["sessionId"] = event.sessionId;
    body["generation"] = event.generation;
    body["jobId"] = event.jobId;
    body["kind"] = std::string(kindWire(event.kind));
    body["supersededBy"] = event.supersededBy;
    return body;
}

} // namespace

std::string_view toWire(FrameEncodingV2 value) noexcept { return encodingWire(value); }
std::string_view toWire(FrameColorSpaceV2 value) noexcept { return colorSpaceWire(value); }
std::string_view toWire(protocol::LeaseRole value) noexcept { return roleWire(value); }

bool isFrameColorSpaceCompatible(FrameEncodingV2 encoding,
                                 FrameColorSpaceV2 colorSpace) noexcept {
    switch (encoding) {
        case FrameEncodingV2::Rgba8:
            return colorSpace == FrameColorSpaceV2::Srgb;
        case FrameEncodingV2::Rgba16floatLe:
            return colorSpace == FrameColorSpaceV2::DisplayP3 ||
                   colorSpace == FrameColorSpaceV2::DisplayP3Linear ||
                   colorSpace == FrameColorSpaceV2::Rec709Linear;
    }
    return false;
}

CodecResult<FrameLeaseV2> decodeFrameLeaseV2(const nlohmann::json& value) {
    FrameLeaseV2 lease;
    if (auto error = decodeLeaseInto(value, kLeasePath, lease)) {
        return *error;
    }
    return lease;
}

CodecResult<RenderTerminalV2> decodeRenderTerminalV2(const nlohmann::json& value) {
    if (!value.is_object()) {
        return invalidRequest(kTerminalPath, "must be a JSON object");
    }
    // TS parseRenderEventV2 selects the terminal branch by event.event before
    // onlyKeys; this dedicated decoder reports the same rejection at
    // render.terminal.event.
    const auto eventIt = value.find("event");
    if (eventIt == value.end() || !eventIt->is_string() ||
        eventIt->get_ref<const std::string&>() != "render.terminal") {
        return invalidRequest(childPath(kTerminalPath, "event"),
                              "must be the string \"render.terminal\"");
    }
    if (auto error = checkOnlyKeys(value,
                                   {"event", "sessionId", "generation", "jobId", "kind",
                                    "fullWidth", "fullHeight", "leases", "elapsedMs",
                                    "curveHistogram", "trace"},
                                   kTerminalPath)) {
        return *error;
    }

    RenderTerminalV2 output;

    const auto sessionIt = value.find("sessionId");
    if (sessionIt == value.end() || !isNonBlankString(*sessionIt)) {
        return invalidRequest(childPath(kTerminalPath, "sessionId"),
                              "must be a non-empty string");
    }
    output.sessionId = sessionIt->get<std::string>();

    const auto generationIt = value.find("generation");
    if (generationIt == value.end() ||
        !readSafeInteger(*generationIt, 1, &output.generation)) {
        return invalidRequest(childPath(kTerminalPath, "generation"),
                              "generation must be a positive safe integer (1..2^53-1)");
    }

    const auto jobIt = value.find("jobId");
    if (jobIt == value.end() || !isNonBlankString(*jobIt)) {
        return invalidRequest(childPath(kTerminalPath, "jobId"),
                              "must be a non-empty string");
    }
    output.jobId = jobIt->get<std::string>();

    const auto kindIt = value.find("kind");
    if (kindIt == value.end() || !kindIt->is_string()) {
        return invalidRequest(childPath(kTerminalPath, "kind"), "must be fit or detail");
    }
    const auto kind = parseStreamKind(kindIt->get_ref<const std::string&>());
    if (!kind) {
        return invalidRequest(childPath(kTerminalPath, "kind"), "must be fit or detail");
    }
    output.kind = *kind;

    if (auto error = readIntegerField(value, kTerminalPath, "fullWidth", 1, output.fullWidth)) {
        return *error;
    }
    if (auto error = readIntegerField(value, kTerminalPath, "fullHeight", 1, output.fullHeight)) {
        return *error;
    }

    const auto leasesIt = value.find("leases");
    if (leasesIt == value.end() || !leasesIt->is_array() || leasesIt->empty()) {
        return invalidRequest(childPath(kTerminalPath, "leases"),
                              "must be a non-empty array of FrameLeaseV2");
    }
    const std::string leasesPath = childPath(kTerminalPath, "leases");
    output.leases.reserve(leasesIt->size());

    std::size_t baseCount = 0;
    bool seenMask = false;
    bool seenLuminance = false;
    bool seenLinear = false;
    for (std::size_t index = 0; index < leasesIt->size(); ++index) {
        const std::string leasePath = indexPath(leasesPath, index);
        FrameLeaseV2 lease;
        if (auto error = decodeLeaseInto((*leasesIt)[index], leasePath, lease)) {
            return *error;
        }
        if (lease.sessionId != output.sessionId) {
            return invalidRequest(childPath(leasePath, "sessionId"),
                                  "must match the terminal event sessionId");
        }
        if (lease.generation != output.generation) {
            return invalidRequest(childPath(leasePath, "generation"),
                                  "must match the terminal event generation");
        }
        if (lease.kind != output.kind) {
            return invalidRequest(childPath(leasePath, "kind"),
                                  "must match the terminal event kind");
        }
        if (lease.role == protocol::LeaseRole::Base) {
            if (baseCount > 0) {
                return invalidRequest(childPath(leasePath, "role"),
                                      "render.terminal may contain only one role=base lease");
            }
            ++baseCount;
        } else {
            bool* seen = nullptr;
            switch (lease.role) {
                case protocol::LeaseRole::Mask: seen = &seenMask; break;
                case protocol::LeaseRole::Luminance: seen = &seenLuminance; break;
                case protocol::LeaseRole::Linear: seen = &seenLinear; break;
                case protocol::LeaseRole::Base: break; // handled above
            }
            if (seen == nullptr) {
                return invalidRequest(childPath(leasePath, "role"), "unknown lease role");
            }
            if (*seen) {
                return invalidRequest(childPath(leasePath, "role"),
                                      std::string("role=") + std::string(roleWire(lease.role)) +
                                          " is duplicated in render.terminal");
            }
            *seen = true;
        }
        output.leases.push_back(std::move(lease));
    }
    if (baseCount != 1) {
        return invalidRequest(leasesPath, "must contain exactly one role=base lease");
    }

    if (const auto elapsedIt = value.find("elapsedMs"); elapsedIt != value.end()) {
        double elapsed = 0.0;
        if (!readNonNegativeFinite(*elapsedIt, &elapsed)) {
            return invalidRequest(childPath(kTerminalPath, "elapsedMs"),
                                  "must be a finite non-negative number");
        }
        output.elapsedMs = elapsed;
    }

    if (const auto curveIt = value.find("curveHistogram"); curveIt != value.end()) {
        const std::string curvePath = childPath(kTerminalPath, "curveHistogram");
        if (curveIt->is_null()) {
            // Outer engaged, inner nullopt: explicit JSON null (distinct from
            // the field being absent).
            output.curveHistogram = CurveHistogramV2{};
        } else if (curveIt->is_array()) {
            std::vector<double> samples;
            samples.reserve(curveIt->size()); // TS imposes no length limit
            for (std::size_t index = 0; index < curveIt->size(); ++index) {
                double sample = 0.0;
                if (!readNonNegativeFinite((*curveIt)[index], &sample)) {
                    return invalidRequest(indexPath(curvePath, index),
                                          "must be a finite non-negative number");
                }
                samples.push_back(sample);
            }
            output.curveHistogram = CurveHistogramV2{std::move(samples)};
        } else {
            return invalidRequest(curvePath,
                                  "must be an array of finite non-negative numbers or null");
        }
    }

    if (const auto traceIt = value.find("trace"); traceIt != value.end()) {
        const std::string tracePath = childPath(kTerminalPath, "trace");
        if (!traceIt->is_object()) {
            return invalidRequest(tracePath, "must be a JSON object");
        }
        PreviewTraceV2 trace;
        for (auto member = traceIt->begin(); member != traceIt->end(); ++member) {
            double metric = 0.0;
            if (!readNonNegativeFinite(member.value(), &metric)) {
                return invalidRequest(childPath(tracePath, member.key()),
                                      "must be a finite non-negative number");
            }
            trace.emplace(member.key(), metric);
        }
        output.trace = std::move(trace);
    }

    output.raw = value;
    return output;
}

CodecResult<RenderTerminalV2> decodeRenderTerminalEvent(const nlohmann::json& value) {
    return decodeRenderTerminalV2(value);
}

CodecResult<RenderErrorV2> decodeRenderErrorV2(const nlohmann::json& value) {
    if (!value.is_object()) {
        return invalidRequest("render.error", "must be a JSON object");
    }
    const auto eventIt = value.find("event");
    if (eventIt == value.end() || !eventIt->is_string() ||
        eventIt->get_ref<const std::string&>() != "render.error") {
        return invalidRequest("render.error.event",
                              "must be the string \"render.error\"");
    }
    if (auto error = checkOnlyKeys(value,
                                   {"event", "sessionId", "generation", "jobId", "kind",
                                    "code", "message", "retryable"},
                                   "render.error")) {
        return *error;
    }

    RenderErrorV2 output;
    const auto sessionIt = value.find("sessionId");
    if (sessionIt == value.end() || !isNonBlankString(*sessionIt)) {
        return invalidRequest("render.error.sessionId",
                              "must be a non-empty string");
    }
    output.sessionId = sessionIt->get<std::string>();

    if (auto error = readIntegerField(value, "render.error", "generation", 1,
                                      output.generation)) {
        return *error;
    }

    const auto jobIt = value.find("jobId");
    if (jobIt == value.end() || !isNonBlankString(*jobIt)) {
        return invalidRequest("render.error.jobId", "must be a non-empty string");
    }
    output.jobId = jobIt->get<std::string>();

    if (const auto kindIt = value.find("kind"); kindIt != value.end()) {
        if (!kindIt->is_string()) {
            return invalidRequest("render.error.kind", "must be fit or detail");
        }
        const auto kind = parseStreamKind(kindIt->get_ref<const std::string&>());
        if (!kind) {
            return invalidRequest("render.error.kind", "must be fit or detail");
        }
        output.kind = *kind;
    }

    const auto codeIt = value.find("code");
    if (codeIt == value.end() || !isNonBlankString(*codeIt)) {
        return invalidRequest("render.error.code", "must be a non-empty string");
    }
    output.code = codeIt->get<std::string>();

    const auto messageIt = value.find("message");
    if (messageIt == value.end() || !isNonBlankString(*messageIt)) {
        return invalidRequest("render.error.message", "must be a non-empty string");
    }
    output.message = messageIt->get<std::string>();

    if (const auto retryableIt = value.find("retryable"); retryableIt != value.end()) {
        if (!retryableIt->is_boolean()) {
            return invalidRequest("render.error.retryable", "must be a boolean");
        }
        output.retryable = retryableIt->get<bool>();
    }

    output.raw = value;
    return output;
}

CodecResult<RenderSupersededV2> decodeRenderSupersededV2(const nlohmann::json& value) {
    if (!value.is_object()) {
        return invalidRequest("render.superseded", "must be a JSON object");
    }
    const auto eventIt = value.find("event");
    if (eventIt == value.end() || !eventIt->is_string() ||
        eventIt->get_ref<const std::string&>() != "render.superseded") {
        return invalidRequest("render.superseded.event",
                              "must be the string \"render.superseded\"");
    }
    if (auto error = checkOnlyKeys(value,
                                   {"event", "sessionId", "generation", "jobId", "kind",
                                    "supersededBy"},
                                   "render.superseded")) {
        return *error;
    }

    RenderSupersededV2 output;
    const auto sessionIt = value.find("sessionId");
    if (sessionIt == value.end() || !isNonBlankString(*sessionIt)) {
        return invalidRequest("render.superseded.sessionId",
                              "must be a non-empty string");
    }
    output.sessionId = sessionIt->get<std::string>();

    if (auto error = readIntegerField(value, "render.superseded", "generation", 1,
                                      output.generation)) {
        return *error;
    }

    const auto jobIt = value.find("jobId");
    if (jobIt == value.end() || !isNonBlankString(*jobIt)) {
        return invalidRequest("render.superseded.jobId",
                              "must be a non-empty string");
    }
    output.jobId = jobIt->get<std::string>();

    const auto kindIt = value.find("kind");
    if (kindIt == value.end() || !kindIt->is_string()) {
        return invalidRequest("render.superseded.kind", "must be fit or detail");
    }
    const auto kind = parseStreamKind(kindIt->get_ref<const std::string&>());
    if (!kind) {
        return invalidRequest("render.superseded.kind", "must be fit or detail");
    }
    output.kind = *kind;

    if (auto error = readIntegerField(value, "render.superseded", "supersededBy", 1,
                                      output.supersededBy)) {
        return *error;
    }
    if (output.supersededBy <= output.generation) {
        return invalidRequest("render.superseded.supersededBy",
                              "must be greater than generation");
    }

    output.raw = value;
    return output;
}

CodecResult<RenderEventV2> decodeRenderEventV2(const nlohmann::json& value) {
    if (!value.is_object()) {
        return invalidRequest("render.event", "must be a JSON object");
    }
    const auto eventIt = value.find("event");
    if (eventIt == value.end() || !eventIt->is_string()) {
        return invalidRequest("render.event.event",
                              "must be one of render.terminal / render.error / render.superseded");
    }
    const std::string& event = eventIt->get_ref<const std::string&>();
    if (event == "render.terminal") {
        auto decoded = decodeRenderTerminalV2(value);
        if (const auto* error = std::get_if<CodecError>(&decoded)) {
            return *error;
        }
        return RenderEventV2{std::get<RenderTerminalV2>(decoded)};
    }
    if (event == "render.error") {
        auto decoded = decodeRenderErrorV2(value);
        if (const auto* error = std::get_if<CodecError>(&decoded)) {
            return *error;
        }
        return RenderEventV2{std::get<RenderErrorV2>(decoded)};
    }
    if (event == "render.superseded") {
        auto decoded = decodeRenderSupersededV2(value);
        if (const auto* error = std::get_if<CodecError>(&decoded)) {
            return *error;
        }
        return RenderEventV2{std::get<RenderSupersededV2>(decoded)};
    }
    return invalidRequest("render.event.event",
                          "must be one of render.terminal / render.error / render.superseded");
}

std::string encodeFrameLeaseV2(const FrameLeaseV2& lease) {
    Json body = leaseToJson(lease);
    const auto checked = decodeFrameLeaseV2(body);
    if (const auto* error = std::get_if<CodecError>(&checked)) {
        throw std::invalid_argument("encodeFrameLeaseV2: " + error->message);
    }
    return body.dump();
}

std::string encodeRenderTerminalV2(const RenderTerminalV2& event) {
    Json body = terminalToJson(event);
    const auto checked = decodeRenderTerminalV2(body);
    if (const auto* error = std::get_if<CodecError>(&checked)) {
        throw std::invalid_argument("encodeRenderTerminalV2: " + error->message);
    }
    return body.dump();
}

std::string encodeRenderTerminalEvent(const RenderTerminalV2& event) {
    return encodeRenderTerminalV2(event);
}

std::string encodeRenderErrorV2(const RenderErrorV2& event) {
    Json body = errorToJson(event);
    const auto checked = decodeRenderErrorV2(body);
    if (const auto* error = std::get_if<CodecError>(&checked)) {
        throw std::invalid_argument("encodeRenderErrorV2: " + error->message);
    }
    return body.dump();
}

std::string encodeRenderSupersededV2(const RenderSupersededV2& event) {
    Json body = supersededToJson(event);
    const auto checked = decodeRenderSupersededV2(body);
    if (const auto* error = std::get_if<CodecError>(&checked)) {
        throw std::invalid_argument("encodeRenderSupersededV2: " + error->message);
    }
    return body.dump();
}

} // namespace captraw::rpc
