// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/rpc/json_codec.hpp"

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

namespace captraw::rpc {
namespace {

using OrderedJson = nlohmann::ordered_json;

constexpr std::string_view kIntentPath = "render.intent";
constexpr std::string_view kAckPath = "frame.ack";
constexpr std::string_view kIntentResultPath = "render.intent.result";
constexpr std::string_view kAckResultPath = "frame.ack.result";
constexpr std::string_view kRequestPath = "request";

CodecError invalidRequest(std::string_view path, std::string_view reason,
                          nlohmann::json id = nullptr) {
    return CodecError{CodecErrorCode::InvalidRequest,
                      std::string(path) + ": " + std::string(reason), std::move(id)};
}

CodecError parseFailure(std::string_view reason) {
    return CodecError{CodecErrorCode::ParseError,
                      std::string(kRequestPath) + ": " + std::string(reason), nullptr};
}

// Keep the wire error envelope always encodable. nlohmann stores raw string
// bytes and its dump() rejects invalid UTF-8, so text copied from an exception
// message or an unvalidated parsed string must not be forwarded verbatim.
bool isValidUtf8(std::string_view text) noexcept {
    std::size_t index = 0;
    while (index < text.size()) {
        const auto lead = static_cast<unsigned char>(text[index]);
        if (lead < 0x80) {
            ++index;
            continue;
        }
        std::size_t length = 0;
        std::uint32_t codePoint = 0;
        if ((lead & 0xE0) == 0xC0) {
            length = 2;
            codePoint = lead & 0x1Fu;
            if (codePoint < 2) {
                return false;
            }
        } else if ((lead & 0xF0) == 0xE0) {
            length = 3;
            codePoint = lead & 0x0Fu;
        } else if ((lead & 0xF8) == 0xF0) {
            length = 4;
            codePoint = lead & 0x07u;
            if (codePoint > 4) {
                return false;
            }
        } else {
            return false;
        }
        if (index + length > text.size()) {
            return false;
        }
        for (std::size_t offset = 1; offset < length; ++offset) {
            const auto continuation =
                static_cast<unsigned char>(text[index + offset]);
            if ((continuation & 0xC0) != 0x80) {
                return false;
            }
            codePoint = (codePoint << 6) | (continuation & 0x3Fu);
        }
        if ((length == 3 && codePoint < 0x800) ||
            (length == 4 && codePoint < 0x10000) ||
            (codePoint >= 0xD800 && codePoint <= 0xDFFF) ||
            codePoint > 0x10FFFF) {
            return false;
        }
        index += length;
    }
    return true;
}

// Count structural nesting outside strings to reject pathological input
// before nlohmann's recursive parser can exhaust the thread stack. The bound
// is a CaptRAW transport-safety limit, not a JavaScript JSON.parse rule.
constexpr std::size_t kMaxJsonNesting = 256;

bool exceedsJsonNesting(std::string_view text) noexcept {
    std::size_t depth = 0;
    bool inString = false;
    bool escaped = false;
    for (const char raw : text) {
        const auto c = static_cast<unsigned char>(raw);
        if (inString) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                inString = false;
            }
            continue;
        }
        if (c == '"') {
            inString = true;
        } else if (c == '{' || c == '[') {
            if (++depth > kMaxJsonNesting) {
                return true;
            }
        } else if ((c == '}' || c == ']') && depth > 0) {
            --depth;
        }
    }
    return false;
}

CodecError attachId(CodecError error, nlohmann::json id) {
    error.id = std::move(id);
    return error;
}

std::string childPath(std::string_view base, std::string_view key) {
    std::string path;
    path.reserve(base.size() + 1 + key.size());
    path.append(base);
    path.push_back('.');
    path.append(key);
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
// Strings arriving from nlohmann::json parsing are valid UTF-8; malformed
// bytes (possible only for hand-built nlohmann values) count as content.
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

std::optional<DisplayColorSpaceV2> parseDisplayColorSpace(std::string_view value) noexcept {
    if (value == "srgb") return DisplayColorSpaceV2::Srgb;
    if (value == "display-p3") return DisplayColorSpaceV2::DisplayP3;
    if (value == "display-p3-linear") return DisplayColorSpaceV2::DisplayP3Linear;
    if (value == "rec709-linear") return DisplayColorSpaceV2::Rec709Linear;
    return std::nullopt;
}

std::optional<OutputPreviewColorSpaceV2> parseOutputPreview(
    std::string_view value) noexcept {
    if (value == "srgb") return OutputPreviewColorSpaceV2::Srgb;
    if (value == "adobe-rgb") return OutputPreviewColorSpaceV2::AdobeRgb;
    if (value == "prophoto-rgb") return OutputPreviewColorSpaceV2::ProphotoRgb;
    if (value == "display-p3") return OutputPreviewColorSpaceV2::DisplayP3;
    if (value == "rec2020") return OutputPreviewColorSpaceV2::Rec2020;
    return std::nullopt;
}

std::optional<RenderPriorityV2> parsePriority(std::string_view value) noexcept {
    if (value == "interactive") return RenderPriorityV2::Interactive;
    if (value == "detail") return RenderPriorityV2::Detail;
    if (value == "background") return RenderPriorityV2::Background;
    return std::nullopt;
}

std::optional<CodecError> decodeView(const nlohmann::json& intent, RenderViewV2& output) {
    const std::string viewPath = childPath(kIntentPath, "view");
    const auto viewIt = intent.find("view");
    if (viewIt == intent.end() || !viewIt->is_object()) {
        return invalidRequest(viewPath, "must be a JSON object");
    }
    const nlohmann::json& viewValue = *viewIt;
    const auto kindIt = viewValue.find("kind");
    if (kindIt == viewValue.end() || !kindIt->is_string()) {
        return invalidRequest(childPath(viewPath, "kind"), "must be fit or detail");
    }
    const std::string& kindText = kindIt->get_ref<const std::string&>();
    if (kindText == "fit") {
        if (auto error = checkOnlyKeys(viewValue, {"kind"}, viewPath)) {
            return error;
        }
        output = RenderViewV2{}; // fit: x/y/width/height have no meaning and stay 0
        return std::nullopt;
    }
    if (kindText == "detail") {
        if (auto error = checkOnlyKeys(viewValue, {"kind", "x", "y", "width", "height"},
                                       viewPath)) {
            return error;
        }
        RenderViewV2 detail;
        detail.kind = protocol::StreamKind::Detail;
        if (auto error = readIntegerField(viewValue, viewPath, "x", 0, detail.x)) {
            return error;
        }
        if (auto error = readIntegerField(viewValue, viewPath, "y", 0, detail.y)) {
            return error;
        }
        if (auto error = readIntegerField(viewValue, viewPath, "width", 1, detail.width)) {
            return error;
        }
        if (auto error = readIntegerField(viewValue, viewPath, "height", 1, detail.height)) {
            return error;
        }
        output = detail;
        return std::nullopt;
    }
    return invalidRequest(childPath(viewPath, "kind"), "must be fit or detail");
}

std::optional<CodecError> decodeLayers(const nlohmann::json& intent,
                                       std::optional<RenderLayersV2>& output) {
    const auto layersIt = intent.find("layers");
    if (layersIt == intent.end()) {
        return std::nullopt;
    }
    const std::string layersPath = childPath(kIntentPath, "layers");
    if (!layersIt->is_object()) {
        return invalidRequest(layersPath, "must be a JSON object");
    }
    if (auto error = checkOnlyKeys(*layersIt, {"mask", "luminance", "sampling"},
                                   layersPath)) {
        return error;
    }
    RenderLayersV2 layers;
    const auto readLayer = [&layersIt, &layersPath](
                               const char* key,
                               std::optional<bool>& target) -> std::optional<CodecError> {
        const auto it = layersIt->find(key);
        if (it == layersIt->end()) {
            return std::nullopt;
        }
        if (!it->is_boolean()) {
            return invalidRequest(childPath(layersPath, key), "must be a boolean");
        }
        target = it->get<bool>();
        return std::nullopt;
    };
    if (auto error = readLayer("mask", layers.mask)) {
        return error;
    }
    if (auto error = readLayer("luminance", layers.luminance)) {
        return error;
    }
    if (auto error = readLayer("sampling", layers.sampling)) {
        return error;
    }
    output = layers;
    return std::nullopt;
}

void requireSuccessId(const nlohmann::json& id, const char* functionName) {
    if (!isValidRequestId(id)) {
        throw std::invalid_argument(std::string(functionName) +
                                    ": id must be a JSON string or safe integer");
    }
}

void requireNonBlank(std::string_view value, const char* functionName, const char* field) {
    if (!hasNonTrimmedContent(value)) {
        throw std::invalid_argument(std::string(functionName) + ": " + field +
                                    " must be a non-blank string");
    }
}

OrderedJson renderIntentResultBody(const RenderIntentResultV2& result) {
    if (!hasNonTrimmedContent(result.sessionId)) {
        throw std::invalid_argument(
            "encodeRenderIntentResult: sessionId must be a non-blank string");
    }
    if (result.generation < 1 || result.generation > kMaxSafeInteger) {
        throw std::invalid_argument(
            "encodeRenderIntentResult: generation must be a positive safe integer");
    }
    if (result.lensStatus && !result.lensStatus->is_object()) {
        throw std::invalid_argument(
            "encodeRenderIntentResult: lensStatus must be a JSON object");
    }
    if (result.geometry && !result.geometry->is_object()) {
        throw std::invalid_argument(
            "encodeRenderIntentResult: geometry must be a JSON object");
    }
    OrderedJson body = OrderedJson::object();
    body["sessionId"] = result.sessionId;
    body["generation"] = result.generation;
    body["artProfile"] = result.artProfile;
    if (result.lensStatus) {
        body["lensStatus"] = *result.lensStatus;
    }
    if (result.geometry) {
        body["geometry"] = *result.geometry;
    }
    return body;
}

} // namespace

std::string_view toWire(DisplayColorSpaceV2 value) noexcept {
    switch (value) {
        case DisplayColorSpaceV2::Srgb: return "srgb";
        case DisplayColorSpaceV2::DisplayP3: return "display-p3";
        case DisplayColorSpaceV2::DisplayP3Linear: return "display-p3-linear";
        case DisplayColorSpaceV2::Rec709Linear: return "rec709-linear";
    }
    return "srgb";
}

std::string_view toWire(OutputPreviewColorSpaceV2 value) noexcept {
    switch (value) {
        case OutputPreviewColorSpaceV2::Srgb: return "srgb";
        case OutputPreviewColorSpaceV2::AdobeRgb: return "adobe-rgb";
        case OutputPreviewColorSpaceV2::ProphotoRgb: return "prophoto-rgb";
        case OutputPreviewColorSpaceV2::DisplayP3: return "display-p3";
        case OutputPreviewColorSpaceV2::Rec2020: return "rec2020";
    }
    return "srgb";
}

std::string_view toWire(RenderPriorityV2 value) noexcept {
    switch (value) {
        case RenderPriorityV2::Interactive: return "interactive";
        case RenderPriorityV2::Detail: return "detail";
        case RenderPriorityV2::Background: return "background";
    }
    return "interactive";
}

std::string_view toWire(CodecErrorCode value) noexcept {
    switch (value) {
        case CodecErrorCode::ParseError: return "parse_error";
        case CodecErrorCode::InvalidRequest: return "invalid_request";
        case CodecErrorCode::UnknownMethod: return "unknown_method";
    }
    return "invalid_request";
}

std::string_view toWire(protocol::StreamKind value) noexcept {
    switch (value) {
        case protocol::StreamKind::Fit: return "fit";
        case protocol::StreamKind::Detail: return "detail";
    }
    return "fit";
}

std::string_view toWire(RequestMethod value) noexcept {
    switch (value) {
        case RequestMethod::RenderIntent: return "render.intent";
        case RequestMethod::FrameAck: return "frame.ack";
    }
    return "render.intent";
}

bool isValidRequestId(const nlohmann::json& value) noexcept {
    if (value.is_string()) {
        return true;
    }
    std::int64_t parsed = 0;
    return readSafeInteger(value, -kMaxSafeInteger, &parsed);
}

CodecResult<RenderIntentV2> decodeRenderIntentV2(const nlohmann::json& value) {
    if (!value.is_object()) {
        return invalidRequest(kIntentPath, "must be a JSON object");
    }
    if (auto error = checkOnlyKeys(value,
                                   {"sessionId", "generation", "adjustments", "artProfile",
                                    "view", "displayColorSpace", "outputPreview", "layers",
                                    "maskId", "priority"},
                                   kIntentPath)) {
        return *error;
    }

    RenderIntentV2 output;

    const auto sessionIt = value.find("sessionId");
    if (sessionIt == value.end() || !isNonBlankString(*sessionIt)) {
        return invalidRequest(childPath(kIntentPath, "sessionId"),
                              "must be a non-empty string");
    }
    output.sessionId = sessionIt->get<std::string>();

    const auto generationIt = value.find("generation");
    if (generationIt == value.end() ||
        !readSafeInteger(*generationIt, 1, &output.generation)) {
        return invalidRequest(childPath(kIntentPath, "generation"),
                              "generation must be a positive safe integer (1..2^53-1)");
    }

    const auto adjustmentsIt = value.find("adjustments");
    if (adjustmentsIt == value.end() || !adjustmentsIt->is_object()) {
        return invalidRequest(
            childPath(kIntentPath, "adjustments"),
            "must be the complete adjustments object (a JSON object, not null, array or primitive)");
    }
    // Opaque snapshot: the whole object is kept, including unknown/forward keys.
    output.adjustments = *adjustmentsIt;

    if (const auto artIt = value.find("artProfile"); artIt != value.end()) {
        if (!isNonBlankString(*artIt)) {
            return invalidRequest(childPath(kIntentPath, "artProfile"),
                                  "must be a non-empty string");
        }
        output.artProfile = artIt->get<std::string>();
    }

    if (auto error = decodeView(value, output.view)) {
        return *error;
    }

    const auto displayIt = value.find("displayColorSpace");
    if (displayIt == value.end() || !displayIt->is_string()) {
        return invalidRequest(childPath(kIntentPath, "displayColorSpace"),
                              "must be one of srgb / display-p3 / display-p3-linear / rec709-linear");
    }
    const auto display = parseDisplayColorSpace(displayIt->get_ref<const std::string&>());
    if (!display) {
        return invalidRequest(childPath(kIntentPath, "displayColorSpace"),
                              "must be one of srgb / display-p3 / display-p3-linear / rec709-linear");
    }
    output.displayColorSpace = *display;

    if (const auto previewIt = value.find("outputPreview"); previewIt != value.end()) {
        const auto preview = previewIt->is_string()
                                 ? parseOutputPreview(previewIt->get_ref<const std::string&>())
                                 : std::nullopt;
        if (!preview) {
            return invalidRequest(childPath(kIntentPath, "outputPreview"),
                                  "must be one of srgb / adobe-rgb / prophoto-rgb / display-p3 / rec2020");
        }
        output.outputPreview = *preview;
    }

    if (auto error = decodeLayers(value, output.layers)) {
        return *error;
    }

    if (const auto maskIt = value.find("maskId"); maskIt != value.end()) {
        if (!isNonBlankString(*maskIt)) {
            return invalidRequest(childPath(kIntentPath, "maskId"),
                                  "must be a non-empty string");
        }
        output.maskId = maskIt->get<std::string>();
    }

    if (const auto priorityIt = value.find("priority"); priorityIt != value.end()) {
        const auto priority = priorityIt->is_string()
                                  ? parsePriority(priorityIt->get_ref<const std::string&>())
                                  : std::nullopt;
        if (!priority) {
            return invalidRequest(childPath(kIntentPath, "priority"),
                                  "must be one of interactive / detail / background");
        }
        output.priority = *priority;
    }

    output.raw = value;
    return output;
}

CodecResult<FrameAckV2> decodeFrameAckV2(const nlohmann::json& value) {
    if (!value.is_object()) {
        return invalidRequest(kAckPath, "must be a JSON object");
    }
    if (auto error = checkOnlyKeys(value, {"leaseId", "sessionId", "generation"}, kAckPath)) {
        return *error;
    }

    FrameAckV2 output;

    const auto leaseIt = value.find("leaseId");
    if (leaseIt == value.end() || !isNonBlankString(*leaseIt)) {
        return invalidRequest(childPath(kAckPath, "leaseId"), "must be a non-empty string");
    }
    output.leaseId = leaseIt->get<std::string>();

    const auto sessionIt = value.find("sessionId");
    if (sessionIt == value.end() || !isNonBlankString(*sessionIt)) {
        return invalidRequest(childPath(kAckPath, "sessionId"), "must be a non-empty string");
    }
    output.sessionId = sessionIt->get<std::string>();

    const auto generationIt = value.find("generation");
    if (generationIt == value.end() ||
        !readSafeInteger(*generationIt, 1, &output.generation)) {
        return invalidRequest(childPath(kAckPath, "generation"),
                              "generation must be a positive safe integer (1..2^53-1)");
    }

    output.raw = value;
    return output;
}

CodecResult<RenderIntentResultV2> decodeRenderIntentResultV2(const nlohmann::json& value) {
    if (!value.is_object()) {
        return invalidRequest(kIntentResultPath, "must be a JSON object");
    }
    if (auto error = checkOnlyKeys(value,
                                   {"sessionId", "generation", "artProfile", "lensStatus",
                                    "geometry"},
                                   kIntentResultPath)) {
        return *error;
    }

    RenderIntentResultV2 output;

    const auto sessionIt = value.find("sessionId");
    if (sessionIt == value.end() || !isNonBlankString(*sessionIt)) {
        return invalidRequest(childPath(kIntentResultPath, "sessionId"),
                              "must be a non-empty string");
    }
    output.sessionId = sessionIt->get<std::string>();

    const auto generationIt = value.find("generation");
    if (generationIt == value.end() ||
        !readSafeInteger(*generationIt, 1, &output.generation)) {
        return invalidRequest(childPath(kIntentResultPath, "generation"),
                              "generation must be a positive safe integer (1..2^53-1)");
    }

    // Unlike every other identifier, artProfile here is the raw v1 value and
    // may be any string, including the empty string (TS: typeof === 'string').
    const auto artIt = value.find("artProfile");
    if (artIt == value.end() || !artIt->is_string()) {
        return invalidRequest(childPath(kIntentResultPath, "artProfile"),
                              "must be a string");
    }
    output.artProfile = artIt->get<std::string>();

    if (const auto lensIt = value.find("lensStatus"); lensIt != value.end()) {
        if (!lensIt->is_object()) {
            return invalidRequest(childPath(kIntentResultPath, "lensStatus"),
                                  "must be a JSON object");
        }
        output.lensStatus = *lensIt;
    }

    if (const auto geometryIt = value.find("geometry"); geometryIt != value.end()) {
        if (!geometryIt->is_object()) {
            return invalidRequest(childPath(kIntentResultPath, "geometry"),
                                  "must be a JSON object");
        }
        output.geometry = *geometryIt;
    }

    return output;
}

CodecResult<FrameAckResultV2> decodeFrameAckResultV2(const nlohmann::json& value) {
    if (!value.is_object()) {
        return invalidRequest(kAckResultPath, "must be a JSON object");
    }
    if (auto error = checkOnlyKeys(value, {"leaseId", "acknowledged"}, kAckResultPath)) {
        return *error;
    }

    FrameAckResultV2 output;

    const auto leaseIt = value.find("leaseId");
    if (leaseIt == value.end() || !isNonBlankString(*leaseIt)) {
        return invalidRequest(childPath(kAckResultPath, "leaseId"),
                              "must be a non-empty string");
    }
    output.leaseId = leaseIt->get<std::string>();

    const auto acknowledgedIt = value.find("acknowledged");
    if (acknowledgedIt == value.end() || !acknowledgedIt->is_boolean()) {
        return invalidRequest(childPath(kAckResultPath, "acknowledged"),
                              "must be a boolean");
    }
    output.acknowledged = acknowledgedIt->get<bool>();

    return output;
}

CodecResult<DecodedRequestV2> decodeRequestLine(std::string_view line) {
    // nlohmann's parser treats a raw NUL as end of input and skips a leading
    // UTF-8 BOM; both would hide trailing garbage or accept input that
    // JSON.parse rejects. Validate the line boundary before nlohmann sees it.
    if (!isValidUtf8(line) || line.find('\0') != std::string_view::npos ||
        (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF &&
         static_cast<unsigned char>(line[1]) == 0xBB &&
         static_cast<unsigned char>(line[2]) == 0xBF) ||
        exceedsJsonNesting(line)) {
        return parseFailure("invalid JSON");
    }
    nlohmann::json root;
    try {
        // nlohmann::json::parse in strict mode accepts exactly one JSON value;
        // leading/trailing JSON whitespace is allowed and anything else after
        // the value is a parse_error.
        root = nlohmann::json::parse(line.begin(), line.end());
    } catch (const nlohmann::json::exception& error) {
        (void)error;
        return parseFailure("invalid JSON");
    }

    if (!root.is_object()) {
        return invalidRequest(kRequestPath, "must be a JSON object");
    }

    // id first, so every later envelope error can echo a valid request id.
    const auto idIt = root.find("id");
    if (idIt == root.end()) {
        return invalidRequest(childPath(kRequestPath, "id"), "required request id is missing");
    }
    if (!isValidRequestId(*idIt)) {
        return invalidRequest(childPath(kRequestPath, "id"),
                              "must be a JSON string or a safe integer");
    }
    nlohmann::json id = *idIt;

    if (auto error = checkOnlyKeys(root, {"id", "method", "params"}, kRequestPath)) {
        return attachId(std::move(*error), std::move(id));
    }

    const auto methodIt = root.find("method");
    if (methodIt == root.end() || !methodIt->is_string()) {
        return attachId(invalidRequest(childPath(kRequestPath, "method"),
                                       "must be a string"),
                        std::move(id));
    }
    const std::string& method = methodIt->get_ref<const std::string&>();
    if (method != "render.intent" && method != "frame.ack") {
        return attachId(CodecError{CodecErrorCode::UnknownMethod,
                                   std::string("request.method: unknown method '") + method +
                                       "'",
                                   nullptr},
                        std::move(id));
    }

    const auto paramsIt = root.find("params");
    if (paramsIt == root.end() || !paramsIt->is_object()) {
        return attachId(invalidRequest(childPath(kRequestPath, "params"),
                                       "must be a JSON object"),
                        std::move(id));
    }

    DecodedRequestV2 decoded;
    decoded.id = id;
    if (method == "render.intent") {
        auto params = decodeRenderIntentV2(*paramsIt);
        if (const auto* error = std::get_if<CodecError>(&params)) {
            return attachId(*error, std::move(id));
        }
        decoded.payload = std::move(std::get<RenderIntentV2>(params));
    } else {
        auto params = decodeFrameAckV2(*paramsIt);
        if (const auto* error = std::get_if<CodecError>(&params)) {
            return attachId(*error, std::move(id));
        }
        decoded.payload = std::move(std::get<FrameAckV2>(params));
    }
    return decoded;
}

std::string encodeResult(const nlohmann::json& id, const nlohmann::json& result) {
    requireSuccessId(id, "encodeResult");
    OrderedJson envelope = OrderedJson::object();
    envelope["id"] = id;
    envelope["result"] = result;
    return envelope.dump();
}

std::string encodeError(const nlohmann::json& id, std::string_view code,
                        std::string_view message) {
    if (!id.is_null() && !isValidRequestId(id)) {
        throw std::invalid_argument(
            "encodeError: id must be a JSON string, a safe integer, or null");
    }
    requireNonBlank(code, "encodeError", "code");
    requireNonBlank(message, "encodeError", "message");
    OrderedJson error = OrderedJson::object();
    error["code"] = std::string(code);
    error["message"] = std::string(message);
    OrderedJson envelope = OrderedJson::object();
    envelope["id"] = id;
    envelope["error"] = std::move(error);
    return envelope.dump();
}

std::string encodeError(const nlohmann::json& id, CodecErrorCode code,
                        std::string_view message) {
    return encodeError(id, toWire(code), message);
}

std::string encodeError(const CodecError& error) {
    return encodeError(error.id, toWire(error.code), error.message);
}

std::string encodeFrameAckResult(const nlohmann::json& id, std::string_view leaseId,
                                 bool acknowledged) {
    requireSuccessId(id, "encodeFrameAckResult");
    requireNonBlank(leaseId, "encodeFrameAckResult", "leaseId");
    OrderedJson result = OrderedJson::object();
    result["leaseId"] = std::string(leaseId);
    result["acknowledged"] = acknowledged;
    OrderedJson envelope = OrderedJson::object();
    envelope["id"] = id;
    envelope["result"] = std::move(result);
    return envelope.dump();
}

std::string encodeFrameAckResult(const nlohmann::json& id, const FrameAckResultV2& result) {
    return encodeFrameAckResult(id, result.leaseId, result.acknowledged);
}

std::string encodeRenderIntentResult(const nlohmann::json& id,
                                     const RenderIntentResultV2& result) {
    requireSuccessId(id, "encodeRenderIntentResult");
    OrderedJson envelope = OrderedJson::object();
    envelope["id"] = id;
    envelope["result"] = renderIntentResultBody(result);
    return envelope.dump();
}

} // namespace captraw::rpc
