// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// CHECK-style tests for the v2 JSON Lines codec (core/rpc). Cases mirror
// tests/unit/render-v2.test.mjs (parseRenderIntentV2, parseFrameAckV2,
// parseRenderIntentResultV2, parseFrameAckResultV2) plus envelope, error
// encoding and numeric boundary cases. This source file is ASCII-only:
// Unicode text in JSON fixtures is written with \u escapes.
#include "captraw/rpc/json_codec.hpp"
#include "test_support.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace {

using nlohmann::json;
using namespace captraw::rpc;
namespace protocol = captraw::protocol;

json parseJson(const std::string& text) { return json::parse(text); }
json nanValue() { return json(std::numeric_limits<double>::quiet_NaN()); }
json infinityValue() { return json(std::numeric_limits<double>::infinity()); }
json fitIntentAdjustments() {
    return parseJson(
        R"({"exposure":0.35,"temperature":5200,"tint":0,"contrast":12,"saturation":0,"curve":[{"x":0,"y":0},{"x":1,"y":1}],"masks":[],"crop":null})");
}

json minimalIntent() {
    return parseJson(R"({
      "sessionId": "session-scan-1",
      "generation": 7,
      "adjustments": {
        "exposure": 0.35, "contrast": 12, "masks": [], "crop": null,
        "futureUnknownGroup": {"model": "vendor-v9", "parameters": [1, 2, {"nested": true}]}
      },
      "view": {"kind": "fit"},
      "displayColorSpace": "display-p3"
    })");
}

json detailIntentWithBaseView() {
    json value = minimalIntent();
    value["view"] = parseJson(R"({"kind":"detail","x":120,"y":80,"width":1024,"height":768})");
    return value;
}

json fullDetailIntent() {
    json value = detailIntentWithBaseView();
    value["generation"] = 8;
    value["artProfile"] = "Adobe Standard";
    value["layers"] = parseJson(R"({"mask":true,"luminance":false,"sampling":true})");
    value["maskId"] = "mask-17";
    value["priority"] = "detail";
    value["outputPreview"] = "adobe-rgb";
    return value;
}

json minimalAck() {
    return parseJson(R"({"leaseId":"lease-17","sessionId":"session-scan-1","generation":7})");
}

std::string renderIntentParamsFromRaw(const std::string& generationLiteral) {
    return std::string(R"({"sessionId":"s","generation":)") + generationLiteral +
           R"(,"adjustments":{},"view":{"kind":"fit"},"displayColorSpace":"srgb"})";
}

std::string ackParamsFromRaw(const std::string& generationLiteral) {
    return std::string(R"({"leaseId":"lease-17","sessionId":"s","generation":)") +
           generationLiteral + "}";
}

std::string intentLineWithRawGeneration(const std::string& idLiteral,
                                        const std::string& generationLiteral) {
    return "{\"id\":" + idLiteral + ",\"method\":\"render.intent\",\"params\":" +
           renderIntentParamsFromRaw(generationLiteral) + "}";
}

std::string ackLineWithRaw(const std::string& idLiteral, const std::string& leaseIdLiteral,
                           const std::string& sessionIdLiteral,
                           const std::string& generationLiteral) {
    return "{\"id\":" + idLiteral + ",\"method\":\"frame.ack\",\"params\":{\"leaseId\":" +
           leaseIdLiteral + ",\"sessionId\":" + sessionIdLiteral + ",\"generation\":" +
           generationLiteral + "}}";
}

std::string intentLine(const std::string& idJson, const json& params) {
    return "{\"id\":" + idJson + ",\"method\":\"render.intent\",\"params\":" + params.dump() + "}";
}

std::string ackLine(const std::string& idJson, const json& params) {
    return "{\"id\":" + idJson + ",\"method\":\"frame.ack\",\"params\":" + params.dump() + "}";
}

RenderIntentV2 expectIntentValid(const json& params) {
    const auto result = decodeRenderIntentV2(params);
    const auto* value = std::get_if<RenderIntentV2>(&result);
    if (value == nullptr) {
        const auto* error = std::get_if<CodecError>(&result);
        std::printf("  unexpected intent rejection: %s\n",
                    error != nullptr ? error->message.c_str() : "?");
    }
    CAPTRAW_CHECK(value != nullptr);
    return value != nullptr ? *value : RenderIntentV2{};
}

void expectIntentInvalid(const json& params, const std::string& path) {
    const auto result = decodeRenderIntentV2(params);
    const auto* error = std::get_if<CodecError>(&result);
    if (error == nullptr) {
        std::printf("  unexpected intent acceptance; expected error path %s\n", path.c_str());
    }
    CAPTRAW_CHECK(error != nullptr);
    if (error == nullptr) return;
    CAPTRAW_CHECK(error->code == CodecErrorCode::InvalidRequest);
    CAPTRAW_CHECK(error->message.rfind(path, 0) == 0);
    CAPTRAW_CHECK(error->id.is_null());
}

FrameAckV2 expectAckValid(const json& params) {
    const auto result = decodeFrameAckV2(params);
    const auto* value = std::get_if<FrameAckV2>(&result);
    if (value == nullptr) {
        const auto* error = std::get_if<CodecError>(&result);
        std::printf("  unexpected ack rejection: %s\n",
                    error != nullptr ? error->message.c_str() : "?");
    }
    CAPTRAW_CHECK(value != nullptr);
    return value != nullptr ? *value : FrameAckV2{};
}

void expectAckInvalid(const json& params, const std::string& path) {
    const auto result = decodeFrameAckV2(params);
    const auto* error = std::get_if<CodecError>(&result);
    if (error == nullptr) {
        std::printf("  unexpected ack acceptance; expected error path %s\n", path.c_str());
    }
    CAPTRAW_CHECK(error != nullptr);
    if (error == nullptr) return;
    CAPTRAW_CHECK(error->code == CodecErrorCode::InvalidRequest);
    CAPTRAW_CHECK(error->message.rfind(path, 0) == 0);
    CAPTRAW_CHECK(error->id.is_null());
}

DecodedRequestV2 expectLineValid(const std::string& line) {
    const auto result = decodeRequestLine(line);
    const auto* value = std::get_if<DecodedRequestV2>(&result);
    if (value == nullptr) {
        const auto* error = std::get_if<CodecError>(&result);
        std::printf("  unexpected line rejection: %s\n",
                    error != nullptr ? error->message.c_str() : "?");
    }
    CAPTRAW_CHECK(value != nullptr);
    return value != nullptr ? *value : DecodedRequestV2{};
}

CodecError expectLineError(const std::string& line, CodecErrorCode code,
                           const std::string& messageNeedle) {
    const auto result = decodeRequestLine(line);
    const auto* error = std::get_if<CodecError>(&result);
    if (error == nullptr) {
        std::printf("  unexpected line acceptance; expected %s containing %s\n",
                    std::string(toWire(code)).c_str(), messageNeedle.c_str());
    }
    CAPTRAW_CHECK(error != nullptr);
    if (error == nullptr) return CodecError{};
    CAPTRAW_CHECK(error->code == code);
    CAPTRAW_CHECK(error->message.find(messageNeedle) != std::string::npos);
    CAPTRAW_CHECK(!error->message.empty());
    return *error;
}

template <typename Fn>
void expectInvalidArgument(Fn&& fn) {
    bool threw = false;
    try {
        (void)fn();
    } catch (const std::invalid_argument&) {
        threw = true;
    } catch (...) {
        threw = false;
    }
    CAPTRAW_CHECK(threw);
}

// ---------------------------------------------------------------------------

void testConstantsAndWireNames() {
    CAPTRAW_CHECK(kProtocolMajorV2 == 2);
    CAPTRAW_CHECK(kMaxSafeInteger == 9007199254740991LL);
    CAPTRAW_CHECK(kMaxSafeInteger == protocol::kMaxGeneration);
    CAPTRAW_CHECK(static_cast<double>(kMaxSafeInteger) == 9007199254740991.0);
    CAPTRAW_CHECK(static_cast<double>(kMaxSafeInteger + 1) == 9007199254740992.0);

    CAPTRAW_CHECK(toWire(DisplayColorSpaceV2::Srgb) == "srgb");
    CAPTRAW_CHECK(toWire(DisplayColorSpaceV2::DisplayP3) == "display-p3");
    CAPTRAW_CHECK(toWire(DisplayColorSpaceV2::DisplayP3Linear) == "display-p3-linear");
    CAPTRAW_CHECK(toWire(DisplayColorSpaceV2::Rec709Linear) == "rec709-linear");

    CAPTRAW_CHECK(toWire(OutputPreviewColorSpaceV2::Srgb) == "srgb");
    CAPTRAW_CHECK(toWire(OutputPreviewColorSpaceV2::AdobeRgb) == "adobe-rgb");
    CAPTRAW_CHECK(toWire(OutputPreviewColorSpaceV2::ProphotoRgb) == "prophoto-rgb");
    CAPTRAW_CHECK(toWire(OutputPreviewColorSpaceV2::DisplayP3) == "display-p3");
    CAPTRAW_CHECK(toWire(OutputPreviewColorSpaceV2::Rec2020) == "rec2020");

    CAPTRAW_CHECK(toWire(RenderPriorityV2::Interactive) == "interactive");
    CAPTRAW_CHECK(toWire(RenderPriorityV2::Detail) == "detail");
    CAPTRAW_CHECK(toWire(RenderPriorityV2::Background) == "background");

    CAPTRAW_CHECK(toWire(CodecErrorCode::ParseError) == "parse_error");
    CAPTRAW_CHECK(toWire(CodecErrorCode::InvalidRequest) == "invalid_request");
    CAPTRAW_CHECK(toWire(CodecErrorCode::UnknownMethod) == "unknown_method");

    CAPTRAW_CHECK(toWire(RequestMethod::RenderIntent) == "render.intent");
    CAPTRAW_CHECK(toWire(RequestMethod::FrameAck) == "frame.ack");
    CAPTRAW_CHECK(toWire(protocol::StreamKind::Fit) == "fit");
    CAPTRAW_CHECK(toWire(protocol::StreamKind::Detail) == "detail");

    CAPTRAW_CHECK(defaultPriorityV2(protocol::StreamKind::Fit) ==
                  RenderPriorityV2::Interactive);
    CAPTRAW_CHECK(defaultPriorityV2(protocol::StreamKind::Detail) ==
                  RenderPriorityV2::Detail);
    CAPTRAW_CHECK(defaultPriorityV2(static_cast<protocol::StreamKind>(9)) ==
                  RenderPriorityV2::Interactive);
}

void testValidIntentDecoding() {
    const json params = minimalIntent();
    const json snapshot = params;
    const RenderIntentV2 fit = expectIntentValid(params);
    CAPTRAW_CHECK(params == snapshot);
    CAPTRAW_CHECK(fit.sessionId == "session-scan-1");
    CAPTRAW_CHECK(fit.generation == 7);
    CAPTRAW_CHECK(fit.adjustments.is_object());
    CAPTRAW_CHECK(fit.adjustments == params.at("adjustments"));
    CAPTRAW_CHECK(fit.adjustments["exposure"] == 0.35);
    CAPTRAW_CHECK(fit.adjustments["contrast"] == 12);
    CAPTRAW_CHECK(fit.adjustments["masks"].is_array() && fit.adjustments["masks"].empty());
    CAPTRAW_CHECK(fit.adjustments["crop"].is_null());
    CAPTRAW_CHECK(fit.adjustments["futureUnknownGroup"]["model"] == "vendor-v9");
    CAPTRAW_CHECK(fit.adjustments["futureUnknownGroup"]["parameters"][1] == 2);
    CAPTRAW_CHECK(fit.adjustments["futureUnknownGroup"]["parameters"][2]["nested"] == true);
    CAPTRAW_CHECK(!fit.artProfile.has_value());
    CAPTRAW_CHECK(fit.view.kind == protocol::StreamKind::Fit);
    CAPTRAW_CHECK(fit.kind() == protocol::StreamKind::Fit);
    CAPTRAW_CHECK(fit.view.x == 0 && fit.view.y == 0);
    CAPTRAW_CHECK(fit.view.width == 0 && fit.view.height == 0);
    CAPTRAW_CHECK(fit.displayColorSpace == DisplayColorSpaceV2::DisplayP3);
    CAPTRAW_CHECK(!fit.outputPreview.has_value());
    CAPTRAW_CHECK(!fit.layers.has_value());
    CAPTRAW_CHECK(!fit.maskId.has_value());
    CAPTRAW_CHECK(!fit.priority.has_value());
    CAPTRAW_CHECK(fit.effectivePriority() == RenderPriorityV2::Interactive);
    CAPTRAW_CHECK(fit.raw == params);
    CAPTRAW_CHECK(fit.raw.at("adjustments") == params.at("adjustments"));

    const json onlyRequired = parseJson(
        R"({"sessionId":"s","generation":1,"adjustments":{},"view":{"kind":"fit"},"displayColorSpace":"srgb"})");
    const RenderIntentV2 minimal = expectIntentValid(onlyRequired);
    CAPTRAW_CHECK(minimal.sessionId == "s");
    CAPTRAW_CHECK(minimal.generation == 1);
    CAPTRAW_CHECK(minimal.adjustments.is_object() && minimal.adjustments.empty());
    CAPTRAW_CHECK(!minimal.artProfile.has_value());
    CAPTRAW_CHECK(minimal.view.kind == protocol::StreamKind::Fit);
    CAPTRAW_CHECK(minimal.displayColorSpace == DisplayColorSpaceV2::Srgb);
    CAPTRAW_CHECK(!minimal.outputPreview.has_value());
    CAPTRAW_CHECK(!minimal.layers.has_value());
    CAPTRAW_CHECK(!minimal.maskId.has_value());
    CAPTRAW_CHECK(!minimal.priority.has_value());
    CAPTRAW_CHECK(minimal.effectivePriority() == RenderPriorityV2::Interactive);
    CAPTRAW_CHECK(minimal.raw == onlyRequired);

    struct DisplayCase {
        const char* wire;
        DisplayColorSpaceV2 value;
    };
    const DisplayCase displayCases[] = {
        {"srgb", DisplayColorSpaceV2::Srgb},
        {"display-p3", DisplayColorSpaceV2::DisplayP3},
        {"display-p3-linear", DisplayColorSpaceV2::DisplayP3Linear},
        {"rec709-linear", DisplayColorSpaceV2::Rec709Linear},
    };
    for (const auto& item : displayCases) {
        json candidate = minimalIntent();
        candidate["displayColorSpace"] = item.wire;
        const RenderIntentV2 decoded = expectIntentValid(candidate);
        CAPTRAW_CHECK(decoded.displayColorSpace == item.value);
        CAPTRAW_CHECK(toWire(decoded.displayColorSpace) == item.wire);
    }

    struct PreviewCase {
        const char* wire;
        OutputPreviewColorSpaceV2 value;
    };
    const PreviewCase previewCases[] = {
        {"srgb", OutputPreviewColorSpaceV2::Srgb},
        {"adobe-rgb", OutputPreviewColorSpaceV2::AdobeRgb},
        {"prophoto-rgb", OutputPreviewColorSpaceV2::ProphotoRgb},
        {"display-p3", OutputPreviewColorSpaceV2::DisplayP3},
        {"rec2020", OutputPreviewColorSpaceV2::Rec2020},
    };
    for (const auto& item : previewCases) {
        json candidate = minimalIntent();
        candidate["outputPreview"] = item.wire;
        const RenderIntentV2 decoded = expectIntentValid(candidate);
        CAPTRAW_CHECK(decoded.outputPreview.has_value());
        if (decoded.outputPreview) {
            CAPTRAW_CHECK(*decoded.outputPreview == item.value);
            CAPTRAW_CHECK(toWire(*decoded.outputPreview) == item.wire);
        }
        CAPTRAW_CHECK(decoded.raw.at("outputPreview") == item.wire);
    }

    struct PriorityCase {
        const char* wire;
        RenderPriorityV2 value;
    };
    const PriorityCase priorityCases[] = {
        {"interactive", RenderPriorityV2::Interactive},
        {"detail", RenderPriorityV2::Detail},
        {"background", RenderPriorityV2::Background},
    };
    for (const auto& item : priorityCases) {
        json candidate = minimalIntent();
        candidate["priority"] = item.wire;
        const RenderIntentV2 decoded = expectIntentValid(candidate);
        CAPTRAW_CHECK(decoded.priority.has_value());
        if (decoded.priority) {
            CAPTRAW_CHECK(*decoded.priority == item.value);
            CAPTRAW_CHECK(toWire(*decoded.priority) == item.wire);
        }
        CAPTRAW_CHECK(decoded.effectivePriority() == item.value);
    }

    const struct {
        const char* literal;
        std::int64_t expected;
    } acceptedGenerations[] = {
        {"1", 1},
        {"7", 7},
        {"9007199254740991", kMaxSafeInteger},
        {"7.0", 7},
        {"1e0", 1},
        {"1e3", 1000},
        {"9007199254740991.0", kMaxSafeInteger},
        {"1.000", 1},
    };
    for (const auto& item : acceptedGenerations) {
        const json rawParams = parseJson(renderIntentParamsFromRaw(item.literal));
        const RenderIntentV2 decoded = expectIntentValid(rawParams);
        CAPTRAW_CHECK(decoded.generation == item.expected);
        const auto lineResult = decodeRequestLine(intentLineWithRawGeneration("1", item.literal));
        const auto* decodedLine = std::get_if<DecodedRequestV2>(&lineResult);
        CAPTRAW_CHECK(decodedLine != nullptr);
        if (decodedLine != nullptr) {
            CAPTRAW_CHECK(decodedLine->method() == RequestMethod::RenderIntent);
            CAPTRAW_CHECK(decodedLine->id == 1);
            const auto* intent = std::get_if<RenderIntentV2>(&decodedLine->payload);
            CAPTRAW_CHECK(intent != nullptr);
            if (intent != nullptr) {
                CAPTRAW_CHECK(intent->generation == item.expected);
            }
        }
    }

    const json minimalDetailParams = parseJson(
        R"({"sessionId":"s","generation":2,"adjustments":{},"view":{"kind":"detail","x":0,"y":0,"width":1,"height":1},"displayColorSpace":"rec709-linear"})");
    const RenderIntentV2 minimalDetail = expectIntentValid(minimalDetailParams);
    CAPTRAW_CHECK(minimalDetail.view.kind == protocol::StreamKind::Detail);
    CAPTRAW_CHECK(minimalDetail.kind() == protocol::StreamKind::Detail);
    CAPTRAW_CHECK(minimalDetail.view.x == 0 && minimalDetail.view.y == 0);
    CAPTRAW_CHECK(minimalDetail.view.width == 1 && minimalDetail.view.height == 1);
    CAPTRAW_CHECK(minimalDetail.displayColorSpace == DisplayColorSpaceV2::Rec709Linear);
    CAPTRAW_CHECK(!minimalDetail.priority.has_value());
    CAPTRAW_CHECK(minimalDetail.effectivePriority() == RenderPriorityV2::Detail);

    const json maxView = parseJson(
        R"({"kind":"detail","x":9007199254740991,"y":9007199254740991,"width":9007199254740991,"height":9007199254740991})");
    json maxParams = minimalDetailParams;
    maxParams["view"] = maxView;
    const RenderIntentV2 maxDetail = expectIntentValid(maxParams);
    CAPTRAW_CHECK(maxDetail.view.kind == protocol::StreamKind::Detail);
    CAPTRAW_CHECK(maxDetail.view.x == kMaxSafeInteger);
    CAPTRAW_CHECK(maxDetail.view.y == kMaxSafeInteger);
    CAPTRAW_CHECK(maxDetail.view.width == kMaxSafeInteger);
    CAPTRAW_CHECK(maxDetail.view.height == kMaxSafeInteger);

    // Integral JSON floats are safe integers in JS: 4.0, 0.0, 1e1, 5e0.
    const json floatParams = parseJson(
        R"({"sessionId":"s","generation":7.0,"adjustments":{},"view":{"kind":"detail","x":4.0,"y":0.0,"width":1e1,"height":5e0},"displayColorSpace":"srgb"})");
    const RenderIntentV2 floatDecoded = expectIntentValid(floatParams);
    CAPTRAW_CHECK(floatDecoded.generation == 7);
    CAPTRAW_CHECK(floatDecoded.view.x == 4);
    CAPTRAW_CHECK(floatDecoded.view.y == 0);
    CAPTRAW_CHECK(floatDecoded.view.width == 10);
    CAPTRAW_CHECK(floatDecoded.view.height == 5);
}

void testFullDetailAndPriority() {
    const json params = fullDetailIntent();
    const RenderIntentV2 detail = expectIntentValid(params);
    CAPTRAW_CHECK(detail.sessionId == "session-scan-1");
    CAPTRAW_CHECK(detail.generation == 8);
    CAPTRAW_CHECK(detail.adjustments == params.at("adjustments"));
    CAPTRAW_CHECK(detail.artProfile.has_value() && *detail.artProfile == "Adobe Standard");
    CAPTRAW_CHECK(detail.view.kind == protocol::StreamKind::Detail);
    CAPTRAW_CHECK(detail.kind() == protocol::StreamKind::Detail);
    CAPTRAW_CHECK(detail.view.x == 120);
    CAPTRAW_CHECK(detail.view.y == 80);
    CAPTRAW_CHECK(detail.view.width == 1024);
    CAPTRAW_CHECK(detail.view.height == 768);
    CAPTRAW_CHECK(detail.displayColorSpace == DisplayColorSpaceV2::DisplayP3);
    CAPTRAW_CHECK(detail.outputPreview.has_value());
    if (detail.outputPreview) {
        CAPTRAW_CHECK(*detail.outputPreview == OutputPreviewColorSpaceV2::AdobeRgb);
    }
    CAPTRAW_CHECK(detail.layers.has_value());
    if (detail.layers) {
        CAPTRAW_CHECK(detail.layers->mask.has_value() && *detail.layers->mask == true);
        CAPTRAW_CHECK(detail.layers->luminance.has_value() &&
                      *detail.layers->luminance == false);
        CAPTRAW_CHECK(detail.layers->sampling.has_value() && *detail.layers->sampling == true);
    }
    CAPTRAW_CHECK(detail.maskId.has_value() && *detail.maskId == "mask-17");
    CAPTRAW_CHECK(detail.priority.has_value() && *detail.priority == RenderPriorityV2::Detail);
    CAPTRAW_CHECK(detail.effectivePriority() == RenderPriorityV2::Detail);
    CAPTRAW_CHECK(detail.raw == params);

    // Default vs explicit priority on both view kinds.
    {
        const RenderIntentV2 fitDefault = expectIntentValid(minimalIntent());
        CAPTRAW_CHECK(!fitDefault.priority.has_value());
        CAPTRAW_CHECK(fitDefault.effectivePriority() == RenderPriorityV2::Interactive);
    }
    {
        const RenderIntentV2 detailDefault = expectIntentValid(detailIntentWithBaseView());
        CAPTRAW_CHECK(!detailDefault.priority.has_value());
        CAPTRAW_CHECK(detailDefault.effectivePriority() == RenderPriorityV2::Detail);
    }
    struct PriorityCase {
        RenderPriorityV2 priority;
        const char* wire;
    };
    const PriorityCase cases[] = {
        {RenderPriorityV2::Interactive, "interactive"},
        {RenderPriorityV2::Detail, "detail"},
        {RenderPriorityV2::Background, "background"},
    };
    for (const auto& item : cases) {
        json fitWithPriority = minimalIntent();
        fitWithPriority["priority"] = item.wire;
        const RenderIntentV2 fitDecoded = expectIntentValid(fitWithPriority);
        CAPTRAW_CHECK(fitDecoded.priority.has_value() && *fitDecoded.priority == item.priority);
        CAPTRAW_CHECK(fitDecoded.effectivePriority() == item.priority);

        json detailWithPriority = detailIntentWithBaseView();
        detailWithPriority["priority"] = item.wire;
        const RenderIntentV2 detailDecoded = expectIntentValid(detailWithPriority);
        CAPTRAW_CHECK(detailDecoded.priority.has_value() &&
                      *detailDecoded.priority == item.priority);
        CAPTRAW_CHECK(detailDecoded.effectivePriority() == item.priority);
    }

    // layers: missing and false both mean "not requested", but the codec keeps
    // missing (nullopt) distinct from explicit false.
    struct LayerCase {
        const char* text;
        bool hasMask;
        bool mask;
        bool hasLuminance;
        bool luminance;
        bool hasSampling;
        bool sampling;
    };
    const LayerCase layerCases[] = {
        {"{}", false, false, false, false, false, false},
        {R"({"mask":true})", true, true, false, false, false, false},
        {R"({"mask":false})", true, false, false, false, false, false},
        {R"({"luminance":true})", false, false, true, true, false, false},
        {R"({"luminance":false})", false, false, true, false, false, false},
        {R"({"sampling":true})", false, false, false, false, true, true},
        {R"({"sampling":false})", false, false, false, false, true, false},
        {R"({"mask":true,"luminance":true,"sampling":true})", true, true, true, true, true, true},
        {R"({"sampling":false,"mask":true})", true, true, false, false, true, false},
    };
    for (const auto& item : layerCases) {
        json candidate = minimalIntent();
        candidate["layers"] = parseJson(item.text);
        const RenderIntentV2 decoded = expectIntentValid(candidate);
        CAPTRAW_CHECK(decoded.layers.has_value());
        if (!decoded.layers) continue;
        CAPTRAW_CHECK(decoded.layers->mask.has_value() == item.hasMask);
        if (item.hasMask) CAPTRAW_CHECK(*decoded.layers->mask == item.mask);
        CAPTRAW_CHECK(decoded.layers->luminance.has_value() == item.hasLuminance);
        if (item.hasLuminance) CAPTRAW_CHECK(*decoded.layers->luminance == item.luminance);
        CAPTRAW_CHECK(decoded.layers->sampling.has_value() == item.hasSampling);
        if (item.hasSampling) CAPTRAW_CHECK(*decoded.layers->sampling == item.sampling);
        CAPTRAW_CHECK(decoded.raw.at("layers") == parseJson(item.text));
    }
}

void testProtocolDocumentExamples() {
    // docs/PROTOCOL-V2.md: full fit intent example.
    const std::string fitLine =
        R"({"id":"intent-41","method":"render.intent","params":{"sessionId":"session-7f3a","generation":41,"adjustments":{"exposure":0.35,"temperature":5200,"tint":0,"contrast":12,"saturation":0,"curve":[{"x":0,"y":0},{"x":1,"y":1}],"masks":[],"crop":null},"view":{"kind":"fit"},"displayColorSpace":"display-p3"}})";
    const DecodedRequestV2 fitRequest = expectLineValid(fitLine);
    CAPTRAW_CHECK(fitRequest.id == "intent-41");
    CAPTRAW_CHECK(fitRequest.method() == RequestMethod::RenderIntent);
    const auto* fitIntent = std::get_if<RenderIntentV2>(&fitRequest.payload);
    CAPTRAW_CHECK(fitIntent != nullptr);
    if (fitIntent != nullptr) {
        CAPTRAW_CHECK(fitIntent->sessionId == "session-7f3a");
        CAPTRAW_CHECK(fitIntent->generation == 41);
        CAPTRAW_CHECK(fitIntent->view.kind == protocol::StreamKind::Fit);
        CAPTRAW_CHECK(fitIntent->displayColorSpace == DisplayColorSpaceV2::DisplayP3);
        CAPTRAW_CHECK(!fitIntent->artProfile.has_value());
        CAPTRAW_CHECK(!fitIntent->outputPreview.has_value());
        CAPTRAW_CHECK(!fitIntent->layers.has_value());
        CAPTRAW_CHECK(!fitIntent->maskId.has_value());
        CAPTRAW_CHECK(!fitIntent->priority.has_value());
        CAPTRAW_CHECK(fitIntent->effectivePriority() == RenderPriorityV2::Interactive);
        const json expectedAdjustments = parseJson(
            R"({"exposure":0.35,"temperature":5200,"tint":0,"contrast":12,"saturation":0,"curve":[{"x":0,"y":0},{"x":1,"y":1}],"masks":[],"crop":null})");
        CAPTRAW_CHECK(fitIntent->adjustments == expectedAdjustments);
        CAPTRAW_CHECK(fitIntent->adjustments.size() == 8);
    }

    // docs/PROTOCOL-V2.md: detail intent with every optional field.
    const std::string detailLine =
        R"({"id":"intent-42","method":"render.intent","params":{"sessionId":"session-7f3a","generation":42,"adjustments":{"exposure":0.35,"temperature":5200,"tint":0,"contrast":12,"saturation":0,"curve":[{"x":0,"y":0},{"x":1,"y":1}],"masks":[],"crop":null},"artProfile":"Adobe Standard","view":{"kind":"detail","x":1200,"y":800,"width":1024,"height":768},"displayColorSpace":"display-p3","outputPreview":"adobe-rgb","layers":{"mask":true,"luminance":false,"sampling":true},"maskId":"mask-17","priority":"detail"}})";
    const DecodedRequestV2 detailRequest = expectLineValid(detailLine);
    CAPTRAW_CHECK(detailRequest.id == "intent-42");
    CAPTRAW_CHECK(detailRequest.method() == RequestMethod::RenderIntent);
    const auto* detailIntent = std::get_if<RenderIntentV2>(&detailRequest.payload);
    CAPTRAW_CHECK(detailIntent != nullptr);
    if (detailIntent != nullptr) {
        CAPTRAW_CHECK(detailIntent->sessionId == "session-7f3a");
        CAPTRAW_CHECK(detailIntent->generation == 42);
        CAPTRAW_CHECK(detailIntent->artProfile.has_value() &&
                      *detailIntent->artProfile == "Adobe Standard");
        CAPTRAW_CHECK(detailIntent->view.kind == protocol::StreamKind::Detail);
        CAPTRAW_CHECK(detailIntent->view.x == 1200);
        CAPTRAW_CHECK(detailIntent->view.y == 800);
        CAPTRAW_CHECK(detailIntent->view.width == 1024);
        CAPTRAW_CHECK(detailIntent->view.height == 768);
        CAPTRAW_CHECK(detailIntent->displayColorSpace == DisplayColorSpaceV2::DisplayP3);
        CAPTRAW_CHECK(detailIntent->outputPreview.has_value() &&
                      *detailIntent->outputPreview == OutputPreviewColorSpaceV2::AdobeRgb);
        CAPTRAW_CHECK(detailIntent->layers.has_value());
        if (detailIntent->layers) {
            CAPTRAW_CHECK(detailIntent->layers->mask.has_value() &&
                          *detailIntent->layers->mask == true);
            CAPTRAW_CHECK(detailIntent->layers->luminance.has_value() &&
                          *detailIntent->layers->luminance == false);
            CAPTRAW_CHECK(detailIntent->layers->sampling.has_value() &&
                          *detailIntent->layers->sampling == true);
        }
        CAPTRAW_CHECK(detailIntent->maskId.has_value() && *detailIntent->maskId == "mask-17");
        CAPTRAW_CHECK(detailIntent->priority.has_value() &&
                      *detailIntent->priority == RenderPriorityV2::Detail);
        CAPTRAW_CHECK(detailIntent->effectivePriority() == RenderPriorityV2::Detail);
        CAPTRAW_CHECK(detailIntent->adjustments == fitIntentAdjustments());
    }

    // docs/PROTOCOL-V2.md: frame.ack request and both idempotent results.
    const std::string ackRequestLine =
        R"({"id":"ack-42","method":"frame.ack","params":{"leaseId":"lease-base-42","sessionId":"session-7f3a","generation":42}})";
    const DecodedRequestV2 ackRequest = expectLineValid(ackRequestLine);
    CAPTRAW_CHECK(ackRequest.id == "ack-42");
    CAPTRAW_CHECK(ackRequest.method() == RequestMethod::FrameAck);
    const auto* ackParams = std::get_if<FrameAckV2>(&ackRequest.payload);
    CAPTRAW_CHECK(ackParams != nullptr);
    if (ackParams != nullptr) {
        CAPTRAW_CHECK(ackParams->leaseId == "lease-base-42");
        CAPTRAW_CHECK(ackParams->sessionId == "session-7f3a");
        CAPTRAW_CHECK(ackParams->generation == 42);
        CAPTRAW_CHECK(ackParams->raw == parseJson(
            R"({"leaseId":"lease-base-42","sessionId":"session-7f3a","generation":42})"));
    }
    const std::string ackTrue = encodeFrameAckResult("ack-42", "lease-base-42", true);
    CAPTRAW_CHECK(ackTrue ==
                  R"({"id":"ack-42","result":{"leaseId":"lease-base-42","acknowledged":true}})");
    const std::string ackFalse = encodeFrameAckResult("ack-43", "lease-base-42", false);
    CAPTRAW_CHECK(ackFalse ==
                  R"({"id":"ack-43","result":{"leaseId":"lease-base-42","acknowledged":false}})");
}

void testIntentIdentifiers() {
    // Whitespace-only strings: empty and every ECMAScript trim() whitespace
    // category is rejected, matching TS nonEmptyString(value) (value.trim()).
    const char* blankLiterals[] = {
        R"("")", R"(" ")", R"("   ")", R"("\t")", R"("\n")", R"("\r\n")",
        R"(" \t\n\r\f\u000b ")", R"("\u00a0")", R"("\u3000")", R"("\ufeff")",
        R"("\u2028\u2029")", R"("\u2000\u200a")", R"("\u1680\u202f\u205f")",
        R"("\u00a0 \t\u3000")",
    };
    for (const char* literal : blankLiterals) {
        const std::string raw = std::string(R"({"sessionId":)") + literal +
                                R"(,"generation":1,"adjustments":{},"view":{"kind":"fit"},"displayColorSpace":"srgb"})";
        expectIntentInvalid(parseJson(raw), "render.intent.sessionId");
    }
    for (const json& bad : {json(nullptr), json(1), json(true), json(false), json::array(),
                            json::object()}) {
        json candidate = minimalIntent();
        candidate["sessionId"] = bad;
        expectIntentInvalid(candidate, "render.intent.sessionId");
    }

    // U+200B (zero width space) is not trimmed by JS trim(), so it is content.
    {
        const json zeroWidth = parseJson(
            R"({"sessionId":"\u200b","generation":1,"adjustments":{},"view":{"kind":"fit"},"displayColorSpace":"srgb"})");
        const RenderIntentV2 decoded = expectIntentValid(zeroWidth);
        CAPTRAW_CHECK(decoded.sessionId == "\xE2\x80\x8B");
    }
    // Non-blank strings are stored verbatim, never trimmed or normalized.
    {
        const json leadingNbsp = parseJson(
            R"({"sessionId":"\u00a0session","generation":1,"adjustments":{},"view":{"kind":"fit"},"displayColorSpace":"srgb"})");
        const RenderIntentV2 decoded = expectIntentValid(leadingNbsp);
        CAPTRAW_CHECK(decoded.sessionId == "\xC2\xA0" "session");
    }
    {
        json candidate = minimalIntent();
        candidate["sessionId"] = "  session-7f3a  ";
        const RenderIntentV2 decoded = expectIntentValid(candidate);
        CAPTRAW_CHECK(decoded.sessionId == "  session-7f3a  ");
    }
    {
        json candidate = minimalIntent();
        candidate["sessionId"] = "\xE3\x80\x80" "session";
        const RenderIntentV2 decoded = expectIntentValid(candidate);
        CAPTRAW_CHECK(decoded.sessionId == "\xE3\x80\x80" "session");
    }

    // artProfile and maskId use the same non-blank rule; values stay verbatim.
    for (const char* literal : blankLiterals) {
        const json blankValue = parseJson(literal);
        {
            json candidate = fullDetailIntent();
            candidate["artProfile"] = blankValue;
            expectIntentInvalid(candidate, "render.intent.artProfile");
        }
        {
            json candidate = fullDetailIntent();
            candidate["maskId"] = blankValue;
            expectIntentInvalid(candidate, "render.intent.maskId");
        }
    }
    {
        json candidate = fullDetailIntent();
        candidate["artProfile"] = " Adobe Standard ";
        candidate["maskId"] = "\xE3\x80\x80" "mask-17 ";
        const RenderIntentV2 decoded = expectIntentValid(candidate);
        CAPTRAW_CHECK(decoded.artProfile.has_value() &&
                      *decoded.artProfile == " Adobe Standard ");
        CAPTRAW_CHECK(decoded.maskId.has_value() &&
                      *decoded.maskId == "\xE3\x80\x80" "mask-17 ");
    }
}

void testIntentGenerationSafeIntegers() {
    const char* rejectedLiterals[] = {
        "0", "-0", "0.0", "-0.0", "-1", "-100", "-9007199254740991",
        "-9007199254740992", "1.5", "0.1", "-1.5", "9007199254740992",
        "9007199254740993", "9007199254740992.0", "9007199254740993.0", "1e16",
        "1e100", "1e308", "1.7976931348623157e308", "18446744073709551615",
        "18446744073709551616", "9223372036854775807", "9223372036854775808",
        "-9223372036854775808", "-9223372036854775809",
    };
    for (const char* literal : rejectedLiterals) {
        expectIntentInvalid(parseJson(renderIntentParamsFromRaw(literal)),
                            "render.intent.generation");
        const auto lineResult = decodeRequestLine(intentLineWithRawGeneration("1", literal));
        const auto* error = std::get_if<CodecError>(&lineResult);
        CAPTRAW_CHECK(error != nullptr);
        if (error != nullptr) {
            CAPTRAW_CHECK(error->code == CodecErrorCode::InvalidRequest);
            CAPTRAW_CHECK(error->message.rfind("render.intent.generation", 0) == 0);
            CAPTRAW_CHECK(error->id == 1);
        }
    }
    const char* nonNumberLiterals[] = {"\"7\"", "null", "true", "false", "[]", "{}"};
    for (const char* literal : nonNumberLiterals) {
        expectIntentInvalid(parseJson(renderIntentParamsFromRaw(literal)),
                            "render.intent.generation");
    }

    // Hand-built nlohmann values (impossible from strict JSON text parsing)
    // must also be rejected without float-to-int overflow.
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    const double maxDouble = std::numeric_limits<double>::max();
    const double literalMax = static_cast<double>(kMaxSafeInteger);
    const double badDoubles[] = {
        0.0, -0.0, -1.0, 0.5, 1.5, 4503599627370495.5, nan, inf, -inf, maxDouble,
        -maxDouble, literalMax + 1.0, std::nextafter(literalMax, maxDouble),
    };
    for (const double value : badDoubles) {
        json candidate = minimalIntent();
        candidate["generation"] = value;
        expectIntentInvalid(candidate, "render.intent.generation");
    }
    json nanLineParams = minimalIntent();
    nanLineParams["generation"] = nan;
    expectIntentInvalid(nanLineParams, "render.intent.generation");

    json goodMax = minimalIntent();
    goodMax["generation"] = literalMax;
    const RenderIntentV2 maxDecoded = expectIntentValid(goodMax);
    CAPTRAW_CHECK(maxDecoded.generation == kMaxSafeInteger);

    json goodOne = minimalIntent();
    goodOne["generation"] = 1.0;
    const RenderIntentV2 oneDecoded = expectIntentValid(goodOne);
    CAPTRAW_CHECK(oneDecoded.generation == 1);

    // A numeric literal that overflows IEEE-754 double is rejected by
    // nlohmann at parse time (parse_error), whereas JS JSON.parse would yield
    // Infinity and the TS validator would reject it as invalid_request.
    for (const char* literal : {"1e309", "1e400", "-1e400"}) {
        const auto error = expectLineError(intentLineWithRawGeneration("1", literal),
                                           CodecErrorCode::ParseError, "invalid JSON");
        CAPTRAW_CHECK(error.id.is_null());
    }
}

void testIntentViewRules() {
    for (const json& value : {json(nullptr), json::array(), json("fit"), json(7), json(true)}) {
        json candidate = minimalIntent();
        candidate["view"] = value;
        expectIntentInvalid(candidate, "render.intent.view");
    }

    const json detailBase = detailIntentWithBaseView();
    for (const char* key : {"x", "y", "width", "height"}) {
        json candidate = detailBase;
        candidate["view"].erase(key);
        expectIntentInvalid(candidate, std::string("render.intent.view.") + key);
    }

    const json badNonNegative[] = {
        json(-1), json(1.5), json(nanValue()), json(9007199254740992.0),
        json(9007199254740992LL), json("0"), json(nullptr), json(true), json::array(),
        json::object(),
    };
    for (const json& bad : badNonNegative) {
        for (const char* key : {"x", "y"}) {
            json candidate = detailBase;
            candidate["view"][key] = bad;
            expectIntentInvalid(candidate, std::string("render.intent.view.") + key);
        }
    }

    const json badPositive[] = {
        json(0), json(0.0), json(-1), json(-10), json(0.5), json(1.5), json(nanValue()),
        json(infinityValue()), json(9007199254740992.0), json(9007199254740992LL),
        json("4"), json(nullptr), json(true), json::array(), json::object(),
    };
    for (const json& bad : badPositive) {
        for (const char* key : {"width", "height"}) {
            json candidate = detailBase;
            candidate["view"][key] = bad;
            expectIntentInvalid(candidate, std::string("render.intent.view.") + key);
        }
    }

    {
        json candidate = detailBase;
        candidate["view"]["x"] = -0.0; // JS: -0 is non-negative and a safe integer
        const RenderIntentV2 decoded = expectIntentValid(candidate);
        CAPTRAW_CHECK(decoded.view.x == 0);
    }
    {
        json candidate = detailBase;
        candidate["view"]["width"] = 0.0; // zero is still not positive
        expectIntentInvalid(candidate, "render.intent.view.width");
    }

    // fit accepts only "kind"; any region or extra key is rejected.
    for (const auto& [key, value] :
         std::initializer_list<std::pair<const char*, json>>{
             {"x", json(0)}, {"y", json(0)}, {"width", json(10)},
             {"height", json(10)}, {"scale", json(1)}}) {
        json candidate = minimalIntent();
        candidate["view"][key] = value;
        expectIntentInvalid(candidate, std::string("render.intent.view.") + key);
    }
    {
        json candidate = detailBase;
        candidate["view"]["scale"] = 1;
        expectIntentInvalid(candidate, "render.intent.view.scale");
    }

    for (const json& badKind :
         {json("region"), json("FIT"), json("Detail"), json(""), json(" fit"),
          json(nullptr), json(5), json(true), json::array(), json::object()}) {
        json candidate = minimalIntent();
        candidate["view"]["kind"] = badKind;
        expectIntentInvalid(candidate, "render.intent.view.kind");
    }
    {
        json candidate = minimalIntent();
        candidate["view"].erase("kind");
        expectIntentInvalid(candidate, "render.intent.view.kind");
    }
    {
        json candidate = minimalIntent();
        candidate["view"]["kind"] = "detail";
        expectIntentInvalid(candidate, "render.intent.view.x");
    }
}

void testIntentAdjustmentsOpaque() {
    for (const json& bad : {json(nullptr), json::array(), json("exposure"), json(1),
                            json(true), json(false), json(1.5)}) {
        json candidate = minimalIntent();
        candidate["adjustments"] = bad;
        expectIntentInvalid(candidate, "render.intent.adjustments");
    }
    {
        json candidate = minimalIntent();
        candidate.erase("adjustments");
        expectIntentInvalid(candidate, "render.intent.adjustments");
    }

    const json adjustments = parseJson(R"({
      "exposure": 0.35, "temperature": 5200, "tint": 0, "contrast": 12, "saturation": 0,
      "hdrEnabled": true,
      "curve": [{"x": 0, "y": 0}, {"x": 1, "y": 1}],
      "masks": [],
      "crop": null,
      "futureUnknownGroup": {
        "model": "vendor-v9",
        "parameters": [1, 2, {"nested": true}],
        "deep": {"deeper": {"deepest": [null, false, "text", -1.5, 9007199254740991, 18446744073709551615]}}
      },
      "negative": -123456789,
      "float": 1.25e-7,
      "emptyObject": {},
      "emptyArray": [],
      "dot.key": "kept",
      "": "empty-key",
      "escaped\"quote\\backslash": "line\nbreak\ttab",
      "nonAscii": "\u4e2d\u6587"
    })");
    json candidate = minimalIntent();
    candidate["adjustments"] = adjustments;
    candidate["displayColorSpace"] = "srgb";
    const RenderIntentV2 decoded = expectIntentValid(candidate);
    CAPTRAW_CHECK(decoded.adjustments == adjustments);
    CAPTRAW_CHECK(decoded.adjustments.size() == adjustments.size());
    CAPTRAW_CHECK(decoded.adjustments.size() == 18);
    for (auto it = adjustments.begin(); it != adjustments.end(); ++it) {
        CAPTRAW_CHECK(decoded.adjustments.contains(it.key()));
        CAPTRAW_CHECK(decoded.adjustments.at(it.key()) == *it);
    }
    CAPTRAW_CHECK(decoded.adjustments["futureUnknownGroup"]["parameters"].size() == 3);
    CAPTRAW_CHECK(decoded.adjustments["futureUnknownGroup"]["parameters"][2]["nested"] == true);
    CAPTRAW_CHECK(decoded.adjustments["futureUnknownGroup"]["deep"]["deeper"]["deepest"][4] ==
                  9007199254740991LL);
    CAPTRAW_CHECK(decoded.adjustments["futureUnknownGroup"]["deep"]["deeper"]["deepest"][5] ==
                  18446744073709551615ULL);
    CAPTRAW_CHECK(decoded.adjustments["curve"][1]["x"] == 1);
    CAPTRAW_CHECK(decoded.adjustments["curve"][1]["y"] == 1);
    CAPTRAW_CHECK(decoded.adjustments["masks"].is_array() && decoded.adjustments["masks"].empty());
    CAPTRAW_CHECK(decoded.adjustments["crop"].is_null());
    CAPTRAW_CHECK(decoded.adjustments["emptyObject"].is_object() &&
                  decoded.adjustments["emptyObject"].empty());
    CAPTRAW_CHECK(decoded.adjustments["emptyArray"].is_array() &&
                  decoded.adjustments["emptyArray"].empty());
    CAPTRAW_CHECK(decoded.adjustments["dot.key"] == "kept");
    CAPTRAW_CHECK(decoded.adjustments[""] == "empty-key");
    CAPTRAW_CHECK(decoded.adjustments["escaped\"quote\\backslash"] == "line\nbreak\ttab");
    CAPTRAW_CHECK(decoded.adjustments["nonAscii"] == "\xE4\xB8\xAD\xE6\x96\x87");
    CAPTRAW_CHECK(decoded.raw.at("adjustments") == adjustments);
    CAPTRAW_CHECK(parseJson(decoded.adjustments.dump()) == adjustments);
    // hdrEnabled is opaque here: it never rewrites displayColorSpace.
    CAPTRAW_CHECK(decoded.adjustments["hdrEnabled"] == true);
    CAPTRAW_CHECK(decoded.displayColorSpace == DisplayColorSpaceV2::Srgb);

    json emptyAdjustments = minimalIntent();
    emptyAdjustments["adjustments"] = json::object();
    const RenderIntentV2 emptyDecoded = expectIntentValid(emptyAdjustments);
    CAPTRAW_CHECK(emptyDecoded.adjustments.is_object() && emptyDecoded.adjustments.empty());
}

void testIntentLayersAndEnums() {
    for (const json& bad :
         {json(nullptr), json::array(), json("mask"), json(7), json(true), json(false)}) {
        json candidate = fullDetailIntent();
        candidate["layers"] = bad;
        expectIntentInvalid(candidate, "render.intent.layers");
    }
    for (const char* key : {"mask", "luminance", "sampling"}) {
        for (const json& bad :
             {json("yes"), json(1), json(0), json(nullptr), json::array(), json::object(),
              json("true")}) {
            json candidate = fullDetailIntent();
            candidate["layers"][key] = bad;
            expectIntentInvalid(candidate, std::string("render.intent.layers.") + key);
        }
    }
    for (const char* key : {"previous", "maskId", "sample"}) {
        json candidate = fullDetailIntent();
        candidate["layers"][key] = true;
        expectIntentInvalid(candidate, std::string("render.intent.layers.") + key);
    }

    // Unknown intent fields, including v1-style names placed at the envelope.
    for (const char* key : {"exposure", "session", "artprofile", "Priority", "param", "frames"}) {
        json candidate = minimalIntent();
        candidate[key] = 1;
        expectIntentInvalid(candidate, std::string("render.intent.") + key);
    }
    // TS checks onlyKeys before required fields: the unknown key is reported.
    expectIntentInvalid(parseJson(R"({"view":{"kind":"fit"},"exposure":1.25})"),
                        "render.intent.exposure");

    for (const char* key : {"sessionId", "generation", "adjustments", "view",
                            "displayColorSpace"}) {
        json missing = minimalIntent();
        missing.erase(key);
        expectIntentInvalid(missing, std::string("render.intent.") + key);
        json nulled = minimalIntent();
        nulled[key] = nullptr;
        expectIntentInvalid(nulled, std::string("render.intent.") + key);
    }

    const json badStringTypes[] = {json(nullptr), json(5), json(true), json(false),
                                   json::array(), json::object()};
    for (const json& bad : badStringTypes) {
        {
            json c = fullDetailIntent();
            c["artProfile"] = bad;
            expectIntentInvalid(c, "render.intent.artProfile");
        }
        {
            json c = fullDetailIntent();
            c["maskId"] = bad;
            expectIntentInvalid(c, "render.intent.maskId");
        }
        {
            json c = minimalIntent();
            c["sessionId"] = bad;
            expectIntentInvalid(c, "render.intent.sessionId");
        }
        {
            json c = minimalIntent();
            c["displayColorSpace"] = bad;
            expectIntentInvalid(c, "render.intent.displayColorSpace");
        }
        {
            json c = fullDetailIntent();
            c["outputPreview"] = bad;
            expectIntentInvalid(c, "render.intent.outputPreview");
        }
        {
            json c = fullDetailIntent();
            c["priority"] = bad;
            expectIntentInvalid(c, "render.intent.priority");
        }
    }
    for (const json& badGeneration :
         {json(nullptr), json(true), json(false), json("7"), json::array(), json::object()}) {
        json c = minimalIntent();
        c["generation"] = badGeneration;
        expectIntentInvalid(c, "render.intent.generation");
    }

    const char* badDisplay[] = {"adobe-rgb", "rec2020", "sRGB", "", " display-p3",
                                "display-p3 "};
    for (const char* wire : badDisplay) {
        json candidate = minimalIntent();
        candidate["displayColorSpace"] = wire;
        expectIntentInvalid(candidate, "render.intent.displayColorSpace");
    }
    const char* badPreview[] = {"rec709-linear", "display-p3-linear", "ADOBE-RGB", "linear",
                                "", " adobe-rgb", "adobe-rgb "};
    for (const char* wire : badPreview) {
        json candidate = fullDetailIntent();
        candidate["outputPreview"] = wire;
        expectIntentInvalid(candidate, "render.intent.outputPreview");
    }
    const char* badPriority[] = {"export", "urgent", "INTERACTIVE", "", " detail",
                                 "detail "};
    for (const char* wire : badPriority) {
        json candidate = fullDetailIntent();
        candidate["priority"] = wire;
        expectIntentInvalid(candidate, "render.intent.priority");
    }
}

void testAckDecodeAndBoundaries() {
    const json params = minimalAck();
    const FrameAckV2 ack = expectAckValid(params);
    CAPTRAW_CHECK(ack.leaseId == "lease-17");
    CAPTRAW_CHECK(ack.sessionId == "session-scan-1");
    CAPTRAW_CHECK(ack.generation == 7);
    CAPTRAW_CHECK(ack.raw == params);

    for (const auto& [literal, expected] :
         std::initializer_list<std::pair<const char*, std::int64_t>>{
             {"1", 1}, {"7", 7}, {"9007199254740991", kMaxSafeInteger}, {"7.0", 7},
             {"9007199254740991.0", kMaxSafeInteger}, {"1e3", 1000}}) {
        const json candidate = parseJson(ackParamsFromRaw(literal));
        const FrameAckV2 decoded = expectAckValid(candidate);
        CAPTRAW_CHECK(decoded.generation == expected);
        const DecodedRequestV2 line =
            expectLineValid(ackLineWithRaw("7", R"("lease-17")", R"("s")", literal));
        CAPTRAW_CHECK(line.method() == RequestMethod::FrameAck);
        const auto* typed = std::get_if<FrameAckV2>(&line.payload);
        CAPTRAW_CHECK(typed != nullptr);
        if (typed != nullptr) CAPTRAW_CHECK(typed->generation == expected);
    }
    for (const char* literal :
         {"0", "-0", "0.0", "-1", "1.5", "0.1", "9007199254740992", "9007199254740992.0",
          "1e16", "18446744073709551615", "18446744073709551616", "1e308"}) {
        expectAckInvalid(parseJson(ackParamsFromRaw(literal)), "frame.ack.generation");
        const auto error = expectLineError(ackLineWithRaw("7", R"("lease-17")", R"("s")", literal),
                                           CodecErrorCode::InvalidRequest,
                                           "frame.ack.generation");
        CAPTRAW_CHECK(error.id == 7);
    }
    for (const char* literal : {"\"7\"", "null", "true", "[]", "{}"}) {
        expectAckInvalid(parseJson(ackParamsFromRaw(literal)), "frame.ack.generation");
    }
    {
        json candidate = minimalAck();
        candidate["generation"] = std::numeric_limits<double>::quiet_NaN();
        expectAckInvalid(candidate, "frame.ack.generation");
    }

    for (const json& value : {json(nullptr), json::array(), json("ack"), json(7), json(true),
                              json(false)}) {
        expectAckInvalid(value, "frame.ack");
    }
    for (const char* key : {"leaseId", "sessionId", "generation"}) {
        json missing = minimalAck();
        missing.erase(key);
        expectAckInvalid(missing, std::string("frame.ack.") + key);
        json nulled = minimalAck();
        nulled[key] = nullptr;
        expectAckInvalid(nulled, std::string("frame.ack.") + key);
    }
    const char* blankLiterals[] = {R"("")", R"(" ")", R"("\t\n")", R"("\u00a0")",
                                   R"("\u3000")", R"("\ufeff")", R"("\u2028")"};
    for (const char* literal : blankLiterals) {
        const std::string leaseRaw =
            std::string(R"({"leaseId":)") + literal + R"(,"sessionId":"s","generation":1})";
        expectAckInvalid(parseJson(leaseRaw), "frame.ack.leaseId");
        const std::string sessionRaw =
            std::string(R"({"leaseId":"lease-17","sessionId":)") + literal + R"(,"generation":1})";
        expectAckInvalid(parseJson(sessionRaw), "frame.ack.sessionId");
    }
    const json badIdTypes[] = {json(nullptr), json(7), json(true), json(false), json::array(),
                               json::object()};
    for (const json& bad : badIdTypes) {
        json lease = minimalAck();
        lease["leaseId"] = bad;
        expectAckInvalid(lease, "frame.ack.leaseId");
        json session = minimalAck();
        session["sessionId"] = bad;
        expectAckInvalid(session, "frame.ack.sessionId");
    }

    // Deprecated v1 names and extra payload fields are unknown fields.
    for (const char* key : {"pixels", "data", "bytes", "base64", "url", "revision",
                            "frameId", "extra"}) {
        json candidate = minimalAck();
        candidate[key] = 1;
        expectAckInvalid(candidate, std::string("frame.ack.") + key);
    }

    // Whitespace around real content is preserved verbatim.
    {
        json candidate = minimalAck();
        candidate["leaseId"] = "  lease-17  ";
        candidate["sessionId"] = "\xE3\x80\x80" "session-scan-1 ";
        const FrameAckV2 decoded = expectAckValid(candidate);
        CAPTRAW_CHECK(decoded.leaseId == "  lease-17  ");
        CAPTRAW_CHECK(decoded.sessionId == "\xE3\x80\x80" "session-scan-1 ");
    }
    // U+200B is content for JS trim(), hence a valid identifier character.
    {
        json candidate = minimalAck();
        candidate["leaseId"] = "\xE2\x80\x8B";
        const FrameAckV2 decoded = expectAckValid(candidate);
        CAPTRAW_CHECK(decoded.leaseId == "\xE2\x80\x8B");
    }

    // Shape-valid ack that matches no live lease is NOT a codec error: lease
    // existence and identity are the coordinator's concern (acknowledged=false).
    {
        const json unknownLease = parseJson(
            R"({"leaseId":"lease-unknown","sessionId":"session-unknown","generation":9007199254740991})");
        const FrameAckV2 decoded = expectAckValid(unknownLease);
        CAPTRAW_CHECK(decoded.leaseId == "lease-unknown");
        CAPTRAW_CHECK(decoded.sessionId == "session-unknown");
        CAPTRAW_CHECK(decoded.generation == kMaxSafeInteger);
        const json mismatchedIdentity = parseJson(
            R"({"leaseId":"lease-17","sessionId":"other-session","generation":99})");
        const FrameAckV2 mismatch = expectAckValid(mismatchedIdentity);
        CAPTRAW_CHECK(mismatch.leaseId == "lease-17");
        CAPTRAW_CHECK(mismatch.sessionId == "other-session");
        CAPTRAW_CHECK(mismatch.generation == 99);
    }
    {
        const json maxAck = parseJson(
            R"({"leaseId":"lease-max","sessionId":"session-max","generation":9007199254740991})");
        const FrameAckV2 decoded = expectAckValid(maxAck);
        CAPTRAW_CHECK(decoded.generation == kMaxSafeInteger);
    }
}

void testFrameAckResultCodecAndEncoding() {
    for (const bool acknowledged : {true, false}) {
        const json value = parseJson(std::string(R"({"leaseId":"lease-17","acknowledged":)") +
                                     (acknowledged ? "true" : "false") + "}");
        const auto result = decodeFrameAckResultV2(value);
        const auto* decoded = std::get_if<FrameAckResultV2>(&result);
        CAPTRAW_CHECK(decoded != nullptr);
        if (decoded != nullptr) {
            CAPTRAW_CHECK(decoded->leaseId == "lease-17");
            CAPTRAW_CHECK(decoded->acknowledged == acknowledged);
        }
        CAPTRAW_CHECK(std::get_if<CodecError>(&result) == nullptr);
    }
    auto expectAckResultInvalid = [](const json& value, const std::string& path) {
        const auto result = decodeFrameAckResultV2(value);
        const auto* error = std::get_if<CodecError>(&result);
        CAPTRAW_CHECK(error != nullptr);
        if (error == nullptr) return;
        CAPTRAW_CHECK(error->code == CodecErrorCode::InvalidRequest);
        CAPTRAW_CHECK(error->message.rfind(path, 0) == 0);
        CAPTRAW_CHECK(error->id.is_null());
    };
    expectAckResultInvalid(json(nullptr), "frame.ack.result");
    expectAckResultInvalid(json::array(), "frame.ack.result");
    expectAckResultInvalid(json("result"), "frame.ack.result");
    expectAckResultInvalid(parseJson(R"({"leaseId":"lease-17"})"), "frame.ack.result.acknowledged");
    for (const json& bad : {json("true"), json(1), json(0), json(nullptr), json::array(),
                            json::object()}) {
        json candidate = parseJson(R"({"leaseId":"lease-17","acknowledged":true})");
        candidate["acknowledged"] = bad;
        expectAckResultInvalid(candidate, "frame.ack.result.acknowledged");
    }
    for (const json& bad : {json(""), json(" "), json("\t"), json(nullptr), json(5),
                            json(true), json::array(), json::object()}) {
        json candidate = parseJson(R"({"leaseId":"x","acknowledged":true})");
        candidate["leaseId"] = bad;
        expectAckResultInvalid(candidate, "frame.ack.result.leaseId");
    }
    {
        json candidate = parseJson(R"({"leaseId":"lease-17","acknowledged":true})");
        candidate["leaseId"] = "\xC2\xA0";
        expectAckResultInvalid(candidate, "frame.ack.result.leaseId");
    }
    expectAckResultInvalid(
        parseJson(R"({"leaseId":"lease-17","acknowledged":true,"extra":1})"),
        "frame.ack.result.extra");

    CAPTRAW_CHECK(encodeFrameAckResult("ack-42", "lease-base-42", true) ==
                  R"({"id":"ack-42","result":{"leaseId":"lease-base-42","acknowledged":true}})");
    CAPTRAW_CHECK(encodeFrameAckResult("ack-42", "lease-base-42", false) ==
                  R"({"id":"ack-42","result":{"leaseId":"lease-base-42","acknowledged":false}})");
    CAPTRAW_CHECK(encodeFrameAckResult(json(1), "lease-17", true) ==
                  R"({"id":1,"result":{"leaseId":"lease-17","acknowledged":true}})");
    {
        const FrameAckResultV2 typed{"lease-17", false};
        CAPTRAW_CHECK(encodeFrameAckResult("ack-9", typed) ==
                      R"({"id":"ack-9","result":{"leaseId":"lease-17","acknowledged":false}})");
    }

    // Encoded output is compact, single-line, has exactly the contract keys,
    // and round-trips through the decoders.
    for (const bool acknowledged : {true, false}) {
        const std::string encoded = encodeFrameAckResult("ack-77", "lease-77", acknowledged);
        CAPTRAW_CHECK(encoded.find('\n') == std::string::npos);
        CAPTRAW_CHECK(encoded.find('\r') == std::string::npos);
        CAPTRAW_CHECK(encoded.find(": ") == std::string::npos);
        CAPTRAW_CHECK(encoded.find(", ") == std::string::npos);
        const json parsed = json::parse(encoded);
        CAPTRAW_CHECK(parsed.is_object() && parsed.size() == 2);
        CAPTRAW_CHECK(parsed["id"] == "ack-77");
        CAPTRAW_CHECK(parsed["result"].size() == 2);
        CAPTRAW_CHECK(parsed["result"]["leaseId"] == "lease-77");
        CAPTRAW_CHECK(parsed["result"]["acknowledged"] == acknowledged);
        const auto decoded = decodeFrameAckResultV2(parsed["result"]);
        const auto* value = std::get_if<FrameAckResultV2>(&decoded);
        CAPTRAW_CHECK(value != nullptr);
        if (value != nullptr) {
            CAPTRAW_CHECK(value->leaseId == "lease-77");
            CAPTRAW_CHECK(value->acknowledged == acknowledged);
        }
    }

    // Injection attempts in id and leaseId stay data.
    {
        const std::string sneakyId = "ack\",\"result\":{\"pwn\":true},\"x\":\"";
        const std::string sneakyLease = "lease\",\"acknowledged\":true,\"pwn\":\"x\n\r\t\\";
        const std::string encoded = encodeFrameAckResult(sneakyId, sneakyLease, false);
        CAPTRAW_CHECK(encoded.find('\n') == std::string::npos);
        CAPTRAW_CHECK(encoded.find('\r') == std::string::npos);
        const json parsed = json::parse(encoded);
        CAPTRAW_CHECK(parsed.is_object() && parsed.size() == 2);
        CAPTRAW_CHECK(parsed["id"] == sneakyId);
        CAPTRAW_CHECK(parsed["result"].is_object() && parsed["result"].size() == 2);
        CAPTRAW_CHECK(parsed["result"]["leaseId"] == sneakyLease);
        CAPTRAW_CHECK(parsed["result"]["acknowledged"] == false);
    }

    expectInvalidArgument([] { (void)encodeFrameAckResult(nullptr, "lease-17", true); });
    expectInvalidArgument([] { (void)encodeFrameAckResult(true, "lease-17", true); });
    expectInvalidArgument([] { (void)encodeFrameAckResult(1.5, "lease-17", true); });
    expectInvalidArgument([] { (void)encodeFrameAckResult(9007199254740992.0, "lease-17", true); });
    expectInvalidArgument([] { (void)encodeFrameAckResult(json::array(), "lease-17", true); });
    expectInvalidArgument([] { (void)encodeFrameAckResult(json::object(), "lease-17", true); });
    expectInvalidArgument([] { (void)encodeFrameAckResult("ack-1", "", true); });
    expectInvalidArgument([] { (void)encodeFrameAckResult("ack-1", "   ", true); });
    expectInvalidArgument([] { (void)encodeFrameAckResult("ack-1", "\t\n", true); });
    expectInvalidArgument([] {
        (void)encodeFrameAckResult("ack-1", "\xC2\xA0", true);
    });
    expectInvalidArgument([] {
        const FrameAckResultV2 bad{" ", false};
        (void)encodeFrameAckResult("ack-1", bad);
    });
}

void testErrorEnvelopeEncoding() {
    const std::string basic =
        encodeError("intent-42", "stale_generation",
                    "render.intent.generation is not newer than the accepted generation");
    CAPTRAW_CHECK(basic ==
                  R"({"id":"intent-42","error":{"code":"stale_generation","message":"render.intent.generation is not newer than the accepted generation"}})");
    CAPTRAW_CHECK(basic.find('\n') == std::string::npos);
    CAPTRAW_CHECK(basic.find(": ") == std::string::npos);
    const json parsed = json::parse(basic);
    CAPTRAW_CHECK(parsed.is_object() && parsed.size() == 2);
    CAPTRAW_CHECK(parsed["id"] == "intent-42");
    CAPTRAW_CHECK(parsed["error"].is_object() && parsed["error"].size() == 2);
    CAPTRAW_CHECK(parsed["error"]["code"] == "stale_generation");
    CAPTRAW_CHECK(parsed["error"]["message"] ==
                  "render.intent.generation is not newer than the accepted generation");

    for (const json& id : {json("id-1"), json(""), json(0), json(1), json(-1),
                           json(kMaxSafeInteger), json(-kMaxSafeInteger), json(1.0),
                           json(nullptr)}) {
        const std::string encoded = encodeError(id, "invalid_request", "bad shape");
        const json envelope = json::parse(encoded);
        CAPTRAW_CHECK(envelope.size() == 2);
        CAPTRAW_CHECK(envelope["id"] == id);
        CAPTRAW_CHECK(envelope["error"].size() == 2);
        CAPTRAW_CHECK(envelope["error"]["code"] == "invalid_request");
        CAPTRAW_CHECK(envelope["error"]["message"] == "bad shape");
    }

    CAPTRAW_CHECK(encodeError("id-1", CodecErrorCode::ParseError, "invalid JSON") ==
                  R"({"id":"id-1","error":{"code":"parse_error","message":"invalid JSON"}})");
    CAPTRAW_CHECK(encodeError("id-1", CodecErrorCode::InvalidRequest, "bad") ==
                  R"({"id":"id-1","error":{"code":"invalid_request","message":"bad"}})");
    CAPTRAW_CHECK(encodeError("id-1", CodecErrorCode::UnknownMethod, "nope") ==
                  R"({"id":"id-1","error":{"code":"unknown_method","message":"nope"}})");
    {
        CodecError error{CodecErrorCode::ParseError, "request: invalid JSON", nullptr};
        CAPTRAW_CHECK(encodeError(error) ==
                      R"({"id":null,"error":{"code":"parse_error","message":"request: invalid JSON"}})");
        error.id = "id-9";
        error.code = CodecErrorCode::UnknownMethod;
        CAPTRAW_CHECK(encodeError(error) ==
                      R"({"id":"id-9","error":{"code":"unknown_method","message":"request: invalid JSON"}})");
    }

    // Injection attempts in every string field are escaped by nlohmann.
    const std::string sneakyId = "id\",\"result\":{\"pwn\":true},\"x\":\"";
    const std::string sneakyCode = "code\",\"pwn\":1,\"z\":\"";
    const std::string sneakyMessage = "msg\"}, \"injected\": {\"a\": [1, 2]}, \"tail\": \"x\nsecond line\r\t\\";
    const std::string encoded = encodeError(sneakyId, sneakyCode, sneakyMessage);
    CAPTRAW_CHECK(encoded.find('\n') == std::string::npos);
    CAPTRAW_CHECK(encoded.find('\r') == std::string::npos);
    const json sneakyParsed = json::parse(encoded);
    CAPTRAW_CHECK(sneakyParsed.is_object() && sneakyParsed.size() == 2);
    CAPTRAW_CHECK(sneakyParsed["id"] == sneakyId);
    CAPTRAW_CHECK(sneakyParsed["error"].is_object() && sneakyParsed["error"].size() == 2);
    CAPTRAW_CHECK(sneakyParsed["error"]["code"] == sneakyCode);
    CAPTRAW_CHECK(sneakyParsed["error"]["message"] == sneakyMessage);
    CAPTRAW_CHECK(!sneakyParsed.contains("injected"));
    CAPTRAW_CHECK(!sneakyParsed.contains("result"));
    CAPTRAW_CHECK(!sneakyParsed.contains("pwn"));

    // Non-ASCII message text is preserved as UTF-8 and stays single-line.
    const std::string utf8Message = "render.error: \xE6\xBA\x90\xE6\x96\x87\xE4\xBB\xB6\xE8\xA7\xA3\xE7\xA0\x81\xE5\xA4\xB1\xE8\xB4\xA5";
    const std::string utf8Encoded = encodeError("id-1", "render_failed", utf8Message);
    CAPTRAW_CHECK(utf8Encoded.find('\n') == std::string::npos);
    CAPTRAW_CHECK(json::parse(utf8Encoded)["error"]["message"] == utf8Message);

    expectInvalidArgument([] { (void)encodeError(true, "invalid_request", "msg"); });
    expectInvalidArgument([] { (void)encodeError(false, "invalid_request", "msg"); });
    expectInvalidArgument([] { (void)encodeError(1.5, "invalid_request", "msg"); });
    expectInvalidArgument([] { (void)encodeError(9007199254740992.0, "invalid_request", "msg"); });
    expectInvalidArgument([] { (void)encodeError(-9007199254740992.0, "invalid_request", "msg"); });
    expectInvalidArgument([] { (void)encodeError(json::array(), "invalid_request", "msg"); });
    expectInvalidArgument([] { (void)encodeError(json::object(), "invalid_request", "msg"); });
    expectInvalidArgument([] { (void)encodeError("id-1", "", "msg"); });
    expectInvalidArgument([] { (void)encodeError("id-1", "   ", "msg"); });
    expectInvalidArgument([] { (void)encodeError("id-1", "\xC2\xA0", "msg"); });
    expectInvalidArgument([] { (void)encodeError("id-1", "invalid_request", ""); });
    expectInvalidArgument([] { (void)encodeError("id-1", "invalid_request", "   "); });
    expectInvalidArgument([] { (void)encodeError("id-1", "invalid_request", "\t\n"); });
    expectInvalidArgument([] { (void)encodeError("id-1", "invalid_request", "\xE3\x80\x80"); });
    expectInvalidArgument([] {
        CodecError bad{CodecErrorCode::ParseError, " ", nullptr};
        (void)encodeError(bad);
    });
}

void testRequestLineEnvelope() {
    // Wrapper around a valid ack payload, with configurable id/method/extra text.
    const std::string goodParams =
        R"({"leaseId":"lease-17","sessionId":"s","generation":7})";
    const std::string goodLine =
        R"({"id":"ack-1","method":"frame.ack","params":)" + goodParams + "}";

    // Syntax errors: parse_error with null id.
    const char* syntaxErrors[] = {
        "",
        "   ",
        "\t\r\n",
        "{",
        "}",
        "[1,2",
        R"({"id":1,"method":"frame.ack","params":})",
        R"({'id':1,'method':'frame.ack','params':{}})",
        R"({id:1,method:"frame.ack",params:{}})",
        R"({"id":1,"method":"frame.ack","params":{},})",
        R"({"id":1,})",
        R"({"id":1 "method":"frame.ack","params":{}})",
        R"({"id":NaN,"method":"frame.ack","params":{}})",
        R"({"id":1,"method":"frame.ack","params":{"x":Infinity}})",
        R"(// comment
{"id":1,"method":"frame.ack","params":{}})",
        "{\"id\":1,\"method\":\"frame.ack\",\"params\":{\"leaseId\":\"a\nb\"}}",
    };
    for (const char* text : syntaxErrors) {
        const CodecError error =
            expectLineError(text, CodecErrorCode::ParseError, "invalid JSON");
        CAPTRAW_CHECK(error.id.is_null());
    }

    // Trailing garbage or a second JSON value is never silently consumed.
    const char* trailingGarbage[] = {"x", " x", " {}", " 1", ",", "]", "null", " [1]",
                                     "garbage", "{}", "\x01"};
    for (const char* suffix : trailingGarbage) {
        const CodecError error =
            expectLineError(goodLine + suffix, CodecErrorCode::ParseError, "invalid JSON");
        CAPTRAW_CHECK(error.id.is_null());
    }
    expectLineError(intentLineWithRawGeneration("1", "7") + "\n" + goodLine,
                    CodecErrorCode::ParseError, "invalid JSON");

    // Leading/trailing JSON whitespace (including CRLF) is accepted: the
    // transport strips the line terminator; the codec sees one complete value.
    {
        const DecodedRequestV2 wrapped = expectLineValid(" \t\r\n" + goodLine + " \r\n\t");
        CAPTRAW_CHECK(wrapped.id == "ack-1");
        CAPTRAW_CHECK(wrapped.method() == RequestMethod::FrameAck);
    }

    // Valid JSON roots that are not objects.
    for (const char* text : {"null", "[]", "[1]", "\"frame.ack\"", "7", "true", "false"}) {
        const CodecError error =
            expectLineError(text, CodecErrorCode::InvalidRequest, "request");
        CAPTRAW_CHECK(error.id.is_null());
        CAPTRAW_CHECK(error.message.rfind("request: ", 0) == 0);
    }

    // id must be present and be a string or safe integer; otherwise the error
    // envelope carries id null.
    for (const char* text : {
             R"({"method":"frame.ack","params":{}})",
             R"({"id":null,"method":"frame.ack","params":{}})",
             R"({"id":true,"method":"frame.ack","params":{}})",
             R"({"id":false,"method":"frame.ack","params":{}})",
             R"({"id":1.5,"method":"frame.ack","params":{}})",
             R"({"id":9007199254740992,"method":"frame.ack","params":{}})",
             R"({"id":-9007199254740992,"method":"frame.ack","params":{}})",
             R"({"id":1e16,"method":"frame.ack","params":{}})",
             R"({"id":{},"method":"frame.ack","params":{}})",
             R"({"id":[],"method":"frame.ack","params":{}})",
         }) {
        const CodecError error = expectLineError(text, CodecErrorCode::InvalidRequest, "request.id");
        CAPTRAW_CHECK(error.id.is_null());
    }

    // Accepted id types are echoed verbatim.
    struct IdCase {
        const char* literal;
        json expected;
    };
    const IdCase idCases[] = {
        {R"("ack-77")", json("ack-77")},
        {R"("")", json("")},
        {R"("id with \"quotes\" and \u4e2d\u6587")", json("id with \"quotes\" and \xE4\xB8\xAD\xE6\x96\x87")},
        {R"(0)", json(0)},
        {R"(1)", json(1)},
        {R"(-1)", json(-1)},
        {R"(9007199254740991)", json(kMaxSafeInteger)},
        {R"(-9007199254740991)", json(-kMaxSafeInteger)},
        {R"(1.0)", json(1)},
        {R"(1e3)", json(1000)},
    };
    for (const auto& item : idCases) {
        const DecodedRequestV2 decoded = expectLineValid(ackLineWithRaw(item.literal,
                                                                         R"("lease-17")",
                                                                         R"("s")", "7"));
        CAPTRAW_CHECK(decoded.id == item.expected);
        CAPTRAW_CHECK(decoded.method() == RequestMethod::FrameAck);
        const auto* ack = std::get_if<FrameAckV2>(&decoded.payload);
        CAPTRAW_CHECK(ack != nullptr);
        if (ack != nullptr) CAPTRAW_CHECK(ack->generation == 7);
    }

    // Envelope accepts only id, method, params.
    for (const char* key : {"jsonrpc", "extra", "param", "ID", "result"}) {
        const std::string line = std::string(R"({"id":"id-5","method":"frame.ack","params":)") +
                                 goodParams + R"j(,")j" + key + R"j(":1})j";
        const CodecError error = expectLineError(line, CodecErrorCode::InvalidRequest,
                                                 std::string("request.") + key);
        CAPTRAW_CHECK(error.id == "id-5");
        const std::string numericLine =
            std::string(R"({"id":42,"method":"frame.ack","params":)") + goodParams +
            R"j(,")j" + key + R"j(":1})j";
        const CodecError numericError = expectLineError(
            numericLine, CodecErrorCode::InvalidRequest, std::string("request.") + key);
        CAPTRAW_CHECK(numericError.id == 42);
    }

    // method: missing/non-string -> invalid_request; unknown string -> unknown_method.
    for (const char* text : {
             R"({"id":"m-1","params":{}})",
             R"({"id":"m-1","method":null,"params":{}})",
             R"({"id":"m-1","method":1,"params":{}})",
             R"({"id":"m-1","method":true,"params":{}})",
             R"({"id":"m-1","method":[],"params":{}})",
             R"({"id":"m-1","method":{},"params":{}})",
         }) {
        const CodecError error =
            expectLineError(text, CodecErrorCode::InvalidRequest, "request.method");
        CAPTRAW_CHECK(error.id == "m-1");
    }
    for (const char* method : {"\"open\"", "\"update\"", "\"render.update\"",
                               "\"frame.ack \"", "\"Render.Intent\"", "\"\""}) {
        const std::string line = std::string(R"({"id":"m-2","method":)") + method +
                                 R"(,"params":{"bad":true}})";
        const CodecError error =
            expectLineError(line, CodecErrorCode::UnknownMethod, "request.method: unknown method");
        CAPTRAW_CHECK(error.id == "m-2");
    }
    {
        // Unknown method is diagnosed before params is inspected.
        const CodecError error = expectLineError(
            R"({"id":3,"method":"preview","params":[]})", CodecErrorCode::UnknownMethod,
            "request.method");
        CAPTRAW_CHECK(error.id == 3);
    }

    // params must be present and a JSON object.
    for (const char* method : {"render.intent", "frame.ack"}) {
        for (const char* paramsLiteral :
             {"null", "[]", "\"text\"", "1", "true", "false"}) {
            const std::string line = std::string(R"({"id":"p-1","method":")") + method +
                                     R"(","params":)" + paramsLiteral + "}";
            const CodecError error =
                expectLineError(line, CodecErrorCode::InvalidRequest, "request.params");
            CAPTRAW_CHECK(error.id == "p-1");
        }
        const std::string missing = std::string(R"({"id":"p-2","method":")") + method + R"("})";
        const CodecError error =
            expectLineError(missing, CodecErrorCode::InvalidRequest, "request.params");
        CAPTRAW_CHECK(error.id == "p-2");
    }

    // Typed params errors are invalid_request and echo the envelope id.
    {
        const std::string badIntentLine =
            intentLine("\"intent-bad\"", parseJson(renderIntentParamsFromRaw("0")));
        const CodecError error = expectLineError(
            badIntentLine, CodecErrorCode::InvalidRequest, "render.intent.generation");
        CAPTRAW_CHECK(error.id == "intent-bad");
    }
    {
        json params = minimalIntent();
        params["bogus"] = true;
        const CodecError error = expectLineError(intentLine("7", params),
                                                 CodecErrorCode::InvalidRequest,
                                                 "render.intent.bogus");
        CAPTRAW_CHECK(error.id == 7);
    }
    {
        json badAck = minimalAck();
        badAck["leaseId"] = "";
        const CodecError error = expectLineError(ackLine("\"ack-bad\"", badAck),
                                                 CodecErrorCode::InvalidRequest,
                                                 "frame.ack.leaseId");
        CAPTRAW_CHECK(error.id == "ack-bad");
        json extraAck = minimalAck();
        extraAck["pixels"] = json::array({1, 2, 3, 4});
        const CodecError extraError = expectLineError(ackLine("9", extraAck),
                                                      CodecErrorCode::InvalidRequest,
                                                      "frame.ack.pixels");
        CAPTRAW_CHECK(extraError.id == 9);
    }

    // Valid intent / ack lines round-trip through the envelope decoder.
    {
        const json params = fullDetailIntent();
        const DecodedRequestV2 decoded = expectLineValid(intentLine("\"intent-42\"", params));
        CAPTRAW_CHECK(decoded.id == "intent-42");
        CAPTRAW_CHECK(decoded.method() == RequestMethod::RenderIntent);
        const auto* intent = std::get_if<RenderIntentV2>(&decoded.payload);
        CAPTRAW_CHECK(intent != nullptr);
        if (intent != nullptr) {
            CAPTRAW_CHECK(intent->raw == params);
            CAPTRAW_CHECK(intent->generation == 8);
            CAPTRAW_CHECK(intent->view.kind == protocol::StreamKind::Detail);
        }
    }
    {
        const json params = minimalAck();
        const DecodedRequestV2 decoded = expectLineValid(ackLine("\"ack-42\"", params));
        CAPTRAW_CHECK(decoded.id == "ack-42");
        CAPTRAW_CHECK(decoded.method() == RequestMethod::FrameAck);
        const auto* ack = std::get_if<FrameAckV2>(&decoded.payload);
        CAPTRAW_CHECK(ack != nullptr);
        if (ack != nullptr) {
            CAPTRAW_CHECK(ack->raw == params);
            CAPTRAW_CHECK(ack->leaseId == "lease-17");
        }
    }
}

void testRenderIntentResultCodec() {
    const json full = parseJson(R"({
      "sessionId": "session-scan-1",
      "generation": 41,
      "artProfile": "Adobe Standard",
      "lensStatus": {
        "cameraMake": "Nikon", "cameraModel": "D850",
        "lens": "AF-S NIKKOR 24-70mm f/2.8E ED VR",
        "distortion": true, "vignette": true, "ca": true, "reason": ""
      },
      "geometry": {
        "rotation": 0, "angle": 0, "flipHorizontal": false, "flipVertical": false,
        "sourceFlipHorizontal": false, "sourceFlipVertical": false
      }
    })");
    const auto decodedResult = decodeRenderIntentResultV2(full);
    const auto* result = std::get_if<RenderIntentResultV2>(&decodedResult);
    CAPTRAW_CHECK(result != nullptr);
    if (result != nullptr) {
        CAPTRAW_CHECK(result->sessionId == "session-scan-1");
        CAPTRAW_CHECK(result->generation == 41);
        CAPTRAW_CHECK(result->artProfile == "Adobe Standard");
        CAPTRAW_CHECK(result->lensStatus.has_value() &&
                      *result->lensStatus == full.at("lensStatus"));
        CAPTRAW_CHECK(result->geometry.has_value() && *result->geometry == full.at("geometry"));

        // Encode the decoded result back; optional objects are carried verbatim.
        const std::string encoded = encodeRenderIntentResult("intent-41", *result);
        CAPTRAW_CHECK(encoded.find('\n') == std::string::npos);
        const json parsed = json::parse(encoded);
        CAPTRAW_CHECK(parsed.is_object() && parsed.size() == 2);
        CAPTRAW_CHECK(parsed["id"] == "intent-41");
        CAPTRAW_CHECK(parsed["result"].is_object() && parsed["result"] == full);
        CAPTRAW_CHECK(parsed["result"].size() == 5);
    }

    const json minimal = parseJson(
        R"({"sessionId":"session-scan-1","generation":1,"artProfile":""})");
    const auto minimalResult = decodeRenderIntentResultV2(minimal);
    const auto* minimalValue = std::get_if<RenderIntentResultV2>(&minimalResult);
    CAPTRAW_CHECK(minimalValue != nullptr);
    if (minimalValue != nullptr) {
        CAPTRAW_CHECK(minimalValue->generation == 1);
        CAPTRAW_CHECK(minimalValue->artProfile.empty());
        CAPTRAW_CHECK(!minimalValue->lensStatus.has_value());
        CAPTRAW_CHECK(!minimalValue->geometry.has_value());
        const std::string encoded = encodeRenderIntentResult(1, *minimalValue);
        CAPTRAW_CHECK(encoded ==
                      R"({"id":1,"result":{"sessionId":"session-scan-1","generation":1,"artProfile":""}})");
        const json parsed = json::parse(encoded);
        CAPTRAW_CHECK(parsed["result"].size() == 3);
        CAPTRAW_CHECK(!parsed["result"].contains("lensStatus"));
        CAPTRAW_CHECK(!parsed["result"].contains("geometry"));
    }

    // lensStatus / geometry internals are opaque v1 objects: no v1 field checks.
    {
        const json opaque = parseJson(R"({
          "sessionId": "s", "generation": 2, "artProfile": "profile",
          "lensStatus": {"anything": [1, 2, {"x": null}], "unknown": true},
          "geometry": {"rotation": "not-checked-here", "nested": {"deep": [false, null]}}
        })");
        const auto decoded = decodeRenderIntentResultV2(opaque);
        const auto* value = std::get_if<RenderIntentResultV2>(&decoded);
        CAPTRAW_CHECK(value != nullptr);
        if (value != nullptr) {
            CAPTRAW_CHECK(value->lensStatus.has_value() &&
                          *value->lensStatus == opaque.at("lensStatus"));
            CAPTRAW_CHECK(value->geometry.has_value() &&
                          *value->geometry == opaque.at("geometry"));
        }
    }

    auto expectResultInvalid = [](const json& value, const std::string& path) {
        const auto result = decodeRenderIntentResultV2(value);
        const auto* error = std::get_if<CodecError>(&result);
        CAPTRAW_CHECK(error != nullptr);
        if (error == nullptr) return;
        CAPTRAW_CHECK(error->code == CodecErrorCode::InvalidRequest);
        CAPTRAW_CHECK(error->message.rfind(path, 0) == 0);
        CAPTRAW_CHECK(error->id.is_null());
    };
    for (const json& value : {json(nullptr), json::array(), json("result"), json(1),
                              json(true)}) {
        expectResultInvalid(value, "render.intent.result");
    }
    for (const char* key : {"sessionId", "generation", "artProfile"}) {
        json missing = full;
        missing.erase(key);
        expectResultInvalid(missing, std::string("render.intent.result.") + key);
    }
    for (const json& bad : {json(""), json(" "), json("\t"), json("\u00a0"), json(nullptr),
                            json(5), json(true), json::array(), json::object()}) {
        json candidate = full;
        candidate["sessionId"] = bad;
        expectResultInvalid(candidate, "render.intent.result.sessionId");
    }
    for (const json& bad : {json(0), json(-1), json(1.5), json(9007199254740992.0),
                            json(9007199254740992LL), json("41"), json(nullptr), json(true)}) {
        json candidate = full;
        candidate["generation"] = bad;
        expectResultInvalid(candidate, "render.intent.result.generation");
    }
    for (const json& bad : {json(nullptr), json(5), json(true), json::array(),
                            json::object()}) {
        json candidate = full;
        candidate["artProfile"] = bad;
        expectResultInvalid(candidate, "render.intent.result.artProfile");
    }
    for (const json& bad : {json(nullptr), json::array(), json("status"), json(5),
                            json(true), json(false)}) {
        json lens = full;
        lens["lensStatus"] = bad;
        expectResultInvalid(lens, "render.intent.result.lensStatus");
        json geometry = full;
        geometry["geometry"] = bad;
        expectResultInvalid(geometry, "render.intent.result.geometry");
    }
    for (const char* key : {"lease", "leases", "pixels", "extra"}) {
        json candidate = full;
        candidate[key] = 1;
        expectResultInvalid(candidate, std::string("render.intent.result.") + key);
    }

    // Encoding validation and escaping.
    {
        RenderIntentResultV2 value;
        value.sessionId = "s";
        value.generation = 2;
        value.artProfile = "pro\",\"injected\":true,\"x\":\"\n\\";
        const std::string encoded = encodeRenderIntentResult("res\"id", value);
        CAPTRAW_CHECK(encoded.find('\n') == std::string::npos);
        const json parsed = json::parse(encoded);
        CAPTRAW_CHECK(parsed.size() == 2);
        CAPTRAW_CHECK(parsed["id"] == "res\"id");
        CAPTRAW_CHECK(parsed["result"].size() == 3);
        CAPTRAW_CHECK(parsed["result"]["artProfile"] == value.artProfile);
        CAPTRAW_CHECK(!parsed["result"].contains("injected"));
        CAPTRAW_CHECK(!parsed["result"].contains("lensStatus"));
        CAPTRAW_CHECK(!parsed["result"].contains("geometry"));
    }
    expectInvalidArgument([] {
        RenderIntentResultV2 value;
        value.sessionId = "s";
        value.generation = 2;
        value.artProfile = "p";
        (void)encodeRenderIntentResult(nullptr, value);
    });
    expectInvalidArgument([] {
        RenderIntentResultV2 value;
        value.sessionId = "s";
        value.generation = 2;
        value.artProfile = "p";
        (void)encodeRenderIntentResult(true, value);
    });
    expectInvalidArgument([] {
        RenderIntentResultV2 value;
        value.sessionId = "s";
        value.generation = 2;
        value.artProfile = "p";
        (void)encodeRenderIntentResult(1.5, value);
    });
    expectInvalidArgument([] {
        RenderIntentResultV2 value;
        value.sessionId = "";
        value.generation = 2;
        value.artProfile = "p";
        (void)encodeRenderIntentResult("id", value);
    });
    expectInvalidArgument([] {
        RenderIntentResultV2 value;
        value.sessionId = "   ";
        value.generation = 2;
        value.artProfile = "p";
        (void)encodeRenderIntentResult("id", value);
    });
    expectInvalidArgument([] {
        RenderIntentResultV2 value;
        value.sessionId = "\xC2\xA0";
        value.generation = 2;
        value.artProfile = "p";
        (void)encodeRenderIntentResult("id", value);
    });
    expectInvalidArgument([] {
        RenderIntentResultV2 value;
        value.sessionId = "s";
        value.generation = 0;
        value.artProfile = "p";
        (void)encodeRenderIntentResult("id", value);
    });
    expectInvalidArgument([] {
        RenderIntentResultV2 value;
        value.sessionId = "s";
        value.generation = kMaxSafeInteger + 1;
        value.artProfile = "p";
        (void)encodeRenderIntentResult("id", value);
    });
    expectInvalidArgument([] {
        RenderIntentResultV2 value;
        value.sessionId = "s";
        value.generation = 2;
        value.artProfile = "p";
        value.lensStatus = json::array();
        (void)encodeRenderIntentResult("id", value);
    });
    expectInvalidArgument([] {
        RenderIntentResultV2 value;
        value.sessionId = "s";
        value.generation = 2;
        value.artProfile = "p";
        value.geometry = json(nullptr);
        (void)encodeRenderIntentResult("id", value);
    });
    {
        RenderIntentResultV2 value;
        value.sessionId = "s";
        value.generation = kMaxSafeInteger;
        value.artProfile = "p";
        const std::string encoded = encodeRenderIntentResult(9007199254740991.0, value);
        const json parsed = json::parse(encoded);
        CAPTRAW_CHECK(parsed["id"] == 9007199254740991.0);
        CAPTRAW_CHECK(parsed["result"]["generation"] == kMaxSafeInteger);
        CAPTRAW_CHECK(parsed["result"]["artProfile"] == "p");
    }
}

void testEncodeResultEnvelope() {
    const std::string encoded = encodeResult("id-1", parseJson(R"({"ok":true,"n":2})"));
    CAPTRAW_CHECK(encoded == R"({"id":"id-1","result":{"n":2,"ok":true}})");
    const json parsed = json::parse(encoded);
    CAPTRAW_CHECK(parsed.size() == 2);
    CAPTRAW_CHECK(parsed["id"] == "id-1");
    CAPTRAW_CHECK(parsed["result"] == parseJson(R"({"ok":true,"n":2})"));
    CAPTRAW_CHECK(encodeResult(7, json::array({1, 2})) == R"({"id":7,"result":[1,2]})");
    expectInvalidArgument([] { (void)encodeResult(nullptr, json::object()); });
    expectInvalidArgument([] { (void)encodeResult(true, json::object()); });
    expectInvalidArgument([] { (void)encodeResult(1.5, json::object()); });
}

void testTruncatedLinesNeverThrow() {
    const std::string lines[] = {
        R"({"id":"intent-41","method":"render.intent","params":{"sessionId":"session-7f3a","generation":41,"adjustments":{"exposure":0.35,"curve":[{"x":0,"y":0},{"x":1,"y":1}],"masks":[],"crop":null},"view":{"kind":"detail","x":1200,"y":800,"width":1024,"height":768},"displayColorSpace":"display-p3","outputPreview":"adobe-rgb","layers":{"mask":true,"luminance":false,"sampling":true},"maskId":"mask-17","priority":"detail"}})",
        R"({"id":"ack-42","method":"frame.ack","params":{"leaseId":"lease-base-42","sessionId":"session-7f3a","generation":42}})",
        R"({"id":9,"method":"nope","params":{"x":[1,2,3]}})",
    };
    for (const std::string& line : lines) {
        for (std::size_t length = 0; length <= line.size(); ++length) {
            bool threw = false;
            bool acceptable = false;
            try {
                const auto result = decodeRequestLine(std::string_view(line.data(), length));
                if (const auto* value = std::get_if<DecodedRequestV2>(&result)) {
                    acceptable = !value->id.is_null();
                } else if (const auto* error = std::get_if<CodecError>(&result)) {
                    acceptable = error->code == CodecErrorCode::ParseError ||
                                 error->code == CodecErrorCode::InvalidRequest ||
                                 error->code == CodecErrorCode::UnknownMethod;
                    acceptable = acceptable && !error->message.empty();
                    acceptable = acceptable &&
                                 (error->id.is_null() || isValidRequestId(error->id));
                }
            } catch (...) {
                threw = true;
            }
            CAPTRAW_CHECK(!threw && acceptable);
        }
    }
}

} // namespace

int main() {
    testConstantsAndWireNames();
    testValidIntentDecoding();
    testFullDetailAndPriority();
    testProtocolDocumentExamples();
    testIntentIdentifiers();
    testIntentGenerationSafeIntegers();
    testIntentViewRules();
    testIntentAdjustmentsOpaque();
    testIntentLayersAndEnums();
    testAckDecodeAndBoundaries();
    testFrameAckResultCodecAndEncoding();
    testErrorEnvelopeEncoding();
    testRequestLineEnvelope();
    testRenderIntentResultCodec();
    testEncodeResultEnvelope();
    testTruncatedLinesNeverThrow();
    return captraw::rpc::test::summary("captraw_rpc_json_codec");
}
