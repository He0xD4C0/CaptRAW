// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/rpc/terminal_codec.hpp"

#include "test_support.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace {

using Json = nlohmann::json;

using captraw::protocol::StreamKind;
using captraw::rpc::CodecError;
using captraw::rpc::CodecErrorCode;
using captraw::rpc::decodeRenderErrorV2;
using captraw::rpc::decodeRenderEventV2;
using captraw::rpc::decodeRenderSupersededV2;
using captraw::rpc::decodeRenderTerminalV2;
using captraw::rpc::encodeRenderErrorV2;
using captraw::rpc::encodeRenderSupersededV2;
using captraw::rpc::RenderErrorV2;
using captraw::rpc::RenderEventV2;
using captraw::rpc::RenderSupersededV2;
using captraw::rpc::RenderTerminalV2;

[[nodiscard]] Json errorEvent() {
    return Json{{"event", "render.error"},
                {"sessionId", "session-1"},
                {"generation", 8},
                {"jobId", "job-8"},
                {"code", "render_failed"},
                {"message", "renderer failed"}};
}

[[nodiscard]] Json supersededEvent() {
    return Json{{"event", "render.superseded"},
                {"sessionId", "session-1"},
                {"generation", 41},
                {"jobId", "job-41"},
                {"kind", "fit"},
                {"supersededBy", 42}};
}

[[nodiscard]] Json terminalEvent() {
    return Json{
        {"event", "render.terminal"},
        {"sessionId", "session-1"},
        {"generation", 42},
        {"jobId", "job-42"},
        {"kind", "fit"},
        {"fullWidth", 1},
        {"fullHeight", 1},
        {"leases", Json::array({Json{{"leaseId", "lease-1"},
                                     {"sessionId", "session-1"},
                                     {"generation", 42},
                                     {"kind", "fit"},
                                     {"role", "base"},
                                     {"x", 0},
                                     {"y", 0},
                                     {"width", 1},
                                     {"height", 1},
                                     {"rowBytes", 4},
                                     {"encoding", "rgba8"},
                                     {"colorSpace", "srgb"}}})}};
}

void expectErrorPath(const Json& value, const std::string& path) {
    const auto decoded = decodeRenderErrorV2(value);
    CAPTRAW_CHECK(std::holds_alternative<CodecError>(decoded));
    if (const auto* error = std::get_if<CodecError>(&decoded)) {
        CAPTRAW_CHECK(error->code == CodecErrorCode::InvalidRequest);
        CAPTRAW_CHECK(error->id.is_null());
        CAPTRAW_CHECK(error->message.rfind(path + ": ", 0) == 0);
    }
}

void expectSupersededErrorPath(const Json& value, const std::string& path) {
    const auto decoded = decodeRenderSupersededV2(value);
    CAPTRAW_CHECK(std::holds_alternative<CodecError>(decoded));
    if (const auto* error = std::get_if<CodecError>(&decoded)) {
        CAPTRAW_CHECK(error->code == CodecErrorCode::InvalidRequest);
        CAPTRAW_CHECK(error->id.is_null());
        CAPTRAW_CHECK(error->message.rfind(path + ": ", 0) == 0);
    }
}

void expectEventErrorPath(const Json& value, const std::string& path) {
    const auto decoded = decodeRenderEventV2(value);
    CAPTRAW_CHECK(std::holds_alternative<CodecError>(decoded));
    if (const auto* error = std::get_if<CodecError>(&decoded)) {
        CAPTRAW_CHECK(error->code == CodecErrorCode::InvalidRequest);
        CAPTRAW_CHECK(error->id.is_null());
        CAPTRAW_CHECK(error->message.rfind(path + ": ", 0) == 0);
    }
}

void testErrorValidAndEncode() {
    const Json minimal = errorEvent();
    const auto decoded = decodeRenderErrorV2(minimal);
    CAPTRAW_CHECK(std::holds_alternative<RenderErrorV2>(decoded));
    if (!std::holds_alternative<RenderErrorV2>(decoded)) {
        return;
    }
    const RenderErrorV2& value = std::get<RenderErrorV2>(decoded);
    CAPTRAW_CHECK(value.sessionId == "session-1");
    CAPTRAW_CHECK(value.generation == 8);
    CAPTRAW_CHECK(value.jobId == "job-8");
    CAPTRAW_CHECK(!value.kind.has_value());
    CAPTRAW_CHECK(value.code == "render_failed");
    CAPTRAW_CHECK(value.message == "renderer failed");
    CAPTRAW_CHECK(!value.retryable.has_value());
    CAPTRAW_CHECK(value.raw == minimal);

    const std::string encoded = encodeRenderErrorV2(value);
    CAPTRAW_CHECK(encoded.find('\n') == std::string::npos);
    const Json encodedJson = Json::parse(encoded);
    CAPTRAW_CHECK(encodedJson == minimal);
    CAPTRAW_CHECK(encodedJson.size() == 6);
    CAPTRAW_CHECK(!encodedJson.contains("kind"));
    CAPTRAW_CHECK(!encodedJson.contains("retryable"));
    const auto roundTrip = decodeRenderErrorV2(encodedJson);
    CAPTRAW_CHECK(std::holds_alternative<RenderErrorV2>(roundTrip));
    if (std::holds_alternative<RenderErrorV2>(roundTrip)) {
        CAPTRAW_CHECK(std::get<RenderErrorV2>(roundTrip).raw == minimal);
        CAPTRAW_CHECK(encodeRenderErrorV2(std::get<RenderErrorV2>(roundTrip)) == encoded);
    }

    Json full = minimal;
    full["kind"] = "detail";
    full["retryable"] = false;
    full["code"] = "  code value  ";
    full["message"] = std::string("line1\n\"quoted\" \\ \xE4\xB8\xAD\xE6\x96\x87");
    const auto decodedFull = decodeRenderErrorV2(full);
    CAPTRAW_CHECK(std::holds_alternative<RenderErrorV2>(decodedFull));
    if (std::holds_alternative<RenderErrorV2>(decodedFull)) {
        const RenderErrorV2& typed = std::get<RenderErrorV2>(decodedFull);
        CAPTRAW_CHECK(typed.kind == StreamKind::Detail);
        CAPTRAW_CHECK(typed.retryable.has_value() && !*typed.retryable);
        CAPTRAW_CHECK(typed.code == "  code value  ");
        const std::string text = encodeRenderErrorV2(typed);
        CAPTRAW_CHECK(text.find('\n') == std::string::npos);
        const Json reparsed = Json::parse(text);
        CAPTRAW_CHECK(reparsed == full);
        CAPTRAW_CHECK(reparsed.at("retryable") == false);
        const auto again = decodeRenderErrorV2(reparsed);
        CAPTRAW_CHECK(std::holds_alternative<RenderErrorV2>(again));
        if (std::holds_alternative<RenderErrorV2>(again)) {
            CAPTRAW_CHECK(std::get<RenderErrorV2>(again).message == typed.message);
        }
    }

    full["kind"] = "fit";
    full["retryable"] = true;
    const auto fitRetry = decodeRenderErrorV2(full);
    CAPTRAW_CHECK(std::holds_alternative<RenderErrorV2>(fitRetry));
    if (std::holds_alternative<RenderErrorV2>(fitRetry)) {
        RenderErrorV2 rawIgnored = std::get<RenderErrorV2>(fitRetry);
        rawIgnored.raw = Json{{"event", "bogus"}, {"extra", true}};
        const Json out = Json::parse(encodeRenderErrorV2(rawIgnored));
        CAPTRAW_CHECK(out == full);
        CAPTRAW_CHECK(!out.contains("extra"));
    }
}

void testErrorInvalid() {
    for (const Json& bad : {Json(nullptr), Json::array(), Json("x"), Json(5), Json(true)}) {
        expectErrorPath(bad, "render.error");
    }

    Json value = errorEvent();
    value.erase("event");
    expectErrorPath(value, "render.error.event");
    for (const Json& event : {Json(nullptr), Json(5), Json("render.terminal"),
                              Json("render.superseded")}) {
        value = errorEvent();
        value["event"] = event;
        expectErrorPath(value, "render.error.event");
    }
    for (const char* key : {"extra", "lease", "leases", "pixels", "fullWidth", "trace"}) {
        value = errorEvent();
        value[key] = true;
        expectErrorPath(value, std::string("render.error.") + key);
    }
    value = Json{{"event", "render.error"}, {"lease", Json::object()}};
    expectErrorPath(value, "render.error.lease");

    for (const Json& bad : {Json(nullptr), Json(5), Json(""), Json("  \t"),
                            Json("\xE3\x80\x80"), Json::array(), Json::object()}) {
        value = errorEvent();
        value["sessionId"] = bad;
        expectErrorPath(value, "render.error.sessionId");
    }
    value = errorEvent();
    value.erase("sessionId");
    expectErrorPath(value, "render.error.sessionId");

    for (const Json& bad : {Json(nullptr), Json(0), Json(-1), Json(1.5),
                            Json(9007199254740992LL), Json("8"), Json(true),
                            Json(std::numeric_limits<double>::quiet_NaN()),
                            Json(std::numeric_limits<double>::infinity()),
                            Json(-std::numeric_limits<double>::infinity()),
                            Json(std::numeric_limits<std::int64_t>::min()),
                            Json(std::numeric_limits<std::uint64_t>::max())}) {
        value = errorEvent();
        value["generation"] = bad;
        expectErrorPath(value, "render.error.generation");
    }
    value = errorEvent();
    value.erase("generation");
    expectErrorPath(value, "render.error.generation");

    for (const Json& bad : {Json(nullptr), Json(5), Json(""), Json("  "),
                            Json("\xE3\x80\x80"), Json::array()}) {
        value = errorEvent();
        value["jobId"] = bad;
        expectErrorPath(value, "render.error.jobId");
    }
    value = errorEvent();
    value.erase("jobId");
    expectErrorPath(value, "render.error.jobId");

    for (const Json& bad : {Json(nullptr), Json(5), Json("FIT"), Json("Detail"),
                            Json("region"), Json(""), Json(true)}) {
        value = errorEvent();
        value["kind"] = bad;
        expectErrorPath(value, "render.error.kind");
    }

    for (const Json& bad : {Json(nullptr), Json(5), Json(""), Json(" \t "),
                            Json("\xE3\x80\x80"), Json::array()}) {
        value = errorEvent();
        value["code"] = bad;
        expectErrorPath(value, "render.error.code");
    }
    value = errorEvent();
    value.erase("code");
    expectErrorPath(value, "render.error.code");

    for (const Json& bad : {Json(nullptr), Json(5), Json(""), Json("   "),
                            Json("\xE3\x80\x80"), Json(false)}) {
        value = errorEvent();
        value["message"] = bad;
        expectErrorPath(value, "render.error.message");
    }
    value = errorEvent();
    value.erase("message");
    expectErrorPath(value, "render.error.message");

    for (const Json& bad : {Json(nullptr), Json(0), Json(1), Json("true"),
                            Json::array(), Json::object(),
                            Json(std::numeric_limits<double>::quiet_NaN()),
                            Json(std::numeric_limits<double>::infinity())}) {
        value = errorEvent();
        value["retryable"] = bad;
        expectErrorPath(value, "render.error.retryable");
    }

    // Numeric integral floats in range are accepted like JS numbers.
    value = errorEvent();
    value["generation"] = 8.0;
    CAPTRAW_CHECK(std::holds_alternative<RenderErrorV2>(decodeRenderErrorV2(value)));
    value["generation"] = 1e2;
    const auto hundred = decodeRenderErrorV2(value);
    CAPTRAW_CHECK(std::holds_alternative<RenderErrorV2>(hundred));
    if (std::holds_alternative<RenderErrorV2>(hundred)) {
        CAPTRAW_CHECK(std::get<RenderErrorV2>(hundred).generation == 100);
    }
    value = errorEvent();
    value["generation"] = 9007199254740991LL;
    const auto maxGeneration = decodeRenderErrorV2(value);
    CAPTRAW_CHECK(std::holds_alternative<RenderErrorV2>(maxGeneration));
    if (std::holds_alternative<RenderErrorV2>(maxGeneration)) {
        CAPTRAW_CHECK(std::get<RenderErrorV2>(maxGeneration).generation ==
                      9007199254740991LL);
        const Json encodedMax =
            Json::parse(encodeRenderErrorV2(std::get<RenderErrorV2>(maxGeneration)));
        CAPTRAW_CHECK(encodedMax.at("generation") == 9007199254740991LL);
    }
}

void testSupersededValidAndEncode() {
    const Json minimal = supersededEvent();
    const auto decoded = decodeRenderSupersededV2(minimal);
    CAPTRAW_CHECK(std::holds_alternative<RenderSupersededV2>(decoded));
    if (!std::holds_alternative<RenderSupersededV2>(decoded)) {
        return;
    }
    const RenderSupersededV2& value = std::get<RenderSupersededV2>(decoded);
    CAPTRAW_CHECK(value.sessionId == "session-1");
    CAPTRAW_CHECK(value.generation == 41);
    CAPTRAW_CHECK(value.jobId == "job-41");
    CAPTRAW_CHECK(value.kind == StreamKind::Fit);
    CAPTRAW_CHECK(value.supersededBy == 42);
    CAPTRAW_CHECK(value.raw == minimal);

    const std::string encoded = encodeRenderSupersededV2(value);
    CAPTRAW_CHECK(encoded.find('\n') == std::string::npos);
    const Json encodedJson = Json::parse(encoded);
    CAPTRAW_CHECK(encodedJson == minimal);
    CAPTRAW_CHECK(encodedJson.size() == 6);
    const auto roundTrip = decodeRenderSupersededV2(encodedJson);
    CAPTRAW_CHECK(std::holds_alternative<RenderSupersededV2>(roundTrip));
    if (std::holds_alternative<RenderSupersededV2>(roundTrip)) {
        CAPTRAW_CHECK(encodeRenderSupersededV2(std::get<RenderSupersededV2>(roundTrip)) ==
                      encoded);
    }

    Json edge = minimal;
    edge["kind"] = "detail";
    edge["generation"] = 9007199254740990LL;
    edge["supersededBy"] = 9007199254740991LL;
    edge["sessionId"] = "  session with spaces  ";
    edge["jobId"] = std::string("job-\"quoted\"-\n-\xE4\xB8\xAD");
    const auto edgeDecoded = decodeRenderSupersededV2(edge);
    CAPTRAW_CHECK(std::holds_alternative<RenderSupersededV2>(edgeDecoded));
    if (std::holds_alternative<RenderSupersededV2>(edgeDecoded)) {
        RenderSupersededV2 rawIgnored = std::get<RenderSupersededV2>(edgeDecoded);
        rawIgnored.raw = Json{{"event", "x"}, {"retryable", true}};
        const std::string encodedEdge = encodeRenderSupersededV2(rawIgnored);
        CAPTRAW_CHECK(encodedEdge.find('\n') == std::string::npos);
        const Json parsed = Json::parse(encodedEdge);
        CAPTRAW_CHECK(parsed == edge);
        CAPTRAW_CHECK(parsed.at("generation") == 9007199254740990LL);
        CAPTRAW_CHECK(parsed.at("supersededBy") == 9007199254740991LL);
    }

    edge = minimal;
    edge["generation"] = 1.0;
    edge["supersededBy"] = 2.0;
    const auto floatInts = decodeRenderSupersededV2(edge);
    CAPTRAW_CHECK(std::holds_alternative<RenderSupersededV2>(floatInts));
    if (std::holds_alternative<RenderSupersededV2>(floatInts)) {
        CAPTRAW_CHECK(std::get<RenderSupersededV2>(floatInts).generation == 1);
        CAPTRAW_CHECK(std::get<RenderSupersededV2>(floatInts).supersededBy == 2);
    }
}

void testSupersededInvalid() {
    for (const Json& bad : {Json(nullptr), Json::array(), Json("x"), Json(5), Json(false)}) {
        expectSupersededErrorPath(bad, "render.superseded");
    }

    Json value = supersededEvent();
    value.erase("event");
    expectSupersededErrorPath(value, "render.superseded.event");
    for (const Json& event : {Json(nullptr), Json(5), Json("render.terminal"),
                              Json("render.error")}) {
        value = supersededEvent();
        value["event"] = event;
        expectSupersededErrorPath(value, "render.superseded.event");
    }
    for (const char* key : {"extra", "lease", "leases", "retryable", "code", "message",
                            "fullWidth", "elapsedMs", "trace", "pixels"}) {
        value = supersededEvent();
        value[key] = true;
        expectSupersededErrorPath(value, std::string("render.superseded.") + key);
    }
    value = Json{{"event", "render.superseded"}, {"extra", true}};
    expectSupersededErrorPath(value, "render.superseded.extra");

    for (const Json& bad : {Json(nullptr), Json(5), Json(""), Json("  "),
                            Json("\xE3\x80\x80"), Json::array()}) {
        value = supersededEvent();
        value["sessionId"] = bad;
        expectSupersededErrorPath(value, "render.superseded.sessionId");
    }
    value = supersededEvent();
    value.erase("sessionId");
    expectSupersededErrorPath(value, "render.superseded.sessionId");

    for (const Json& bad : {Json(nullptr), Json(0), Json(-1), Json(1.5),
                            Json(9007199254740992LL), Json("41"), Json(true),
                            Json(std::numeric_limits<double>::quiet_NaN()),
                            Json(std::numeric_limits<double>::infinity()),
                            Json(-std::numeric_limits<double>::infinity())}) {
        value = supersededEvent();
        value["generation"] = bad;
        expectSupersededErrorPath(value, "render.superseded.generation");
    }
    value = supersededEvent();
    value.erase("generation");
    expectSupersededErrorPath(value, "render.superseded.generation");

    for (const Json& bad : {Json(nullptr), Json(5), Json(""), Json(" "),
                            Json("\xE3\x80\x80"), Json::array()}) {
        value = supersededEvent();
        value["jobId"] = bad;
        expectSupersededErrorPath(value, "render.superseded.jobId");
    }
    value = supersededEvent();
    value.erase("jobId");
    expectSupersededErrorPath(value, "render.superseded.jobId");

    for (const Json& bad : {Json(nullptr), Json(5), Json("FIT"), Json("Detail"),
                            Json("region"), Json(""), Json(true)}) {
        value = supersededEvent();
        value["kind"] = bad;
        expectSupersededErrorPath(value, "render.superseded.kind");
    }
    value = supersededEvent();
    value.erase("kind");
    expectSupersededErrorPath(value, "render.superseded.kind");

    for (const Json& bad : {Json(nullptr), Json(0), Json(-1), Json(1.5),
                            Json(9007199254740992LL), Json("42"), Json(false),
                            Json(std::numeric_limits<double>::quiet_NaN()),
                            Json(std::numeric_limits<double>::infinity()),
                            Json(-std::numeric_limits<double>::infinity())}) {
        value = supersededEvent();
        value["supersededBy"] = bad;
        expectSupersededErrorPath(value, "render.superseded.supersededBy");
    }
    value = supersededEvent();
    value.erase("supersededBy");
    expectSupersededErrorPath(value, "render.superseded.supersededBy");
    value = supersededEvent();
    value["supersededBy"] = 41;
    expectSupersededErrorPath(value, "render.superseded.supersededBy");
    value["supersededBy"] = 40;
    expectSupersededErrorPath(value, "render.superseded.supersededBy");
    value["supersededBy"] = 1;
    expectSupersededErrorPath(value, "render.superseded.supersededBy");
}

void testAggregateEventDispatch() {
    for (const Json& bad : {Json(nullptr), Json::array(), Json("x"), Json(9)}) {
        expectEventErrorPath(bad, "render.event");
    }
    Json missing = errorEvent();
    missing.erase("event");
    expectEventErrorPath(missing, "render.event.event");
    for (const Json& event : {Json(nullptr), Json(5), Json("render.bogus"), Json("")}) {
        Json value = errorEvent();
        value["event"] = event;
        expectEventErrorPath(value, "render.event.event");
    }

    const auto terminal = decodeRenderEventV2(terminalEvent());
    CAPTRAW_CHECK(std::holds_alternative<RenderEventV2>(terminal));
    if (const auto* event = std::get_if<RenderEventV2>(&terminal)) {
        CAPTRAW_CHECK(std::holds_alternative<RenderTerminalV2>(*event));
        if (const auto* typed = std::get_if<RenderTerminalV2>(event)) {
            CAPTRAW_CHECK(typed->leases.size() == 1);
        }
    }
    const auto error = decodeRenderEventV2(errorEvent());
    CAPTRAW_CHECK(std::holds_alternative<RenderEventV2>(error));
    if (const auto* event = std::get_if<RenderEventV2>(&error)) {
        CAPTRAW_CHECK(std::holds_alternative<RenderErrorV2>(*event));
        if (const auto* typed = std::get_if<RenderErrorV2>(event)) {
            CAPTRAW_CHECK(typed->code == "render_failed");
        }
    }
    const auto superseded = decodeRenderEventV2(supersededEvent());
    CAPTRAW_CHECK(std::holds_alternative<RenderEventV2>(superseded));
    if (const auto* event = std::get_if<RenderEventV2>(&superseded)) {
        CAPTRAW_CHECK(std::holds_alternative<RenderSupersededV2>(*event));
        if (const auto* typed = std::get_if<RenderSupersededV2>(event)) {
            CAPTRAW_CHECK(typed->supersededBy == 42);
        }
    }

    Json badError = errorEvent();
    badError.erase("code");
    expectEventErrorPath(badError, "render.error.code");
    badError = errorEvent();
    badError["leases"] = Json::array();
    expectEventErrorPath(badError, "render.error.leases");
    Json badSuperseded = supersededEvent();
    badSuperseded["supersededBy"] = 41;
    expectEventErrorPath(badSuperseded, "render.superseded.supersededBy");
    Json badTerminal = terminalEvent();
    badTerminal["leases"] = Json::array();
    expectEventErrorPath(badTerminal, "render.terminal.leases");

    // Cross-check typed encoders with the generic event decoder.
    const auto errorTyped = decodeRenderErrorV2(errorEvent());
    CAPTRAW_CHECK(std::holds_alternative<RenderErrorV2>(errorTyped));
    if (std::holds_alternative<RenderErrorV2>(errorTyped)) {
        const auto reparsed = decodeRenderEventV2(Json::parse(encodeRenderErrorV2(
            std::get<RenderErrorV2>(errorTyped))));
        CAPTRAW_CHECK(std::holds_alternative<RenderEventV2>(reparsed));
        if (const auto* event = std::get_if<RenderEventV2>(&reparsed)) {
            CAPTRAW_CHECK(std::holds_alternative<RenderErrorV2>(*event));
        }
    }
    const auto supTyped = decodeRenderSupersededV2(supersededEvent());
    CAPTRAW_CHECK(std::holds_alternative<RenderSupersededV2>(supTyped));
    if (std::holds_alternative<RenderSupersededV2>(supTyped)) {
        const auto reparsed = decodeRenderEventV2(Json::parse(encodeRenderSupersededV2(
            std::get<RenderSupersededV2>(supTyped))));
        CAPTRAW_CHECK(std::holds_alternative<RenderEventV2>(reparsed));
        if (const auto* event = std::get_if<RenderEventV2>(&reparsed)) {
            CAPTRAW_CHECK(std::holds_alternative<RenderSupersededV2>(*event));
        }
    }
    const auto terminalReparsed = decodeRenderEventV2(Json::parse(
        encodeRenderTerminalV2(std::get<RenderTerminalV2>(*std::get_if<RenderEventV2>(&terminal)))));
    CAPTRAW_CHECK(std::holds_alternative<RenderEventV2>(terminalReparsed));
    if (const auto* event = std::get_if<RenderEventV2>(&terminalReparsed)) {
        CAPTRAW_CHECK(std::holds_alternative<RenderTerminalV2>(*event));
    }
    (void)decodeRenderTerminalV2(terminalEvent());
}

void expectErrorEncodeThrow(const RenderErrorV2& value, const std::string& path) {
    try {
        (void)encodeRenderErrorV2(value);
        CAPTRAW_CHECK(false);
    } catch (const std::invalid_argument& error) {
        CAPTRAW_CHECK(std::string(error.what()).rfind("encodeRenderErrorV2: " + path + ": ",
                                                      0) == 0);
    }
}

void expectSupersededEncodeThrow(const RenderSupersededV2& value, const std::string& path) {
    try {
        (void)encodeRenderSupersededV2(value);
        CAPTRAW_CHECK(false);
    } catch (const std::invalid_argument& error) {
        CAPTRAW_CHECK(std::string(error.what())
                          .rfind("encodeRenderSupersededV2: " + path + ": ", 0) == 0);
    }
}

void testEncoderRejectsInvalidProgrammerInput() {
    RenderErrorV2 error;
    error.sessionId = "s";
    error.generation = 1;
    error.jobId = "j";
    error.code = "c";
    error.message = "m";
    error.sessionId.clear();
    expectErrorEncodeThrow(error, "render.error.sessionId");
    error.sessionId = "s";
    error.generation = 0;
    expectErrorEncodeThrow(error, "render.error.generation");
    error.generation = 1;
    error.jobId.clear();
    expectErrorEncodeThrow(error, "render.error.jobId");
    error.jobId = "j";
    error.code.clear();
    expectErrorEncodeThrow(error, "render.error.code");
    error.code = "c";
    error.message = "   ";
    expectErrorEncodeThrow(error, "render.error.message");
    error.message = "m";
    error.kind = static_cast<StreamKind>(99);
    expectErrorEncodeThrow(error, "render.error.kind");

    RenderSupersededV2 superseded;
    superseded.sessionId = "s";
    superseded.generation = 4;
    superseded.jobId = "j";
    superseded.kind = StreamKind::Fit;
    superseded.supersededBy = 5;
    superseded.sessionId.clear();
    expectSupersededEncodeThrow(superseded, "render.superseded.sessionId");
    superseded.sessionId = "s";
    superseded.generation = -1;
    expectSupersededEncodeThrow(superseded, "render.superseded.generation");
    superseded.generation = 4;
    superseded.jobId.clear();
    expectSupersededEncodeThrow(superseded, "render.superseded.jobId");
    superseded.jobId = "j";
    superseded.kind = static_cast<StreamKind>(99);
    expectSupersededEncodeThrow(superseded, "render.superseded.kind");
    superseded.kind = StreamKind::Fit;
    superseded.supersededBy = 4;
    expectSupersededEncodeThrow(superseded, "render.superseded.supersededBy");
    superseded.supersededBy = 3;
    expectSupersededEncodeThrow(superseded, "render.superseded.supersededBy");
    superseded.supersededBy = 5;
    CAPTRAW_CHECK(!encodeRenderSupersededV2(superseded).empty());
}

} // namespace

int main() {
    testErrorValidAndEncode();
    testErrorInvalid();
    testSupersededValidAndEncode();
    testSupersededInvalid();
    testAggregateEventDispatch();
    testEncoderRejectsInvalidProgrammerInput();
    return captraw::rpc::test::summary("captraw_rpc_render_event");
}
