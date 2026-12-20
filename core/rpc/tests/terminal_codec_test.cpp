// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// CHECK-style tests for the render.terminal / FrameLeaseV2 JSON codec
// (core/rpc). Cases mirror packages/contracts/render-v2.ts: validateFrameLease,
// validateHistogram, validateTrace, validateCurveHistogram and the terminal
// branch of parseRenderEventV2, plus docs/PROTOCOL-V2.md examples and the
// encoder's compactness/escaping/roundtrip/invalid-programmer-input rules.
// This source file is ASCII-only: Unicode text in fixtures uses \u escapes.
#include "captraw/rpc/terminal_codec.hpp"
#include "test_support.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace {

using nlohmann::json;
using namespace captraw::rpc;
namespace protocol = captraw::protocol;

constexpr std::int64_t kMax = kMaxSafeInteger;       // 2^53 - 1 = 9007199254740991
constexpr std::int64_t kTwo53 = 9007199254740992LL;  // 2^53, first unsafe integer

// ---------------------------------------------------------------------------
// Fixtures (mirror tests/unit/render-v2.test.mjs lease()/terminalEvent()/...)
// ---------------------------------------------------------------------------

json leaseFixture() {
    return json::parse(
        R"({"leaseId":"lease-17","sessionId":"session-scan-1","generation":7,"kind":"fit","role":"base","x":0,"y":0,"width":640,"height":360,"rowBytes":2560,"encoding":"rgba8","colorSpace":"srgb"})");
}

json zeroChannel() {
    json bins = json::array();
    for (std::size_t bin = 0; bin < kHistogramBinsV2; ++bin) {
        bins.push_back(0);
    }
    return bins;
}

json zeroChannelOfLength(std::size_t length) {
    json bins = json::array();
    for (std::size_t bin = 0; bin < length; ++bin) {
        bins.push_back(0);
    }
    return bins;
}

// histogram(counts = []): 3 channels of 256 bins filled cyclically with the
// pattern indexed by (channel * 256 + bin) % pattern.size(), as in the TS test.
json histogramPattern(std::initializer_list<int> pattern) {
    const std::vector<int> values(pattern.begin(), pattern.end());
    json channels = json::array();
    for (std::size_t channel = 0; channel < kHistogramChannelsV2; ++channel) {
        json bins = json::array();
        for (std::size_t bin = 0; bin < kHistogramBinsV2; ++bin) {
            bins.push_back(values[(channel * kHistogramBinsV2 + bin) % values.size()]);
        }
        channels.push_back(std::move(bins));
    }
    return channels;
}

json zeroHistogram() {
    json channels = json::array();
    for (std::size_t channel = 0; channel < kHistogramChannelsV2; ++channel) {
        channels.push_back(zeroChannel());
    }
    return channels;
}

json baseFloatLeaseFixture() {
    json value = leaseFixture();
    value["leaseId"] = "lease-18";
    value["generation"] = 8;
    value["kind"] = "detail";
    value["x"] = 120;
    value["y"] = 80;
    value["width"] = 257;
    value["height"] = 129;
    value["rowBytes"] = 257 * 8;
    value["encoding"] = "rgba16float-le";
    value["colorSpace"] = "display-p3";
    value["histogram"] = histogramPattern({0, 4, 17, 255});
    return value;
}

json maskLeaseFixture() {
    json value = leaseFixture();
    value["leaseId"] = "lease-mask-18";
    value["generation"] = 8;
    value["kind"] = "detail";
    value["role"] = "mask";
    value["x"] = 120;
    value["y"] = 80;
    value["width"] = 64;
    value["height"] = 48;
    value["rowBytes"] = 64 * 4;
    value["maskId"] = "mask-17";
    return value;
}

json luminanceLeaseFixture() {
    json value = leaseFixture();
    value["leaseId"] = "lease-luminance-18";
    value["generation"] = 8;
    value["kind"] = "detail";
    value["role"] = "luminance";
    value["x"] = 120;
    value["y"] = 80;
    value["width"] = 64;
    value["height"] = 48;
    value["rowBytes"] = 64 * 4;
    return value;
}

json linearLeaseFixture() {
    json value = leaseFixture();
    value["leaseId"] = "lease-linear-18";
    value["generation"] = 8;
    value["kind"] = "detail";
    value["role"] = "linear";
    value["x"] = 0;
    value["y"] = 0;
    value["width"] = 128;
    value["height"] = 72;
    value["rowBytes"] = 128 * 8;
    value["encoding"] = "rgba16float-le";
    value["colorSpace"] = "display-p3";
    value["outputProfile"] = "adobe-rgb";
    return value;
}

json terminalFixture() {
    return json::parse(
        R"({"event":"render.terminal","sessionId":"session-scan-1","generation":7,"jobId":"job-42","kind":"fit","fullWidth":8256,"fullHeight":5504,"leases":[{"leaseId":"lease-17","sessionId":"session-scan-1","generation":7,"kind":"fit","role":"base","x":0,"y":0,"width":640,"height":360,"rowBytes":2560,"encoding":"rgba8","colorSpace":"srgb"}]})");
}

json multiTerminalFixture() {
    json value = terminalFixture();
    value["generation"] = 8;
    value["jobId"] = "job-43";
    value["kind"] = "detail";
    value["leases"] = json::array({baseFloatLeaseFixture(), maskLeaseFixture(),
                                   luminanceLeaseFixture(), linearLeaseFixture()});
    value["elapsedMs"] = 42.5;
    value["curveHistogram"] = json::array({0, 0.25, 0.5, 1});
    value["trace"] = json::parse(
        R"({"stopWaitMs":1.2,"rtMs":30,"floatConvertMs":2,"floatWriteMs":3,"pngMs":0,"histMs":0.4,"totalMs":40})");
    return value;
}

// The four-attachment terminal example from docs/PROTOCOL-V2.md (one line,
// verbatim).
const char* const kProtocolExample =
    R"({"event":"render.terminal","sessionId":"session-7f3a","generation":42,"jobId":"job-9c1e","kind":"detail","fullWidth":8256,"fullHeight":5504,"leases":[{"leaseId":"lease-base-42","sessionId":"session-7f3a","generation":42,"kind":"detail","role":"base","x":1200,"y":800,"width":1024,"height":768,"rowBytes":8192,"encoding":"rgba16float-le","colorSpace":"display-p3"},{"leaseId":"lease-mask-42","sessionId":"session-7f3a","generation":42,"kind":"detail","role":"mask","maskId":"mask-17","x":1200,"y":800,"width":512,"height":384,"rowBytes":2048,"encoding":"rgba8","colorSpace":"srgb"},{"leaseId":"lease-luminance-42","sessionId":"session-7f3a","generation":42,"kind":"detail","role":"luminance","x":1200,"y":800,"width":512,"height":384,"rowBytes":2048,"encoding":"rgba8","colorSpace":"srgb"},{"leaseId":"lease-linear-42","sessionId":"session-7f3a","generation":42,"kind":"detail","role":"linear","x":0,"y":0,"width":8256,"height":5504,"rowBytes":66048,"encoding":"rgba16float-le","colorSpace":"display-p3","outputProfile":"adobe-rgb"}],"elapsedMs":42.5,"curveHistogram":[0,0.25,0.5,1],"trace":{"stopWaitMs":1.2,"rtMs":30,"floatConvertMs":2,"floatWriteMs":3,"pngMs":0,"histMs":0.4,"totalMs":40}})";

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

json nanValue() { return json(std::numeric_limits<double>::quiet_NaN()); }
json infinityValue() { return json(std::numeric_limits<double>::infinity()); }
json negInfinityValue() { return json(-std::numeric_limits<double>::infinity()); }

FrameLeaseV2 expectLeaseValid(const json& value) {
    const auto result = decodeFrameLeaseV2(value);
    const auto* decoded = std::get_if<FrameLeaseV2>(&result);
    if (decoded == nullptr) {
        const auto* error = std::get_if<CodecError>(&result);
        std::printf("  unexpected lease rejection: %s\n",
                    error != nullptr ? error->message.c_str() : "?");
    }
    CAPTRAW_CHECK(decoded != nullptr);
    return decoded != nullptr ? *decoded : FrameLeaseV2{};
}

void expectLeaseInvalid(const json& value, const std::string& path) {
    const auto result = decodeFrameLeaseV2(value);
    const auto* error = std::get_if<CodecError>(&result);
    if (error == nullptr) {
        std::printf("  unexpected lease acceptance; expected error at %s\n", path.c_str());
    }
    CAPTRAW_CHECK(error != nullptr);
    if (error == nullptr) return;
    CAPTRAW_CHECK(error->code == CodecErrorCode::InvalidRequest);
    const bool pathOk = error->message.rfind(path + ":", 0) == 0;
    if (!pathOk) {
        std::printf("  expected error path [%s], got [%s]\n", path.c_str(),
                    error->message.c_str());
    }
    CAPTRAW_CHECK(pathOk);
    CAPTRAW_CHECK(error->id.is_null());
}

RenderTerminalV2 expectTerminalValid(const json& value) {
    const auto result = decodeRenderTerminalV2(value);
    const auto* decoded = std::get_if<RenderTerminalV2>(&result);
    if (decoded == nullptr) {
        const auto* error = std::get_if<CodecError>(&result);
        std::printf("  unexpected terminal rejection: %s\n",
                    error != nullptr ? error->message.c_str() : "?");
    }
    CAPTRAW_CHECK(decoded != nullptr);
    return decoded != nullptr ? *decoded : RenderTerminalV2{};
}

void expectTerminalInvalid(const json& value, const std::string& path) {
    const auto result = decodeRenderTerminalV2(value);
    const auto* error = std::get_if<CodecError>(&result);
    if (error == nullptr) {
        std::printf("  unexpected terminal acceptance; expected error at %s\n", path.c_str());
    }
    CAPTRAW_CHECK(error != nullptr);
    if (error == nullptr) return;
    CAPTRAW_CHECK(error->code == CodecErrorCode::InvalidRequest);
    const bool pathOk = error->message.rfind(path + ":", 0) == 0;
    if (!pathOk) {
        std::printf("  expected error path [%s], got [%s]\n", path.c_str(),
                    error->message.c_str());
    }
    CAPTRAW_CHECK(pathOk);
    CAPTRAW_CHECK(error->id.is_null());
}

template <typename Mutate>
void expectTerminalEncodeInvalid(RenderTerminalV2 value, Mutate mutate, const char* what) {
    mutate(value);
    bool threw = false;
    try {
        (void)encodeRenderTerminalV2(value);
    } catch (const std::invalid_argument&) {
        threw = true;
    } catch (...) {
        threw = false;
    }
    if (!threw) {
        std::printf("  expected std::invalid_argument from encodeRenderTerminalV2: %s\n", what);
    }
    CAPTRAW_CHECK(threw);
}

template <typename Mutate>
void expectLeaseEncodeInvalid(FrameLeaseV2 value, Mutate mutate, const char* what) {
    mutate(value);
    bool threw = false;
    try {
        (void)encodeFrameLeaseV2(value);
    } catch (const std::invalid_argument&) {
        threw = true;
    } catch (...) {
        threw = false;
    }
    if (!threw) {
        std::printf("  expected std::invalid_argument from encodeFrameLeaseV2: %s\n", what);
    }
    CAPTRAW_CHECK(threw);
}

bool sameLease(const FrameLeaseV2& a, const FrameLeaseV2& b) {
    return a.leaseId == b.leaseId && a.sessionId == b.sessionId &&
           a.generation == b.generation && a.kind == b.kind && a.role == b.role &&
           a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height &&
           a.rowBytes == b.rowBytes && a.encoding == b.encoding &&
           a.colorSpace == b.colorSpace && a.maskId == b.maskId &&
           a.outputProfile == b.outputProfile && a.histogram == b.histogram;
}

bool sameTerminal(const RenderTerminalV2& a, const RenderTerminalV2& b) {
    if (a.sessionId != b.sessionId || a.generation != b.generation ||
        a.jobId != b.jobId || a.kind != b.kind || a.fullWidth != b.fullWidth ||
        a.fullHeight != b.fullHeight || a.elapsedMs != b.elapsedMs ||
        a.curveHistogram != b.curveHistogram || a.trace != b.trace) {
        return false;
    }
    if (a.leases.size() != b.leases.size()) return false;
    for (std::size_t i = 0; i < a.leases.size(); ++i) {
        if (!sameLease(a.leases[i], b.leases[i])) return false;
    }
    return true;
}

const std::vector<double>* curveSamples(const RenderTerminalV2& event) {
    if (!event.curveHistogram || !event.curveHistogram->has_value()) return nullptr;
    return &**event.curveHistogram;
}

double traceValue(const RenderTerminalV2& event, const std::string& name) {
    if (!event.trace) return -1.0;
    const auto it = event.trace->find(name);
    return it == event.trace->end() ? -1.0 : it->second;
}

// True when `text` contains no structural whitespace outside JSON strings,
// begins with '{' and ends with '}' (compact single-line JSON object).
bool isCompactSingleLine(const std::string& text) {
    if (text.size() < 2 || text.front() != '{' || text.back() != '}') return false;
    bool inString = false;
    bool escaped = false;
    for (const char raw : text) {
        if (inString) {
            if (escaped) {
                escaped = false;
            } else if (raw == '\\') {
                escaped = true;
            } else if (raw == '"') {
                inString = false;
            }
            continue;
        }
        if (raw == '"') {
            inString = true;
        } else if (raw == ' ' || raw == '\t' || raw == '\n' || raw == '\r') {
            return false;
        }
    }
    return !inString;
}

std::vector<std::string> objectKeys(const json& value) {
    std::vector<std::string> keys;
    if (!value.is_object()) return keys;
    for (auto it = value.begin(); it != value.end(); ++it) {
        keys.push_back(it.key());
    }
    return keys;
}

// Empty strings and strings consisting only of ECMAScript trim() whitespace
// (the set that String.prototype.trim() removes).
std::vector<json> blankStrings() {
    std::vector<json> values;
    values.push_back(json(""));
    values.push_back(json(" \t\n\r\f\v"));
    const char* const tokens[] = {
        R"("\u0009")", R"("\u000A")", R"("\u000B")", R"("\u000C")", R"("\u000D")",
        R"("\u0020")", R"("\u00A0")", R"("\u1680")", R"("\u2000")", R"("\u2001")",
        R"("\u2002")", R"("\u2003")", R"("\u2004")", R"("\u2005")", R"("\u2006")",
        R"("\u2007")", R"("\u2008")", R"("\u2009")", R"("\u200A")", R"("\u2028")",
        R"("\u2029")", R"("\u202F")", R"("\u205F")", R"("\u3000")", R"("\uFEFF")"};
    for (const char* token : tokens) {
        values.push_back(json::parse(token));
    }
    return values;
}

bool parsesAsJson(const std::string& text) {
    try {
        const json parsed = json::parse(text);
        (void)parsed;
        return true;
    } catch (const nlohmann::json::parse_error&) {
        return false;
    } catch (const nlohmann::json::exception&) {
        return false;
    }
}

// ---------------------------------------------------------------------------
// Constants, enums and the encoding/colorSpace compatibility table
// ---------------------------------------------------------------------------

void testConstantsAndWire() {
    CAPTRAW_CHECK(kHistogramChannelsV2 == 3);
    CAPTRAW_CHECK(kHistogramBinsV2 == 256);
    CAPTRAW_CHECK(kMax == 9007199254740991LL);
    CAPTRAW_CHECK(kMax == protocol::kMaxGeneration);

    CAPTRAW_CHECK(frameBytesPerPixel(FrameEncodingV2::Rgba8) == 4);
    CAPTRAW_CHECK(frameBytesPerPixel(FrameEncodingV2::Rgba16floatLe) == 8);
    CAPTRAW_CHECK(frameBytesPerPixel(static_cast<FrameEncodingV2>(9)) == 0);

    CAPTRAW_CHECK(toWire(protocol::StreamKind::Fit) == "fit");
    CAPTRAW_CHECK(toWire(protocol::StreamKind::Detail) == "detail");
    CAPTRAW_CHECK(toWire(protocol::LeaseRole::Base) == "base");
    CAPTRAW_CHECK(toWire(protocol::LeaseRole::Mask) == "mask");
    CAPTRAW_CHECK(toWire(protocol::LeaseRole::Luminance) == "luminance");
    CAPTRAW_CHECK(toWire(protocol::LeaseRole::Linear) == "linear");
    CAPTRAW_CHECK(toWire(static_cast<protocol::LeaseRole>(9)).empty());

    CAPTRAW_CHECK(toWire(FrameEncodingV2::Rgba8) == "rgba8");
    CAPTRAW_CHECK(toWire(FrameEncodingV2::Rgba16floatLe) == "rgba16float-le");
    CAPTRAW_CHECK(toWire(static_cast<FrameEncodingV2>(9)).empty());

    CAPTRAW_CHECK(toWire(FrameColorSpaceV2::Srgb) == "srgb");
    CAPTRAW_CHECK(toWire(FrameColorSpaceV2::DisplayP3) == "display-p3");
    CAPTRAW_CHECK(toWire(FrameColorSpaceV2::DisplayP3Linear) == "display-p3-linear");
    CAPTRAW_CHECK(toWire(FrameColorSpaceV2::Rec709Linear) == "rec709-linear");
    CAPTRAW_CHECK(toWire(static_cast<FrameColorSpaceV2>(9)).empty());

    for (const FrameColorSpaceV2 colorSpace : {FrameColorSpaceV2::Srgb,
                                               FrameColorSpaceV2::DisplayP3,
                                               FrameColorSpaceV2::DisplayP3Linear,
                                               FrameColorSpaceV2::Rec709Linear}) {
        CAPTRAW_CHECK(isFrameColorSpaceCompatible(FrameEncodingV2::Rgba8, colorSpace) ==
                      (colorSpace == FrameColorSpaceV2::Srgb));
        CAPTRAW_CHECK(isFrameColorSpaceCompatible(FrameEncodingV2::Rgba16floatLe, colorSpace) ==
                      (colorSpace != FrameColorSpaceV2::Srgb));
    }
    CAPTRAW_CHECK(!isFrameColorSpaceCompatible(static_cast<FrameEncodingV2>(7),
                                               FrameColorSpaceV2::Srgb));
    CAPTRAW_CHECK(!isFrameColorSpaceCompatible(FrameEncodingV2::Rgba8,
                                               static_cast<FrameColorSpaceV2>(7)));
}

// ---------------------------------------------------------------------------
// PROTOCOL-V2 four-attachment example: decode, encode, roundtrip
// ---------------------------------------------------------------------------

void testProtocolExample() {
    const json original = json::parse(kProtocolExample);
    const RenderTerminalV2 decoded = expectTerminalValid(original);
    CAPTRAW_CHECK(decoded.raw == original);
    CAPTRAW_CHECK(decoded.sessionId == "session-7f3a");
    CAPTRAW_CHECK(decoded.generation == 42);
    CAPTRAW_CHECK(decoded.jobId == "job-9c1e");
    CAPTRAW_CHECK(decoded.kind == protocol::StreamKind::Detail);
    CAPTRAW_CHECK(decoded.fullWidth == 8256);
    CAPTRAW_CHECK(decoded.fullHeight == 5504);
    CAPTRAW_CHECK(decoded.leases.size() == 4);
    if (decoded.leases.size() == 4) {
        const FrameLeaseV2& base = decoded.leases[0];
        CAPTRAW_CHECK(base.leaseId == "lease-base-42");
        CAPTRAW_CHECK(base.sessionId == "session-7f3a");
        CAPTRAW_CHECK(base.generation == 42);
        CAPTRAW_CHECK(base.kind == protocol::StreamKind::Detail);
        CAPTRAW_CHECK(base.role == protocol::LeaseRole::Base);
        CAPTRAW_CHECK(base.x == 1200);
        CAPTRAW_CHECK(base.y == 800);
        CAPTRAW_CHECK(base.width == 1024);
        CAPTRAW_CHECK(base.height == 768);
        CAPTRAW_CHECK(base.rowBytes == 8192);
        CAPTRAW_CHECK(base.encoding == FrameEncodingV2::Rgba16floatLe);
        CAPTRAW_CHECK(base.colorSpace == FrameColorSpaceV2::DisplayP3);
        CAPTRAW_CHECK(!base.maskId.has_value());
        CAPTRAW_CHECK(!base.outputProfile.has_value());
        CAPTRAW_CHECK(!base.histogram.has_value());
        CAPTRAW_CHECK(base.raw == original["leases"][0]);

        const FrameLeaseV2& mask = decoded.leases[1];
        CAPTRAW_CHECK(mask.leaseId == "lease-mask-42");
        CAPTRAW_CHECK(mask.role == protocol::LeaseRole::Mask);
        CAPTRAW_CHECK(mask.x == 1200);
        CAPTRAW_CHECK(mask.y == 800);
        CAPTRAW_CHECK(mask.width == 512);
        CAPTRAW_CHECK(mask.height == 384);
        CAPTRAW_CHECK(mask.rowBytes == 2048);
        CAPTRAW_CHECK(mask.encoding == FrameEncodingV2::Rgba8);
        CAPTRAW_CHECK(mask.colorSpace == FrameColorSpaceV2::Srgb);
        CAPTRAW_CHECK(mask.maskId.has_value() && *mask.maskId == "mask-17");
        CAPTRAW_CHECK(!mask.outputProfile.has_value());
        CAPTRAW_CHECK(!mask.histogram.has_value());

        const FrameLeaseV2& luminance = decoded.leases[2];
        CAPTRAW_CHECK(luminance.leaseId == "lease-luminance-42");
        CAPTRAW_CHECK(luminance.role == protocol::LeaseRole::Luminance);
        CAPTRAW_CHECK(luminance.width == 512);
        CAPTRAW_CHECK(luminance.height == 384);
        CAPTRAW_CHECK(luminance.rowBytes == 2048);
        CAPTRAW_CHECK(luminance.encoding == FrameEncodingV2::Rgba8);
        CAPTRAW_CHECK(luminance.colorSpace == FrameColorSpaceV2::Srgb);
        CAPTRAW_CHECK(!luminance.maskId.has_value());
        CAPTRAW_CHECK(!luminance.outputProfile.has_value());

        const FrameLeaseV2& linear = decoded.leases[3];
        CAPTRAW_CHECK(linear.leaseId == "lease-linear-42");
        CAPTRAW_CHECK(linear.role == protocol::LeaseRole::Linear);
        CAPTRAW_CHECK(linear.x == 0);
        CAPTRAW_CHECK(linear.y == 0);
        CAPTRAW_CHECK(linear.width == 8256);
        CAPTRAW_CHECK(linear.height == 5504);
        CAPTRAW_CHECK(linear.rowBytes == 66048);
        CAPTRAW_CHECK(linear.encoding == FrameEncodingV2::Rgba16floatLe);
        CAPTRAW_CHECK(linear.colorSpace == FrameColorSpaceV2::DisplayP3);
        CAPTRAW_CHECK(!linear.maskId.has_value());
        CAPTRAW_CHECK(linear.outputProfile.has_value() &&
                      *linear.outputProfile == OutputPreviewColorSpaceV2::AdobeRgb);
        CAPTRAW_CHECK(!linear.histogram.has_value());
    }

    CAPTRAW_CHECK(decoded.elapsedMs.has_value() && *decoded.elapsedMs == 42.5);
    const std::vector<double>* curve = curveSamples(decoded);
    CAPTRAW_CHECK(curve != nullptr);
    CAPTRAW_CHECK((curve != nullptr &&
                   *curve == std::vector<double>{0.0, 0.25, 0.5, 1.0}));
    CAPTRAW_CHECK(decoded.trace.has_value());
    CAPTRAW_CHECK(decoded.trace.has_value() && decoded.trace->size() == 7);
    CAPTRAW_CHECK(traceValue(decoded, "stopWaitMs") == 1.2);
    CAPTRAW_CHECK(traceValue(decoded, "rtMs") == 30.0);
    CAPTRAW_CHECK(traceValue(decoded, "floatConvertMs") == 2.0);
    CAPTRAW_CHECK(traceValue(decoded, "floatWriteMs") == 3.0);
    CAPTRAW_CHECK(traceValue(decoded, "pngMs") == 0.0);
    CAPTRAW_CHECK(traceValue(decoded, "histMs") == 0.4);
    CAPTRAW_CHECK(traceValue(decoded, "totalMs") == 40.0);

    // Each nested lease also passes the standalone validator unchanged.
    if (original.contains("leases") && original["leases"].is_array()) {
        for (std::size_t i = 0; i < original["leases"].size(); ++i) {
            const FrameLeaseV2 standalone = expectLeaseValid(original["leases"][i]);
            CAPTRAW_CHECK(standalone.raw == original["leases"][i]);
            if (i < decoded.leases.size()) {
                CAPTRAW_CHECK(sameLease(standalone, decoded.leases[i]));
            }
        }
    }

    // Encoding is compact, single-line and structurally equivalent.
    const std::string encoded = encodeRenderTerminalV2(decoded);
    CAPTRAW_CHECK(isCompactSingleLine(encoded));
    CAPTRAW_CHECK(encoded.find('\n') == std::string::npos);
    CAPTRAW_CHECK(encoded.find('\r') == std::string::npos);
    CAPTRAW_CHECK(encoded.back() != '\n');
    const json reparsed = json::parse(encoded);
    CAPTRAW_CHECK(reparsed == original);
    CAPTRAW_CHECK(objectKeys(reparsed) ==
                  (std::vector<std::string>{"curveHistogram", "elapsedMs", "event",
                                            "fullHeight", "fullWidth", "generation", "jobId",
                                            "kind", "leases", "sessionId", "trace"}));
    if (reparsed.contains("leases") && reparsed["leases"].is_array() &&
        reparsed["leases"].size() == 4) {
        CAPTRAW_CHECK(objectKeys(reparsed["leases"][0]) ==
                      (std::vector<std::string>{"colorSpace", "encoding", "generation",
                                                "height", "kind", "leaseId", "role", "rowBytes",
                                                "sessionId", "width", "x", "y"}));
        CAPTRAW_CHECK(objectKeys(reparsed["leases"][1]) ==
                      (std::vector<std::string>{"colorSpace", "encoding", "generation",
                                                "height", "kind", "leaseId", "maskId", "role",
                                                "rowBytes", "sessionId", "width", "x", "y"}));
        CAPTRAW_CHECK(objectKeys(reparsed["leases"][2]) ==
                      (std::vector<std::string>{"colorSpace", "encoding", "generation",
                                                "height", "kind", "leaseId", "role", "rowBytes",
                                                "sessionId", "width", "x", "y"}));
        CAPTRAW_CHECK(objectKeys(reparsed["leases"][3]) ==
                      (std::vector<std::string>{"colorSpace", "encoding", "generation",
                                                "height", "kind", "leaseId", "outputProfile",
                                                "role", "rowBytes", "sessionId", "width", "x",
                                                "y"}));
    }

    const RenderTerminalV2 again = expectTerminalValid(reparsed);
    CAPTRAW_CHECK(sameTerminal(decoded, again));
    CAPTRAW_CHECK(again.raw == original);
    const std::string encodedAgain = encodeRenderTerminalV2(again);
    CAPTRAW_CHECK(encodedAgain == encoded);

    // Aliases behave identically.
    const auto aliasDecoded = decodeRenderTerminalEvent(original);
    const auto* aliasValue = std::get_if<RenderTerminalV2>(&aliasDecoded);
    CAPTRAW_CHECK(aliasValue != nullptr);
    if (aliasValue != nullptr) {
        CAPTRAW_CHECK(sameTerminal(decoded, *aliasValue));
        CAPTRAW_CHECK(encodeRenderTerminalEvent(*aliasValue) == encoded);
    }
}

// ---------------------------------------------------------------------------
// Minimal terminal, exact compact encoding, key sets, optional null handling
// ---------------------------------------------------------------------------

void testMinimalTerminalAndExactEncoding() {
    const json original = terminalFixture();
    const RenderTerminalV2 decoded = expectTerminalValid(original);
    CAPTRAW_CHECK(decoded.raw == original);
    CAPTRAW_CHECK(decoded.sessionId == "session-scan-1");
    CAPTRAW_CHECK(decoded.generation == 7);
    CAPTRAW_CHECK(decoded.jobId == "job-42");
    CAPTRAW_CHECK(decoded.kind == protocol::StreamKind::Fit);
    CAPTRAW_CHECK(decoded.fullWidth == 8256);
    CAPTRAW_CHECK(decoded.fullHeight == 5504);
    CAPTRAW_CHECK(decoded.leases.size() == 1);
    CAPTRAW_CHECK(!decoded.elapsedMs.has_value());
    CAPTRAW_CHECK(!decoded.curveHistogram.has_value());
    CAPTRAW_CHECK(!decoded.trace.has_value());
    if (decoded.leases.size() == 1) {
        const FrameLeaseV2& base = decoded.leases[0];
        CAPTRAW_CHECK(base.leaseId == "lease-17");
        CAPTRAW_CHECK(base.sessionId == "session-scan-1");
        CAPTRAW_CHECK(base.generation == 7);
        CAPTRAW_CHECK(base.kind == protocol::StreamKind::Fit);
        CAPTRAW_CHECK(base.role == protocol::LeaseRole::Base);
        CAPTRAW_CHECK(base.x == 0 && base.y == 0);
        CAPTRAW_CHECK(base.width == 640 && base.height == 360);
        CAPTRAW_CHECK(base.rowBytes == 2560);
        CAPTRAW_CHECK(base.encoding == FrameEncodingV2::Rgba8);
        CAPTRAW_CHECK(base.colorSpace == FrameColorSpaceV2::Srgb);
        CAPTRAW_CHECK(!base.maskId.has_value());
        CAPTRAW_CHECK(!base.outputProfile.has_value());
        CAPTRAW_CHECK(!base.histogram.has_value());
    }

    // Exact compact single-line output; keys are nlohmann's lexicographic
    // order, values are contract names and numbers only.
    const std::string expectedLease =
        R"({"colorSpace":"srgb","encoding":"rgba8","generation":7,"height":360,"kind":"fit","leaseId":"lease-17","role":"base","rowBytes":2560,"sessionId":"session-scan-1","width":640,"x":0,"y":0})";
    const std::string expectedTerminal =
        std::string(R"({"event":"render.terminal","fullHeight":5504,"fullWidth":8256,"generation":7,"jobId":"job-42","kind":"fit","leases":[)") +
        expectedLease + R"(],"sessionId":"session-scan-1"})";
    const std::string encoded = encodeRenderTerminalV2(decoded);
    CAPTRAW_CHECK(encoded == expectedTerminal);
    CAPTRAW_CHECK(isCompactSingleLine(encoded));
    CAPTRAW_CHECK(encoded.find('\n') == std::string::npos);
    CAPTRAW_CHECK(encoded.find('\r') == std::string::npos);
    CAPTRAW_CHECK(encoded.find(' ') == std::string::npos);
    CAPTRAW_CHECK(encoded.find('\t') == std::string::npos);
    CAPTRAW_CHECK(encoded.back() == '}');
    CAPTRAW_CHECK(encoded.find("elapsedMs") == std::string::npos);
    CAPTRAW_CHECK(encoded.find("curveHistogram") == std::string::npos);
    CAPTRAW_CHECK(encoded.find("trace") == std::string::npos);
    CAPTRAW_CHECK(encoded.find("maskId") == std::string::npos);
    CAPTRAW_CHECK(encoded.find("outputProfile") == std::string::npos);
    CAPTRAW_CHECK(encoded.find("histogram") == std::string::npos);

    if (decoded.leases.size() == 1) {
        CAPTRAW_CHECK(encodeFrameLeaseV2(decoded.leases[0]) == expectedLease);
        CAPTRAW_CHECK(isCompactSingleLine(encodeFrameLeaseV2(decoded.leases[0])));
    }

    const json reparsed = json::parse(encoded);
    CAPTRAW_CHECK(reparsed == original);
    CAPTRAW_CHECK(objectKeys(reparsed) ==
                  (std::vector<std::string>{"event", "fullHeight", "fullWidth", "generation",
                                            "jobId", "kind", "leases", "sessionId"}));
    const RenderTerminalV2 again = expectTerminalValid(reparsed);
    CAPTRAW_CHECK(sameTerminal(decoded, again));
    CAPTRAW_CHECK(encodeRenderTerminalV2(again) == encoded);

    // All optional fields present / null-explicit distinction.
    json full = multiTerminalFixture();
    full["curveHistogram"] = nullptr;
    full["trace"] = json::object();
    const RenderTerminalV2 fullDecoded = expectTerminalValid(full);
    CAPTRAW_CHECK(fullDecoded.raw == full);
    CAPTRAW_CHECK(fullDecoded.curveHistogram.has_value());
    CAPTRAW_CHECK(fullDecoded.curveHistogram.has_value() &&
                  !fullDecoded.curveHistogram->has_value());
    CAPTRAW_CHECK(curveSamples(fullDecoded) == nullptr);
    CAPTRAW_CHECK(fullDecoded.trace.has_value() && fullDecoded.trace->empty());
    CAPTRAW_CHECK(fullDecoded.elapsedMs.has_value());
    if (fullDecoded.leases.size() == 4) {
        CAPTRAW_CHECK(fullDecoded.leases[0].histogram.has_value());
        CAPTRAW_CHECK(fullDecoded.leases[0].histogram.has_value() &&
                      fullDecoded.leases[0].histogram->size() == 3);
        if (fullDecoded.leases[0].histogram &&
            fullDecoded.leases[0].histogram->size() == 3) {
            const HistogramV2& histogram = *fullDecoded.leases[0].histogram;
            CAPTRAW_CHECK(histogram[0].size() == 256);
            CAPTRAW_CHECK(histogram[1].size() == 256);
            CAPTRAW_CHECK(histogram[2].size() == 256);
            CAPTRAW_CHECK(histogram[0][0] == 0);
            CAPTRAW_CHECK(histogram[0][1] == 4);
            CAPTRAW_CHECK(histogram[0][2] == 17);
            CAPTRAW_CHECK(histogram[0][3] == 255);
            CAPTRAW_CHECK(histogram[2][255] == 255);
        }
        CAPTRAW_CHECK(fullDecoded.leases[1].maskId.has_value() &&
                      *fullDecoded.leases[1].maskId == "mask-17");
        CAPTRAW_CHECK(fullDecoded.leases[3].outputProfile.has_value() &&
                      *fullDecoded.leases[3].outputProfile ==
                          OutputPreviewColorSpaceV2::AdobeRgb);
    }
    const std::string fullEncoded = encodeRenderTerminalV2(fullDecoded);
    CAPTRAW_CHECK(isCompactSingleLine(fullEncoded));
    CAPTRAW_CHECK(fullEncoded.find("\"curveHistogram\":null") != std::string::npos);
    CAPTRAW_CHECK(fullEncoded.find("\"trace\":{}") != std::string::npos);
    CAPTRAW_CHECK(fullEncoded.find("\"elapsedMs\":42.5") != std::string::npos);
    CAPTRAW_CHECK(fullEncoded.find("\"maskId\":\"mask-17\"") != std::string::npos);
    CAPTRAW_CHECK(fullEncoded.find("\"outputProfile\":\"adobe-rgb\"") != std::string::npos);
    const json fullReparsed = json::parse(fullEncoded);
    CAPTRAW_CHECK(fullReparsed == full);
    const RenderTerminalV2 fullAgain = expectTerminalValid(fullReparsed);
    CAPTRAW_CHECK(sameTerminal(fullDecoded, fullAgain));
    CAPTRAW_CHECK(encodeRenderTerminalV2(fullAgain) == fullEncoded);
}

// ---------------------------------------------------------------------------
// Roles, optional attachment combinations and array order
// ---------------------------------------------------------------------------

void testRolesAndOptionalFields() {
    // Minimal base fit terminal (already checked in detail above).
    CAPTRAW_CHECK(expectTerminalValid(terminalFixture()).leases.size() == 1);

    // Base + every optional attachment, and every subset that contains a base.
    const json all = multiTerminalFixture();
    CAPTRAW_CHECK(expectTerminalValid(all).leases.size() == 4);

    {
        json value = all;
        value["leases"] = json::array({baseFloatLeaseFixture(), maskLeaseFixture()});
        CAPTRAW_CHECK(expectTerminalValid(value).leases.size() == 2);
    }
    {
        json value = all;
        value["leases"] = json::array({baseFloatLeaseFixture(), luminanceLeaseFixture()});
        CAPTRAW_CHECK(expectTerminalValid(value).leases.size() == 2);
    }
    {
        json value = all;
        value["leases"] = json::array({baseFloatLeaseFixture(), linearLeaseFixture()});
        CAPTRAW_CHECK(expectTerminalValid(value).leases.size() == 2);
    }
    {
        // Base is not first; array order is preserved.
        json value = all;
        json reordered = json::array({maskLeaseFixture(), linearLeaseFixture(),
                                      baseFloatLeaseFixture()});
        value["leases"] = reordered;
        const RenderTerminalV2 decoded = expectTerminalValid(value);
        CAPTRAW_CHECK(decoded.leases.size() == 3);
        if (decoded.leases.size() == 3) {
            CAPTRAW_CHECK(decoded.leases[0].role == protocol::LeaseRole::Mask);
            CAPTRAW_CHECK(decoded.leases[1].role == protocol::LeaseRole::Linear);
            CAPTRAW_CHECK(decoded.leases[2].role == protocol::LeaseRole::Base);
            CAPTRAW_CHECK(decoded.leases[0].leaseId == "lease-mask-18");
            CAPTRAW_CHECK(decoded.leases[1].leaseId == "lease-linear-18");
            CAPTRAW_CHECK(decoded.leases[2].leaseId == "lease-18");
        }
        const std::string encoded = encodeRenderTerminalV2(decoded);
        CAPTRAW_CHECK(isCompactSingleLine(encoded));
        const json reparsed = json::parse(encoded);
        CAPTRAW_CHECK(reparsed == value);
        const RenderTerminalV2 again = expectTerminalValid(reparsed);
        CAPTRAW_CHECK(sameTerminal(decoded, again));
        CAPTRAW_CHECK(encodeRenderTerminalV2(again) == encoded);
    }
    {
        // Mask without/with maskId; luminance; linear without outputProfile.
        json maskNoId = maskLeaseFixture();
        maskNoId.erase("maskId");
        json value = all;
        value["leases"] = json::array({baseFloatLeaseFixture(), maskNoId,
                                       luminanceLeaseFixture()});
        const RenderTerminalV2 decoded = expectTerminalValid(value);
        CAPTRAW_CHECK(decoded.leases.size() == 3);
        if (decoded.leases.size() == 3) {
            CAPTRAW_CHECK(decoded.leases[1].role == protocol::LeaseRole::Mask);
            CAPTRAW_CHECK(!decoded.leases[1].maskId.has_value());
            CAPTRAW_CHECK(decoded.leases[2].role == protocol::LeaseRole::Luminance);
        }
        json linearNoProfile = linearLeaseFixture();
        linearNoProfile.erase("outputProfile");
        value["leases"] = json::array({baseFloatLeaseFixture(), linearNoProfile});
        const RenderTerminalV2 decodedLinear = expectTerminalValid(value);
        CAPTRAW_CHECK(decodedLinear.leases.size() == 2);
        if (decodedLinear.leases.size() == 2) {
            CAPTRAW_CHECK(decodedLinear.leases[1].role == protocol::LeaseRole::Linear);
            CAPTRAW_CHECK(!decodedLinear.leases[1].outputProfile.has_value());
            CAPTRAW_CHECK(decodedLinear.leases[1].encoding ==
                          FrameEncodingV2::Rgba16floatLe);
        }
    }
    {
        // histogram is allowed on every role, not only base/linear.
        json value = all;
        json mask = maskLeaseFixture();
        mask["histogram"] = zeroHistogram();
        json luminance = luminanceLeaseFixture();
        luminance["histogram"] = zeroHistogram();
        json linear = linearLeaseFixture();
        linear["histogram"] = zeroHistogram();
        value["leases"] = json::array({baseFloatLeaseFixture(), mask, luminance, linear});
        const RenderTerminalV2 decoded = expectTerminalValid(value);
        CAPTRAW_CHECK(decoded.leases.size() == 4);
        if (decoded.leases.size() == 4) {
            CAPTRAW_CHECK(decoded.leases[0].histogram.has_value());
            CAPTRAW_CHECK(decoded.leases[1].histogram.has_value());
            CAPTRAW_CHECK(decoded.leases[2].histogram.has_value());
            CAPTRAW_CHECK(decoded.leases[3].histogram.has_value());
        }
        const std::string encoded = encodeRenderTerminalV2(decoded);
        CAPTRAW_CHECK(isCompactSingleLine(encoded));
        CAPTRAW_CHECK(json::parse(encoded) == value);
    }
    {
        // Non-blank identifiers keep surrounding whitespace and U+200B content.
        json value = all;
        const std::string spacedSession = " \tsession-7f3a\n ";
        value["sessionId"] = spacedSession;
        value["jobId"] = "  job-9c1e  ";
        json mask = maskLeaseFixture();
        mask["maskId"] = "  mask-17  ";
        json base = baseFloatLeaseFixture();
        base["sessionId"] = spacedSession;
        mask["sessionId"] = spacedSession;
        json luminance = luminanceLeaseFixture();
        luminance["sessionId"] = spacedSession;
        value["leases"] = json::array({base, mask, luminance});
        // leaseId with a real U+200B from a JSON escape, plus ASCII spaces.
        const std::string zeroWidthLease =
            " " + json::parse(R"("\u200B")").get<std::string>() + " ";
        value["leases"][2]["leaseId"] = zeroWidthLease;
        const RenderTerminalV2 decoded = expectTerminalValid(value);
        CAPTRAW_CHECK(decoded.sessionId == spacedSession);
        CAPTRAW_CHECK(decoded.jobId == "  job-9c1e  ");
        CAPTRAW_CHECK(decoded.leases.size() == 3);
        if (decoded.leases.size() == 3) {
            CAPTRAW_CHECK(decoded.leases[0].sessionId == spacedSession);
            CAPTRAW_CHECK(decoded.leases[1].sessionId == spacedSession);
            CAPTRAW_CHECK(decoded.leases[1].maskId.has_value() &&
                          *decoded.leases[1].maskId == "  mask-17  ");
            CAPTRAW_CHECK(decoded.leases[2].sessionId == spacedSession);
            CAPTRAW_CHECK(decoded.leases[2].leaseId == zeroWidthLease);
        }
        const std::string encoded = encodeRenderTerminalV2(decoded);
        CAPTRAW_CHECK(isCompactSingleLine(encoded));
        const RenderTerminalV2 again = expectTerminalValid(json::parse(encoded));
        CAPTRAW_CHECK(sameTerminal(decoded, again));
        CAPTRAW_CHECK(again.leases.size() == 3 &&
                      again.leases[2].leaseId == zeroWidthLease);
    }
}

// ---------------------------------------------------------------------------
// Enum validation (encoding, colorSpace, kind, role, outputProfile)
// ---------------------------------------------------------------------------

void testEnumsAndCompatibility() {
    // rgba8 accepts only srgb among the four frame color spaces.
    {
        json value = leaseFixture();
        CAPTRAW_CHECK(expectLeaseValid(value).colorSpace == FrameColorSpaceV2::Srgb);
        value["colorSpace"] = "display-p3";
        expectLeaseInvalid(value, "frame.lease.colorSpace");
        value["colorSpace"] = "display-p3-linear";
        expectLeaseInvalid(value, "frame.lease.colorSpace");
        value["colorSpace"] = "rec709-linear";
        expectLeaseInvalid(value, "frame.lease.colorSpace");
    }
    // rgba8 + display-p3 error names both encodings; rowBytes would also
    // mismatch (2560 == 640*4), so this is purely the compatibility rule.
    {
        json value = leaseFixture();
        value["colorSpace"] = "display-p3";
        const auto result = decodeFrameLeaseV2(value);
        const auto* error = std::get_if<CodecError>(&result);
        CAPTRAW_CHECK(error != nullptr);
        if (error != nullptr) {
            CAPTRAW_CHECK(error->message.find("rgba8 does not accept display-p3") !=
                          std::string::npos);
        }
    }
    // rgba16float-le accepts display-p3 / display-p3-linear / rec709-linear.
    for (const char* colorSpace : {"display-p3", "display-p3-linear", "rec709-linear"}) {
        json value = baseFloatLeaseFixture();
        value["colorSpace"] = colorSpace;
        const FrameLeaseV2 decoded = expectLeaseValid(value);
        CAPTRAW_CHECK(toWire(decoded.colorSpace) == colorSpace);
    }
    {
        json value = baseFloatLeaseFixture();
        value["colorSpace"] = "srgb";
        const auto result = decodeFrameLeaseV2(value);
        const auto* error = std::get_if<CodecError>(&result);
        CAPTRAW_CHECK(error != nullptr);
        if (error != nullptr) {
            CAPTRAW_CHECK(error->message.rfind("frame.lease.colorSpace:", 0) == 0);
            CAPTRAW_CHECK(error->message.find("rgba16float-le does not accept srgb") !=
                          std::string::npos);
        }
    }
    for (const json& encoding : {json("png"), json("rgb24"), json("rgba16float-be"),
                                 json("RGBA8"), json(""), json("rgba8 "),
                                 json("rgba16FLOAT-le"), json(nullptr), json(7),
                                 json(true), json::array(), json::object()}) {
        json value = leaseFixture();
        value["encoding"] = encoding;
        expectLeaseInvalid(value, "frame.lease.encoding");
    }
    for (const json& colorSpace : {json("rec2020"), json("adobe-rgb"), json("linear"),
                                   json("SRGB"), json("Display-P3"), json(""),
                                   json("srgb "), json(nullptr), json(7), json(true),
                                   json::array(), json::object()}) {
        json value = leaseFixture();
        value["colorSpace"] = colorSpace;
        expectLeaseInvalid(value, "frame.lease.colorSpace");
    }

    // kind fit | detail (case-sensitive).
    for (const json& kind : {json("before"), json("thumbnail"), json("FIT"),
                             json("Detail"), json(""), json("fit "), json(nullptr),
                             json(7), json(true), json::array(), json::object()}) {
        json leaseValue = leaseFixture();
        leaseValue["kind"] = kind;
        expectLeaseInvalid(leaseValue, "frame.lease.kind");
        json terminalValue = terminalFixture();
        terminalValue["kind"] = kind;
        expectTerminalInvalid(terminalValue, "render.terminal.kind");
    }

    // role base | mask | luminance | linear (case-sensitive).
    for (const json& role : {json("frame"), json("attachment"), json("Base"),
                             json("MASK"), json("base "), json(""), json(nullptr),
                             json(7), json(true), json::array(), json::object()}) {
        json value = leaseFixture();
        value["role"] = role;
        expectLeaseInvalid(value, "frame.lease.role");
    }

    // outputProfile: all five values accepted on role=linear.
    for (const auto& [wire, expected] :
         std::vector<std::pair<const char*, OutputPreviewColorSpaceV2>>{
             {"srgb", OutputPreviewColorSpaceV2::Srgb},
             {"adobe-rgb", OutputPreviewColorSpaceV2::AdobeRgb},
             {"prophoto-rgb", OutputPreviewColorSpaceV2::ProphotoRgb},
             {"display-p3", OutputPreviewColorSpaceV2::DisplayP3},
             {"rec2020", OutputPreviewColorSpaceV2::Rec2020}}) {
        json value = linearLeaseFixture();
        value["outputProfile"] = wire;
        const FrameLeaseV2 decoded = expectLeaseValid(value);
        CAPTRAW_CHECK(decoded.outputProfile.has_value() && *decoded.outputProfile == expected);
        CAPTRAW_CHECK(toWire(*decoded.outputProfile) == wire);
        const std::string encoded = encodeFrameLeaseV2(decoded);
        CAPTRAW_CHECK(isCompactSingleLine(encoded));
        CAPTRAW_CHECK(json::parse(encoded) == value);
        const FrameLeaseV2 again = expectLeaseValid(json::parse(encoded));
        CAPTRAW_CHECK(sameLease(decoded, again));
    }
    for (const json& profile : {json("linear"), json("rec709-linear"), json("ADOBE-RGB"),
                                json(""), json("adobe-rgb "), json("display-p3-linear"),
                                json(nullptr), json(5), json(true), json::array(),
                                json::object()}) {
        json value = linearLeaseFixture();
        value["outputProfile"] = profile;
        expectLeaseInvalid(value, "frame.lease.outputProfile");
    }
}

// ---------------------------------------------------------------------------
// FrameLeaseV2: shapes, unknown keys, required fields, identifiers, numbers
// ---------------------------------------------------------------------------

void testLeaseShapeAndRequiredFields() {
    for (const json& value : {json(nullptr), json::array(), json("lease"), json(7),
                              json(true), json(1.5)}) {
        expectLeaseInvalid(value, "frame.lease");
    }

    // Unknown keys: pixel payload and unreviewed fields are rejected with the
    // exact child path.
    for (const char* extra : {"pixels", "pixelData", "data", "bytes", "buffer", "base64",
                              "imageUrl", "url", "extra", "lease", "maskid", "OutputProfile",
                              "colourSpace"}) {
        json value = leaseFixture();
        value[extra] = json::array({0, 0, 0, 255});
        expectLeaseInvalid(value, std::string("frame.lease.") + extra);
    }
    {
        json value = leaseFixture();
        value["pixels"] = "AAAA";
        expectLeaseInvalid(value, "frame.lease.pixels");
    }
    {
        // Unknown key is reported before missing required fields.
        json value = leaseFixture();
        value.erase("leaseId");
        value["extra"] = true;
        expectLeaseInvalid(value, "frame.lease.extra");
    }

    // Missing required fields, one at a time.
    for (const char* key : {"leaseId", "sessionId", "generation", "kind", "role", "x", "y",
                            "width", "height", "rowBytes", "encoding", "colorSpace"}) {
        json value = leaseFixture();
        value.erase(key);
        expectLeaseInvalid(value, std::string("frame.lease.") + key);
    }
    // Explicit null for every required field is rejected (null is not omitted).
    for (const char* key : {"leaseId", "sessionId", "generation", "kind", "role", "x", "y",
                            "width", "height", "rowBytes", "encoding", "colorSpace"}) {
        json value = leaseFixture();
        value[key] = nullptr;
        expectLeaseInvalid(value, std::string("frame.lease.") + key);
    }
    // Wrong JSON type for every required field.
    for (const char* key : {"leaseId", "sessionId", "generation", "kind", "role", "x", "y",
                            "width", "height", "rowBytes", "encoding", "colorSpace"}) {
        json value = leaseFixture();
        value[key] = json::array({1});
        expectLeaseInvalid(value, std::string("frame.lease.") + key);
    }

    // Validation order follows TS: leaseId before sessionId before generation
    // before kind before role before x/y/width/height before encoding.
    {
        json value = leaseFixture();
        value["leaseId"] = "";
        value["sessionId"] = 7;
        expectLeaseInvalid(value, "frame.lease.leaseId");
        value = leaseFixture();
        value["sessionId"] = "";
        value["generation"] = 0;
        expectLeaseInvalid(value, "frame.lease.sessionId");
        value = leaseFixture();
        value["generation"] = 0;
        value["kind"] = "nope";
        expectLeaseInvalid(value, "frame.lease.generation");
        value = leaseFixture();
        value["kind"] = "nope";
        value["role"] = "nope";
        expectLeaseInvalid(value, "frame.lease.kind");
        value = leaseFixture();
        value["role"] = "nope";
        value["x"] = -1;
        expectLeaseInvalid(value, "frame.lease.role");
        value = leaseFixture();
        value["x"] = -1;
        value["y"] = -1;
        expectLeaseInvalid(value, "frame.lease.x");
        value = leaseFixture();
        value["y"] = -1;
        value["width"] = 0;
        expectLeaseInvalid(value, "frame.lease.y");
        value = leaseFixture();
        value["width"] = 0;
        value["height"] = 0;
        expectLeaseInvalid(value, "frame.lease.width");
        value = leaseFixture();
        value["height"] = 0;
        value["encoding"] = "png";
        expectLeaseInvalid(value, "frame.lease.height");
        value = leaseFixture();
        value["encoding"] = "png";
        value["colorSpace"] = "nope";
        expectLeaseInvalid(value, "frame.lease.encoding");
    }
}

void testLeaseIdentifiersAndNumbers() {
    const std::vector<json> blanks = blankStrings();
    for (const json& blank : blanks) {
        json value = leaseFixture();
        value["leaseId"] = blank;
        expectLeaseInvalid(value, "frame.lease.leaseId");
        value = leaseFixture();
        value["sessionId"] = blank;
        expectLeaseInvalid(value, "frame.lease.sessionId");
    }
    for (const json& wrong : {json(7), json(true), json(nullptr), json::array(),
                              json::object(), json(1.5)}) {
        json value = leaseFixture();
        value["leaseId"] = wrong;
        expectLeaseInvalid(value, "frame.lease.leaseId");
        value = leaseFixture();
        value["sessionId"] = wrong;
        expectLeaseInvalid(value, "frame.lease.sessionId");
    }
    {
        json value = leaseFixture();
        value["leaseId"] = "  lease-17  ";
        value["sessionId"] = " \tsession-scan-1\n ";
        const FrameLeaseV2 decoded = expectLeaseValid(value);
        CAPTRAW_CHECK(decoded.leaseId == "  lease-17  ");
        CAPTRAW_CHECK(decoded.sessionId == " \tsession-scan-1\n ");
    }
    {
        // U+200B is NOT JS whitespace: it has trimmed content and is preserved.
        const std::string zeroWidth = json::parse(R"("\u200B")").get<std::string>();
        json value = leaseFixture();
        value["leaseId"] = zeroWidth;
        value["sessionId"] = zeroWidth;
        const FrameLeaseV2 decoded = expectLeaseValid(value);
        CAPTRAW_CHECK(decoded.leaseId == zeroWidth);
        CAPTRAW_CHECK(decoded.sessionId == zeroWidth);
        const std::string encoded = encodeFrameLeaseV2(decoded);
        CAPTRAW_CHECK(isCompactSingleLine(encoded));
        const FrameLeaseV2 again = expectLeaseValid(json::parse(encoded));
        CAPTRAW_CHECK(again.leaseId == zeroWidth && again.sessionId == zeroWidth);
    }

    // generation: positive safe integer, JS Number.isSafeInteger semantics.
    const std::vector<json> badGenerations = {
        json(0), json(-1), json(-0.0), json(1.5), nanValue(), infinityValue(),
        negInfinityValue(), json(kTwo53), json(1e16), json("7"), json(nullptr),
        json(true), json(false), json::array(), json::object(),
        json(std::numeric_limits<std::uint64_t>::max()),
        json(std::numeric_limits<std::int64_t>::min()),
        json(std::numeric_limits<std::int64_t>::max())};
    for (const json& bad : badGenerations) {
        json value = leaseFixture();
        value["generation"] = bad;
        expectLeaseInvalid(value, "frame.lease.generation");
    }
    for (const json& good : {json(1), json(7), json(kMax), json(7.0), json(1e3),
                             json::parse("7.0"), json::parse("1e3"),
                             json::parse("9007199254740991")}) {
        json value = leaseFixture();
        value["generation"] = good;
        const FrameLeaseV2 decoded = expectLeaseValid(value);
        CAPTRAW_CHECK(decoded.generation == (good.is_number_float()
                                                 ? static_cast<std::int64_t>(good.get<double>())
                                                 : good.get<std::int64_t>()));
    }
    {
        json value = leaseFixture();
        value["generation"] = kMax;
        value["x"] = kMax;
        value["y"] = kMax;
        const FrameLeaseV2 decoded = expectLeaseValid(value);
        CAPTRAW_CHECK(decoded.generation == kMax);
        CAPTRAW_CHECK(decoded.x == kMax);
        CAPTRAW_CHECK(decoded.y == kMax);
    }

    // x/y: non-negative safe integers.
    const std::vector<json> badCoordinates = {
        json(-1), json(-0.5), json(0.5), json(1.5), nanValue(),
        infinityValue(), negInfinityValue(), json(kTwo53), json(1e16), json("0"),
        json(nullptr), json(true), json(false), json::array(), json::object(),
        json(std::numeric_limits<std::uint64_t>::max()),
        json(std::numeric_limits<std::int64_t>::min())};
    for (const json& bad : badCoordinates) {
        json value = leaseFixture();
        value["x"] = bad;
        expectLeaseInvalid(value, "frame.lease.x");
        value = leaseFixture();
        value["y"] = bad;
        expectLeaseInvalid(value, "frame.lease.y");
    }
    for (const json& good : {json(0), json(-0.0), json(0.0), json(1e3), json(kMax)}) {
        json value = leaseFixture();
        value["x"] = good;
        value["y"] = good;
        const FrameLeaseV2 decoded = expectLeaseValid(value);
        CAPTRAW_CHECK(static_cast<double>(decoded.x) == good.get<double>());
        CAPTRAW_CHECK(static_cast<double>(decoded.y) == good.get<double>());
    }

    // width/height: positive safe integers.
    const std::vector<json> badSizes = {
        json(0), json(-1), json(-0.0), json(0.5), json(1.5), nanValue(),
        infinityValue(), negInfinityValue(), json(kTwo53), json(1e16), json("640"),
        json(nullptr), json(true), json(false), json::array(), json::object(),
        json(std::numeric_limits<std::uint64_t>::max()),
        json(std::numeric_limits<std::int64_t>::min())};
    for (const json& bad : badSizes) {
        json value = leaseFixture();
        value["width"] = bad;
        expectLeaseInvalid(value, "frame.lease.width");
        value = leaseFixture();
        value["height"] = bad;
        expectLeaseInvalid(value, "frame.lease.height");
    }
    for (const json& good : {json(640.0), json(640), json::parse("1e3")}) {
        json value = leaseFixture();
        const std::int64_t expected =
            static_cast<std::int64_t>(good.get<double>());
        value["width"] = good;
        value["height"] = good;
        value["rowBytes"] = expected * 4;
        const FrameLeaseV2 decoded = expectLeaseValid(value);
        CAPTRAW_CHECK(decoded.width == expected);
        CAPTRAW_CHECK(decoded.height == expected);
        CAPTRAW_CHECK(decoded.rowBytes == expected * 4);
    }

    // rowBytes: positive safe integer, tightly packed.
    for (const json& bad : {json(0), json(-2560), json(-1), json(2559), json(2561),
                            json(5120), json(2560.5), nanValue(), infinityValue(),
                            negInfinityValue(), json(kTwo53), json(1e16), json("2560"),
                            json(nullptr), json(true), json::array(), json::object()}) {
        json value = leaseFixture();
        value["rowBytes"] = bad;
        expectLeaseInvalid(value, "frame.lease.rowBytes");
    }
    for (const json& bad : {json(257 * 8 - 8), json(257 * 8 - 4), json(257 * 8 + 1),
                            json(257 * 8 + 4), json(257 * 8 * 2), json(0), json(-2056)}) {
        json value = baseFloatLeaseFixture();
        value["rowBytes"] = bad;
        const auto result = decodeFrameLeaseV2(value);
        const auto* error = std::get_if<CodecError>(&result);
        CAPTRAW_CHECK(error != nullptr);
        if (error != nullptr) {
            CAPTRAW_CHECK(error->message.rfind("frame.lease.rowBytes:", 0) == 0);
        }
    }
    {
        json value = baseFloatLeaseFixture();
        value["rowBytes"] = 257 * 8 - 8;
        const auto result = decodeFrameLeaseV2(value);
        const auto* error = std::get_if<CodecError>(&result);
        CAPTRAW_CHECK(error != nullptr);
        if (error != nullptr) {
            CAPTRAW_CHECK(error->message.find("expected 2056") != std::string::npos);
        }
    }
    {
        // Integral float rowBytes is accepted (JS Number semantics).
        json value = leaseFixture();
        value["rowBytes"] = 2560.0;
        const FrameLeaseV2 decoded = expectLeaseValid(value);
        CAPTRAW_CHECK(decoded.rowBytes == 2560);
    }
}

// ---------------------------------------------------------------------------
// FrameLeaseV2: safe-integer overflow for width*bytesPerPixel and
// rowBytes*height
// ---------------------------------------------------------------------------

void testLeaseGeometryOverflow() {
    {
        // width 2^51 * 4 = 2^53: width * bytesPerPixel is not a safe integer.
        // rowBytes 2^52 is itself a valid positive safe integer, so the width
        // check is the one that fires.
        json value = leaseFixture();
        value["width"] = 2251799813685248LL;   // 2^51
        value["rowBytes"] = 4503599627370496LL; // 2^52
        expectLeaseInvalid(value, "frame.lease.width");
    }
    {
        // rgba16float-le: width 2^50 * 8 = 2^53; rowBytes (2^53 - 8) is safe.
        json value = baseFloatLeaseFixture();
        value["width"] = 1125899906842624LL;       // 2^50
        value["rowBytes"] = 9007199254740984LL;    // 2^53 - 8 = 2^50 * 8
        expectLeaseInvalid(value, "frame.lease.width");
    }
    {
        // Largest width whose rgba16float-le rowBytes is still safe.
        json value = baseFloatLeaseFixture();
        value["width"] = 1125899906842623LL;       // 2^50 - 1
        value["rowBytes"] = 9007199254740984LL;    // (2^50 - 1) * 8
        value["height"] = 1;
        const FrameLeaseV2 decoded = expectLeaseValid(value);
        CAPTRAW_CHECK(decoded.width == 1125899906842623LL);
        CAPTRAW_CHECK(decoded.rowBytes == 9007199254740984LL);
    }
    {
        // rowBytes * height = 2^28 * 2^26 = 2^54 is not a safe integer.
        json value = leaseFixture();
        value["width"] = 67108864LL;   // 2^26
        value["height"] = 67108864LL;  // 2^26
        value["rowBytes"] = 268435456LL; // 2^28 = width * 4
        expectLeaseInvalid(value, "frame.lease.height");
    }
    {
        // Largest tight rgba8 rowBytes that is a safe integer: 2^53 - 4.
        json value = leaseFixture();
        value["width"] = 2251799813685247LL;       // 2^51 - 1
        value["height"] = 1;
        value["rowBytes"] = 9007199254740988LL;    // 2^53 - 4
        const FrameLeaseV2 decoded = expectLeaseValid(value);
        CAPTRAW_CHECK(decoded.rowBytes == 9007199254740988LL);
        CAPTRAW_CHECK(decoded.height == 1);
    }
    {
        // One more row pushes rowBytes * height past 2^53 - 1.
        json value = leaseFixture();
        value["width"] = 2251799813685247LL;
        value["height"] = 2;
        value["rowBytes"] = 9007199254740988LL;
        expectLeaseInvalid(value, "frame.lease.height");
    }
    {
        // height itself is a safe integer (MAX_SAFE) but rowBytes * height is not.
        json value = leaseFixture();
        value["height"] = kMax;
        value["rowBytes"] = 2560;
        expectLeaseInvalid(value, "frame.lease.height");
    }
    {
        // Overflowing height check happens after the tight rowBytes check.
        json value = leaseFixture();
        value["width"] = 2251799813685247LL;
        value["height"] = 2;
        value["rowBytes"] = 9007199254740988LL - 4;
        expectLeaseInvalid(value, "frame.lease.rowBytes");
    }
}

// ---------------------------------------------------------------------------
// FrameLeaseV2: role-specific maskId/outputProfile and histogram
// ---------------------------------------------------------------------------

void testLeaseRoleSpecificFields() {
    for (const protocol::LeaseRole role :
         {protocol::LeaseRole::Base, protocol::LeaseRole::Luminance,
          protocol::LeaseRole::Linear}) {
        json value = leaseFixture();
        value["role"] = toWire(role);
        if (role == protocol::LeaseRole::Luminance) {
            value["leaseId"] = "lease-luminance-1";
        } else if (role == protocol::LeaseRole::Linear) {
            value["leaseId"] = "lease-linear-1";
            value["width"] = 640;
            value["height"] = 360;
            value["rowBytes"] = 640 * 8;
            value["encoding"] = "rgba16float-le";
            value["colorSpace"] = "display-p3";
        }
        json withMaskId = value;
        withMaskId["maskId"] = "mask-17";
        expectLeaseInvalid(withMaskId, "frame.lease.maskId");
        const auto result = decodeFrameLeaseV2(withMaskId);
        const auto* error = std::get_if<CodecError>(&result);
        CAPTRAW_CHECK(error != nullptr);
        if (error != nullptr) {
            CAPTRAW_CHECK(error->message.find("only allowed on a role=mask lease") !=
                          std::string::npos);
        }
        // Role check precedes the non-empty check for maskId.
        withMaskId["maskId"] = "";
        expectLeaseInvalid(withMaskId, "frame.lease.maskId");
        withMaskId["maskId"] = nullptr;
        expectLeaseInvalid(withMaskId, "frame.lease.maskId");

        if (role != protocol::LeaseRole::Linear) {
            json withProfile = value;
            withProfile["outputProfile"] = "adobe-rgb";
            expectLeaseInvalid(withProfile, "frame.lease.outputProfile");
            const auto profileResult = decodeFrameLeaseV2(withProfile);
            const auto* profileError = std::get_if<CodecError>(&profileResult);
            CAPTRAW_CHECK(profileError != nullptr);
            if (profileError != nullptr) {
                CAPTRAW_CHECK(profileError->message.find(
                                  "only allowed on a role=linear lease") != std::string::npos);
            }
            withProfile["outputProfile"] = nullptr;
            expectLeaseInvalid(withProfile, "frame.lease.outputProfile");
        }
    }
    // Empty/blank/null/non-string maskId on a mask lease.
    for (const json& blank : {json(""), json("  "), json("\t\n"), json(nullptr),
                              json(7), json(true), json(false), json::array(),
                              json::object()}) {
        json value = maskLeaseFixture();
        value["maskId"] = blank;
        expectLeaseInvalid(value, "frame.lease.maskId");
    }
    for (const json& blank : blankStrings()) {
        json value = maskLeaseFixture();
        value["maskId"] = blank;
        expectLeaseInvalid(value, "frame.lease.maskId");
    }
    {
        const std::string zeroWidth = json::parse(R"("\u200B")").get<std::string>();
        json value = maskLeaseFixture();
        value["maskId"] = zeroWidth;
        value["role"] = "mask";
        const FrameLeaseV2 decoded = expectLeaseValid(value);
        CAPTRAW_CHECK(decoded.maskId.has_value() && *decoded.maskId == zeroWidth);
        value["maskId"] = "  mask-17  ";
        const FrameLeaseV2 spaced = expectLeaseValid(value);
        CAPTRAW_CHECK(spaced.maskId.has_value() && *spaced.maskId == "  mask-17  ");
    }
    // Histogram is checked after role-specific fields.
    {
        json value = leaseFixture();
        value["maskId"] = "";
        value["histogram"] = json("bad");
        expectLeaseInvalid(value, "frame.lease.maskId");
        value = linearLeaseFixture();
        value["outputProfile"] = "bad";
        value["histogram"] = json("bad");
        expectLeaseInvalid(value, "frame.lease.outputProfile");
        value = leaseFixture();
        value["histogram"] = json("bad");
        expectLeaseInvalid(value, "frame.lease.histogram");
    }
}

void testHistogramValidation() {
    // Valid histograms: zeros, cyclic pattern, maximum safe counts.
    {
        json value = leaseFixture();
        value["histogram"] = zeroHistogram();
        const FrameLeaseV2 decoded = expectLeaseValid(value);
        CAPTRAW_CHECK(decoded.histogram.has_value());
        if (decoded.histogram) {
            CAPTRAW_CHECK(decoded.histogram->size() == 3);
            for (const auto& channel : *decoded.histogram) {
                CAPTRAW_CHECK(channel.size() == 256);
                for (const std::int64_t count : channel) CAPTRAW_CHECK(count == 0);
            }
        }
        CAPTRAW_CHECK(isCompactSingleLine(encodeFrameLeaseV2(decoded)));
    }
    {
        json value = baseFloatLeaseFixture();
        const FrameLeaseV2 decoded = expectLeaseValid(value);
        CAPTRAW_CHECK(decoded.histogram.has_value() && decoded.histogram->size() == 3);
        if (decoded.histogram && decoded.histogram->size() == 3) {
            const HistogramV2& h = *decoded.histogram;
            CAPTRAW_CHECK(h[0][0] == 0 && h[0][1] == 4 && h[0][2] == 17 && h[0][3] == 255);
            CAPTRAW_CHECK(h[0][4] == 0 && h[0][255] == 255);
            CAPTRAW_CHECK(h[2][255] == 255);
        }
        const std::string encoded = encodeFrameLeaseV2(decoded);
        CAPTRAW_CHECK(isCompactSingleLine(encoded));
        const json reparsed = json::parse(encoded);
        CAPTRAW_CHECK(reparsed == value);
        const FrameLeaseV2 again = expectLeaseValid(reparsed);
        CAPTRAW_CHECK(sameLease(decoded, again));
        CAPTRAW_CHECK(encodeFrameLeaseV2(again) == encoded);
    }
    {
        json value = leaseFixture();
        json histogram = zeroHistogram();
        histogram[0][0] = 0;
        histogram[0][255] = kMax;
        histogram[1][128] = 42;
        histogram[2][0] = kMax;
        histogram[2][255] = -0.0; // -0 is a non-negative safe integer in JS
        value["histogram"] = histogram;
        const FrameLeaseV2 decoded = expectLeaseValid(value);
        CAPTRAW_CHECK(decoded.histogram.has_value());
        if (decoded.histogram && decoded.histogram->size() == 3) {
            const HistogramV2& h = *decoded.histogram;
            CAPTRAW_CHECK(h[0][255] == kMax);
            CAPTRAW_CHECK(h[1][128] == 42);
            CAPTRAW_CHECK(h[2][0] == kMax);
            CAPTRAW_CHECK(h[2][255] == 0);
        }
    }
    // Outer shape: non-array, wrong channel count.
    for (const json& bad : {json(nullptr), json("histogram"), json(7), json(true),
                            json(false), json::object(), json::array(),
                            json::array({zeroChannel(), zeroChannel()}),
                            json::array({zeroChannel(), zeroChannel(), zeroChannel(),
                                         zeroChannel()})}) {
        json value = leaseFixture();
        value["histogram"] = bad;
        expectLeaseInvalid(value, "frame.lease.histogram");
    }
    // Channel shape: non-array, 255 bins, 257 bins, empty, null.
    const std::vector<json> badChannels = {
        zeroChannelOfLength(255), zeroChannelOfLength(257), zeroChannelOfLength(0),
        json(nullptr), json("bins"), json(7), json(true), json::object(), json::array()};
    for (const json& badChannel : badChannels) {
        for (const std::size_t channel : {std::size_t{0}, std::size_t{1},
                                          std::size_t{2}}) {
            json histogram = zeroHistogram();
            histogram[channel] = badChannel;
            json value = leaseFixture();
            value["histogram"] = histogram;
            expectLeaseInvalid(value, "frame.lease.histogram[" +
                                          std::to_string(channel) + "]");
        }
    }
    // Count validation: every invalid member of the third channel's last bin.
    for (const json& bad : {json(-1), json(0.5), json(1.5), json(-0.5), nanValue(),
                            infinityValue(), negInfinityValue(), json(kTwo53),
                            json(1e16), json("3"), json(nullptr), json(true),
                            json(false), json::array(), json::object(),
                            json(std::numeric_limits<std::uint64_t>::max()),
                            json(std::numeric_limits<std::int64_t>::min())}) {
        json histogram = zeroHistogram();
        histogram[2][255] = bad;
        json value = leaseFixture();
        value["histogram"] = histogram;
        expectLeaseInvalid(value, "frame.lease.histogram[2][255]");
    }
    {
        // Paths for other channel/bin positions.
        json histogram = zeroHistogram();
        histogram[0][17] = -1;
        json value = leaseFixture();
        value["histogram"] = histogram;
        expectLeaseInvalid(value, "frame.lease.histogram[0][17]");
        histogram = zeroHistogram();
        histogram[1][0] = "x";
        value["histogram"] = histogram;
        expectLeaseInvalid(value, "frame.lease.histogram[1][0]");
        histogram = zeroHistogram();
        histogram[2][200] = nullptr;
        value["histogram"] = histogram;
        expectLeaseInvalid(value, "frame.lease.histogram[2][200]");
    }
    {
        // Safe-integer float / integral values are accepted as histogram counts.
        json histogram = zeroHistogram();
        histogram[1][3] = json(5.0);
        histogram[1][4] = json::parse("1e3");
        json value = leaseFixture();
        value["histogram"] = histogram;
        const FrameLeaseV2 decoded = expectLeaseValid(value);
        CAPTRAW_CHECK(decoded.histogram.has_value() && decoded.histogram->size() == 3);
        if (decoded.histogram && decoded.histogram->size() == 3) {
            CAPTRAW_CHECK((*decoded.histogram)[1][3] == 5);
            CAPTRAW_CHECK((*decoded.histogram)[1][4] == 1000);
        }
    }
}

// ---------------------------------------------------------------------------
// render.terminal: shape, unknown keys, required fields, identifiers, numbers
// ---------------------------------------------------------------------------

void testTerminalShapeAndRequiredFields() {
    for (const json& value : {json(nullptr), json::array(), json("render.terminal"),
                              json(7), json(true), json(1.5)}) {
        expectTerminalInvalid(value, "render.terminal");
    }
    // event must be exactly the string "render.terminal".
    {
        json missing = terminalFixture();
        missing.erase("event");
        expectTerminalInvalid(missing, "render.terminal.event");
        for (const json& bad : {json(nullptr), json(7), json(true), json(false),
                                json(""), json("render.frame"), json("render.error"),
                                json("render.superseded"), json("preview"),
                                json("Render.Terminal"), json("render.terminal "),
                                json("render.terminal\n"), json::array(),
                                json::object()}) {
            json value = terminalFixture();
            value["event"] = bad;
            expectTerminalInvalid(value, "render.terminal.event");
        }
        // Event is checked before unknown keys.
        json value = terminalFixture();
        value["event"] = "render.error";
        value["extra"] = true;
        expectTerminalInvalid(value, "render.terminal.event");
    }
    // Unknown top-level keys (including singular `lease`, pixel payload and
    // abandoned v1/revision fields).
    for (const char* extra : {"lease", "leases2", "extra", "pixels", "pixelData", "data",
                              "bytes", "buffer", "base64", "url", "revision", "curve",
                              "curveHistogram2", "error", "event2", "Lease"}) {
        json value = terminalFixture();
        value[extra] = json::array({0, 0, 0, 255});
        expectTerminalInvalid(value, std::string("render.terminal.") + extra);
    }
    {
        json value = terminalFixture();
        value["extra"] = true;
        expectTerminalInvalid(value, "render.terminal.extra");
    }
    {
        // Unknown key is reported before any missing required field.
        json value = json::object();
        value["event"] = "render.terminal";
        value["bogus"] = 1;
        expectTerminalInvalid(value, "render.terminal.bogus");
    }
    // Missing / null / wrong-type required fields, one at a time.
    for (const char* key : {"sessionId", "generation", "jobId", "kind", "fullWidth",
                            "fullHeight", "leases"}) {
        json value = terminalFixture();
        value.erase(key);
        expectTerminalInvalid(value, std::string("render.terminal.") + key);
        value = terminalFixture();
        value[key] = nullptr;
        expectTerminalInvalid(value, std::string("render.terminal.") + key);
        if (std::string(key) != "leases") {
            value = terminalFixture();
            value[key] = json::array({1});
            expectTerminalInvalid(value, std::string("render.terminal.") + key);
        }
    }
    // A non-empty array with non-object elements fails at the indexed lease
    // path, while other wrong `leases` types fail at the field itself.
    for (const json& bad : {json("leases"), json(7), json(true), json(false),
                            json::object()}) {
        json value = terminalFixture();
        value["leases"] = bad;
        expectTerminalInvalid(value, "render.terminal.leases");
    }
    // Validation order: unknown keys -> sessionId -> generation -> jobId ->
    // kind -> fullWidth -> fullHeight -> leases -> elapsedMs -> curveHistogram
    // -> trace.
    {
        json value = terminalFixture();
        value["sessionId"] = "";
        value["generation"] = 0;
        expectTerminalInvalid(value, "render.terminal.sessionId");
        value = terminalFixture();
        value["generation"] = 0;
        value["jobId"] = "";
        expectTerminalInvalid(value, "render.terminal.generation");
        value = terminalFixture();
        value["jobId"] = "";
        value["kind"] = "nope";
        expectTerminalInvalid(value, "render.terminal.jobId");
        value = terminalFixture();
        value["kind"] = "nope";
        value["fullWidth"] = 0;
        expectTerminalInvalid(value, "render.terminal.kind");
        value = terminalFixture();
        value["fullWidth"] = 0;
        value["fullHeight"] = 0;
        expectTerminalInvalid(value, "render.terminal.fullWidth");
        value = terminalFixture();
        value["fullHeight"] = 0;
        value["leases"] = json::array();
        expectTerminalInvalid(value, "render.terminal.fullHeight");
        value = terminalFixture();
        value["leases"] = json::array();
        value["elapsedMs"] = -1;
        expectTerminalInvalid(value, "render.terminal.leases");
        value = terminalFixture();
        value["elapsedMs"] = -1;
        value["curveHistogram"] = "bad";
        expectTerminalInvalid(value, "render.terminal.elapsedMs");
        value = terminalFixture();
        value["curveHistogram"] = "bad";
        value["trace"] = json::array();
        expectTerminalInvalid(value, "render.terminal.curveHistogram");
    }
}

void testTerminalIdentifiersAndNumbers() {
    const std::vector<json> blanks = blankStrings();
    for (const json& blank : blanks) {
        json value = terminalFixture();
        value["sessionId"] = blank;
        expectTerminalInvalid(value, "render.terminal.sessionId");
        value = terminalFixture();
        value["jobId"] = blank;
        expectTerminalInvalid(value, "render.terminal.jobId");
    }
    for (const json& wrong : {json(7), json(true), json(nullptr), json::array(),
                              json::object(), json(1.5)}) {
        json value = terminalFixture();
        value["sessionId"] = wrong;
        expectTerminalInvalid(value, "render.terminal.sessionId");
        value = terminalFixture();
        value["jobId"] = wrong;
        expectTerminalInvalid(value, "render.terminal.jobId");
    }

    const std::vector<json> badGenerations = {
        json(0), json(-1), json(-0.0), json(1.5), nanValue(), infinityValue(),
        negInfinityValue(), json(kTwo53), json(1e16), json("7"), json(nullptr),
        json(true), json(false), json::array(), json::object(),
        json(std::numeric_limits<std::uint64_t>::max()),
        json(std::numeric_limits<std::int64_t>::min()),
        json(std::numeric_limits<std::int64_t>::max())};
    for (const json& bad : badGenerations) {
        json value = terminalFixture();
        value["generation"] = bad;
        expectTerminalInvalid(value, "render.terminal.generation");
    }
    for (const char* kind : {"before", "region", "thumbnail", "FIT", "Detail", "",
                             "fit ", "detail\n"}) {
        json value = terminalFixture();
        value["kind"] = kind;
        expectTerminalInvalid(value, "render.terminal.kind");
    }
    const std::vector<json> badDims = {
        json(0), json(-1), json(-0.0), json(0.5), json(1.5), nanValue(),
        infinityValue(), negInfinityValue(), json(kTwo53), json(1e16), json("8256"),
        json(nullptr), json(true), json(false), json::array(), json::object(),
        json(std::numeric_limits<std::uint64_t>::max()),
        json(std::numeric_limits<std::int64_t>::min())};
    for (const json& bad : badDims) {
        json value = terminalFixture();
        value["fullWidth"] = bad;
        expectTerminalInvalid(value, "render.terminal.fullWidth");
        value = terminalFixture();
        value["fullHeight"] = bad;
        expectTerminalInvalid(value, "render.terminal.fullHeight");
    }
    // Valid boundaries: 1, MAX_SAFE and integral floats.
    for (const json& good : {json(1), json(kMax), json(8256.0), json::parse("1e3")}) {
        json value = terminalFixture();
        const std::int64_t expected =
            static_cast<std::int64_t>(good.get<double>());
        value["fullWidth"] = good;
        value["fullHeight"] = good;
        const RenderTerminalV2 decoded = expectTerminalValid(value);
        CAPTRAW_CHECK(decoded.fullWidth == expected);
        CAPTRAW_CHECK(decoded.fullHeight == expected);
    }
    {
        json value = terminalFixture();
        value["generation"] = kMax;
        value["leases"][0]["generation"] = kMax;
        const RenderTerminalV2 decoded = expectTerminalValid(value);
        CAPTRAW_CHECK(decoded.generation == kMax);
        CAPTRAW_CHECK(decoded.leases.size() == 1 && decoded.leases[0].generation == kMax);
    }
    for (const json& good : {json(1), json(7.0), json::parse("7.0"),
                             json::parse("1e3"), json(kMax)}) {
        json value = terminalFixture();
        const std::int64_t expected =
            static_cast<std::int64_t>(good.get<double>());
        value["generation"] = good;
        value["leases"][0]["generation"] = good;
        const RenderTerminalV2 decoded = expectTerminalValid(value);
        CAPTRAW_CHECK(decoded.generation == expected);
        CAPTRAW_CHECK(decoded.leases.size() == 1 &&
                      decoded.leases[0].generation == expected);
    }
    {
        // Valid IDs with surrounding whitespace / U+200B content are preserved.
        const std::string zeroWidth = json::parse(R"("\u200B")").get<std::string>();
        json value = terminalFixture();
        value["sessionId"] = "  session-scan-1  ";
        value["jobId"] = zeroWidth;
        value["leases"][0]["sessionId"] = "  session-scan-1  ";
        const RenderTerminalV2 decoded = expectTerminalValid(value);
        CAPTRAW_CHECK(decoded.sessionId == "  session-scan-1  ");
        CAPTRAW_CHECK(decoded.jobId == zeroWidth);
        CAPTRAW_CHECK(decoded.leases.size() == 1 &&
                      decoded.leases[0].sessionId == "  session-scan-1  ");
    }
    // leases shape: non-array or empty.
    for (const json& bad : {json(nullptr), json("leases"), json(7), json(true),
                            json(false), json::object(), json::array()}) {
        json value = terminalFixture();
        value["leases"] = bad;
        expectTerminalInvalid(value, "render.terminal.leases");
    }
    for (const json& badElement : {json(nullptr), json::array(), json("lease"), json(7),
                                   json(true), json(false), json(1.5)}) {
        json value = terminalFixture();
        value["leases"] = json::array({badElement});
        expectTerminalInvalid(value, "render.terminal.leases[0]");
    }
    {
        // Empty lease object fails at the first missing lease field.
        json value = terminalFixture();
        value["leases"] = json::array({json::object()});
        expectTerminalInvalid(value, "render.terminal.leases[0].leaseId");
    }
    // Unknown lease keys are reported with the indexed path.
    for (const char* extra : {"pixels", "pixelData", "data", "bytes", "buffer", "base64",
                              "imageUrl", "url", "extra", "lease", "maskid"}) {
        json value = multiTerminalFixture();
        value["leases"][1][extra] = json::array({0, 0, 0, 255});
        expectTerminalInvalid(value, std::string("render.terminal.leases[1].") + extra);
    }
    // Nested lease errors keep the indexed path and the same messages as the
    // standalone validator.
    {
        json value = multiTerminalFixture();
        value["leases"][1]["maskId"] = "";
        expectTerminalInvalid(value, "render.terminal.leases[1].maskId");
        value = multiTerminalFixture();
        value["leases"][3]["outputProfile"] = "linear";
        expectTerminalInvalid(value, "render.terminal.leases[3].outputProfile");
        value = multiTerminalFixture();
        value["leases"][0]["histogram"][1][17] = -1;
        expectTerminalInvalid(value, "render.terminal.leases[0].histogram[1][17]");
        value = multiTerminalFixture();
        value["leases"][2]["rowBytes"] = 2049;
        const auto result = decodeRenderTerminalV2(value);
        const auto* error = std::get_if<CodecError>(&result);
        CAPTRAW_CHECK(error != nullptr);
        if (error != nullptr) {
            CAPTRAW_CHECK(error->message.rfind("render.terminal.leases[2].rowBytes:", 0) == 0);
            CAPTRAW_CHECK(error->message.find("expected 256") != std::string::npos);
        }
        value = multiTerminalFixture();
        value["leases"][2].erase("sessionId");
        expectTerminalInvalid(value, "render.terminal.leases[2].sessionId");
        value = multiTerminalFixture();
        value["leases"][3]["maskId"] = nullptr;
        expectTerminalInvalid(value, "render.terminal.leases[3].maskId");
        value = multiTerminalFixture();
        value["leases"][1]["histogram"] = nullptr;
        expectTerminalInvalid(value, "render.terminal.leases[1].histogram");
        value = multiTerminalFixture();
        value["leases"][3]["width"] = 0;
        expectTerminalInvalid(value, "render.terminal.leases[3].width");
        value = multiTerminalFixture();
        value["leases"][0]["encoding"] = "png";
        expectTerminalInvalid(value, "render.terminal.leases[0].encoding");
    }
}

// ---------------------------------------------------------------------------
// render.terminal: role composition and event/lease identity consistency
// ---------------------------------------------------------------------------

void testTerminalRoleRules() {
    // No base at all: mask only, luminance only, linear only, or all three.
    for (const json& leases : {json::array({maskLeaseFixture()}),
                               json::array({luminanceLeaseFixture()}),
                               json::array({linearLeaseFixture()}),
                               json::array({maskLeaseFixture(), luminanceLeaseFixture(),
                                            linearLeaseFixture()})}) {
        json value = multiTerminalFixture();
        value["leases"] = leases;
        const auto result = decodeRenderTerminalV2(value);
        const auto* error = std::get_if<CodecError>(&result);
        CAPTRAW_CHECK(error != nullptr);
        if (error != nullptr) {
            CAPTRAW_CHECK(error->message.rfind("render.terminal.leases:", 0) == 0);
            CAPTRAW_CHECK(error->message.find("exactly one role=base") != std::string::npos);
        }
    }
    {
        // The four-role event with the base removed leaves no base.
        json value = multiTerminalFixture();
        value["leases"].erase(0);
        expectTerminalInvalid(value, "render.terminal.leases");
    }
    // Two bases: error at the second base's indexed .role (or its earlier bad
    // identity/geometry field, which is checked first).
    {
        json second = baseFloatLeaseFixture();
        second["leaseId"] = "lease-19";
        json value = multiTerminalFixture();
        value["leases"] = json::array({baseFloatLeaseFixture(), second});
        const auto result = decodeRenderTerminalV2(value);
        const auto* error = std::get_if<CodecError>(&result);
        CAPTRAW_CHECK(error != nullptr);
        if (error != nullptr) {
            CAPTRAW_CHECK(error->message.rfind("render.terminal.leases[1].role:", 0) == 0);
            CAPTRAW_CHECK(error->message.find("only one role=base") != std::string::npos);
        }
        value = multiTerminalFixture();
        value["leases"] = json::array({baseFloatLeaseFixture(), maskLeaseFixture(),
                                       second});
        expectTerminalInvalid(value, "render.terminal.leases[2].role");
        value = multiTerminalFixture();
        value["leases"] = json::array({maskLeaseFixture(), baseFloatLeaseFixture(),
                                       linearLeaseFixture(), second});
        expectTerminalInvalid(value, "render.terminal.leases[3].role");
    }
    // Duplicate mask (adjacent and non-adjacent).
    {
        json secondMask = maskLeaseFixture();
        secondMask["leaseId"] = "lease-mask-19";
        json value = multiTerminalFixture();
        value["leases"] = json::array({baseFloatLeaseFixture(), maskLeaseFixture(),
                                       secondMask});
        const auto result = decodeRenderTerminalV2(value);
        const auto* error = std::get_if<CodecError>(&result);
        CAPTRAW_CHECK(error != nullptr);
        if (error != nullptr) {
            CAPTRAW_CHECK(error->message.rfind("render.terminal.leases[2].role:", 0) == 0);
            CAPTRAW_CHECK(error->message.find("role=mask") != std::string::npos);
            CAPTRAW_CHECK(error->message.find("duplicated") != std::string::npos);
        }
        value = multiTerminalFixture();
        value["leases"] = json::array({maskLeaseFixture(), baseFloatLeaseFixture(),
                                       luminanceLeaseFixture(), secondMask});
        expectTerminalInvalid(value, "render.terminal.leases[3].role");
    }
    // Duplicate luminance (adjacent and non-adjacent).
    {
        json secondLuminance = luminanceLeaseFixture();
        secondLuminance["leaseId"] = "lease-luminance-19";
        json value = multiTerminalFixture();
        value["leases"] = json::array({baseFloatLeaseFixture(), luminanceLeaseFixture(),
                                       secondLuminance});
        const auto result = decodeRenderTerminalV2(value);
        const auto* error = std::get_if<CodecError>(&result);
        CAPTRAW_CHECK(error != nullptr);
        if (error != nullptr) {
            CAPTRAW_CHECK(error->message.rfind("render.terminal.leases[2].role:", 0) == 0);
            CAPTRAW_CHECK(error->message.find("role=luminance") != std::string::npos);
        }
        value = multiTerminalFixture();
        value["leases"] = json::array({luminanceLeaseFixture(), linearLeaseFixture(),
                                       baseFloatLeaseFixture(), secondLuminance});
        expectTerminalInvalid(value, "render.terminal.leases[3].role");
    }
    // Duplicate linear (adjacent and non-adjacent).
    {
        json secondLinear = linearLeaseFixture();
        secondLinear["leaseId"] = "lease-linear-19";
        json value = multiTerminalFixture();
        value["leases"] = json::array({baseFloatLeaseFixture(), linearLeaseFixture(),
                                       secondLinear});
        const auto result = decodeRenderTerminalV2(value);
        const auto* error = std::get_if<CodecError>(&result);
        CAPTRAW_CHECK(error != nullptr);
        if (error != nullptr) {
            CAPTRAW_CHECK(error->message.rfind("render.terminal.leases[2].role:", 0) == 0);
            CAPTRAW_CHECK(error->message.find("role=linear") != std::string::npos);
        }
        value = multiTerminalFixture();
        value["leases"] = json::array({linearLeaseFixture(), baseFloatLeaseFixture(),
                                       maskLeaseFixture(), secondLinear});
        expectTerminalInvalid(value, "render.terminal.leases[3].role");
    }
    // Unknown role on a nested lease.
    {
        json value = multiTerminalFixture();
        value["leases"][1]["role"] = "overlay";
        expectTerminalInvalid(value, "render.terminal.leases[1].role");
        value = multiTerminalFixture();
        value["leases"][0]["role"] = "Base";
        expectTerminalInvalid(value, "render.terminal.leases[0].role");
    }
    // Identity mismatch for each field/role.
    {
        json value = multiTerminalFixture();
        value["leases"][1]["sessionId"] = "other";
        const auto result = decodeRenderTerminalV2(value);
        const auto* error = std::get_if<CodecError>(&result);
        CAPTRAW_CHECK(error != nullptr);
        if (error != nullptr) {
            CAPTRAW_CHECK(error->message.rfind("render.terminal.leases[1].sessionId:", 0) == 0);
            CAPTRAW_CHECK(error->message.find("must match") != std::string::npos);
        }
        value = multiTerminalFixture();
        value["leases"][1]["generation"] = 9;
        expectTerminalInvalid(value, "render.terminal.leases[1].generation");
        value = multiTerminalFixture();
        value["leases"][1]["kind"] = "fit";
        expectTerminalInvalid(value, "render.terminal.leases[1].kind");
        value = terminalFixture();
        value["generation"] = 8;
        value["kind"] = "detail";
        value["leases"][0]["generation"] = 8;
        value["leases"][0]["kind"] = "fit";
        expectTerminalInvalid(value, "render.terminal.leases[0].kind");
        value = terminalFixture();
        value["leases"][0]["generation"] = 8;
        expectTerminalInvalid(value, "render.terminal.leases[0].generation");
        value = terminalFixture();
        value["leases"][0]["sessionId"] = "other";
        expectTerminalInvalid(value, "render.terminal.leases[0].sessionId");
    }
    for (std::size_t index = 0; index < 4; ++index) {
        json value = multiTerminalFixture();
        value["leases"][index]["generation"] = 9;
        expectTerminalInvalid(value, "render.terminal.leases[" + std::to_string(index) +
                                         "].generation");
        value = multiTerminalFixture();
        value["leases"][index]["sessionId"] = "other-session";
        expectTerminalInvalid(value, "render.terminal.leases[" + std::to_string(index) +
                                         "].sessionId");
        value = multiTerminalFixture();
        value["leases"][index]["kind"] = "fit";
        expectTerminalInvalid(value, "render.terminal.leases[" + std::to_string(index) +
                                         "].kind");
    }
    // Per-lease validation happens before identity, which happens before role
    // duplication.
    {
        json second = baseFloatLeaseFixture();
        second["leaseId"] = "lease-19";
        second["generation"] = 9;
        json value = multiTerminalFixture();
        value["leases"] = json::array({baseFloatLeaseFixture(), second});
        expectTerminalInvalid(value, "render.terminal.leases[1].generation");
        second = baseFloatLeaseFixture();
        second["leaseId"] = "lease-19";
        second["width"] = 0;
        value["leases"] = json::array({baseFloatLeaseFixture(), second});
        expectTerminalInvalid(value, "render.terminal.leases[1].width");
    }
}

// ---------------------------------------------------------------------------
// render.terminal: elapsedMs, curveHistogram, trace
// ---------------------------------------------------------------------------

void testTerminalOptionalNumbers() {
    const std::vector<json> goodElapsed = {
        json(0), json(0.0), json(-0.0), json(0.5), json(1234.75), json::parse("1e-300"),
        json::parse("1e308"), json(kMax), json(std::numeric_limits<double>::max()),
        json(std::numeric_limits<std::uint64_t>::max())};
    for (const json& good : goodElapsed) {
        json value = terminalFixture();
        value["elapsedMs"] = good;
        const RenderTerminalV2 decoded = expectTerminalValid(value);
        CAPTRAW_CHECK(decoded.elapsedMs.has_value());
        CAPTRAW_CHECK(decoded.elapsedMs.has_value() &&
                      *decoded.elapsedMs == good.get<double>());
        const std::string encoded = encodeRenderTerminalV2(decoded);
        CAPTRAW_CHECK(isCompactSingleLine(encoded));
        const RenderTerminalV2 again = expectTerminalValid(json::parse(encoded));
        CAPTRAW_CHECK(again.elapsedMs.has_value() &&
                      *again.elapsedMs == *decoded.elapsedMs);
    }
    for (const json& bad : {json(-1), json(-0.1), json(-1e-300), json(-1.0),
                            nanValue(), infinityValue(), negInfinityValue(), json("5"),
                            json("0"), json(nullptr), json(true), json(false),
                            json::array(), json::object()}) {
        json value = terminalFixture();
        value["elapsedMs"] = bad;
        expectTerminalInvalid(value, "render.terminal.elapsedMs");
    }
    // Explicit absence vs explicit zero: omitted field stays omitted.
    {
        json value = terminalFixture();
        value["elapsedMs"] = 0;
        const RenderTerminalV2 decoded = expectTerminalValid(value);
        CAPTRAW_CHECK(decoded.elapsedMs.has_value() && *decoded.elapsedMs == 0.0);
        CAPTRAW_CHECK(encodeRenderTerminalV2(decoded).find("\"elapsedMs\":0.0") !=
                      std::string::npos);
        const RenderTerminalV2 minimal = expectTerminalValid(terminalFixture());
        CAPTRAW_CHECK(!minimal.elapsedMs.has_value());
        CAPTRAW_CHECK(encodeRenderTerminalV2(minimal).find("elapsedMs") ==
                      std::string::npos);
    }
}

void testTerminalCurveHistogramAndTrace() {
    // curveHistogram: null, empty array, values, no length limit.
    {
        for (const json& good : {json(nullptr), json::array(), json::array({0}),
                                 json::array({0, 0.25, 0.5, 1}),
                                 json::array({0, 0.5, 1, 3.25}),
                                 json::array({-0.0, 1e-300, 1e308}),
                                 json::array({1, 2, 3, 4, 5})}) {
            json value = terminalFixture();
            value["curveHistogram"] = good;
            const RenderTerminalV2 decoded = expectTerminalValid(value);
            CAPTRAW_CHECK(decoded.curveHistogram.has_value());
            if (good.is_null()) {
                CAPTRAW_CHECK(decoded.curveHistogram.has_value() &&
                              !decoded.curveHistogram->has_value());
                CAPTRAW_CHECK(curveSamples(decoded) == nullptr);
                CAPTRAW_CHECK(encodeRenderTerminalV2(decoded).find(
                                  "\"curveHistogram\":null") != std::string::npos);
            } else {
                const std::vector<double>* samples = curveSamples(decoded);
                CAPTRAW_CHECK(samples != nullptr);
                if (samples != nullptr) {
                    CAPTRAW_CHECK(samples->size() == good.size());
                    for (std::size_t i = 0; i < good.size() && i < samples->size(); ++i) {
                        CAPTRAW_CHECK((*samples)[i] == good[i].get<double>());
                    }
                }
            }
            const std::string encoded = encodeRenderTerminalV2(decoded);
            CAPTRAW_CHECK(isCompactSingleLine(encoded));
            const RenderTerminalV2 again = expectTerminalValid(json::parse(encoded));
            CAPTRAW_CHECK(sameTerminal(decoded, again));
            CAPTRAW_CHECK(encodeRenderTerminalV2(again) == encoded);
        }
        // Empty array stays [] (distinct from null and from omission).
        json value = terminalFixture();
        value["curveHistogram"] = json::array();
        const std::string encoded =
            encodeRenderTerminalV2(expectTerminalValid(value));
        CAPTRAW_CHECK(encoded.find("\"curveHistogram\":[]") != std::string::npos);
        // Omitted stays omitted.
        CAPTRAW_CHECK(encodeRenderTerminalV2(expectTerminalValid(terminalFixture()))
                          .find("curveHistogram") == std::string::npos);
        // Long arrays have no length limit.
        json longCurve = json::array();
        for (std::size_t i = 0; i < 5000; ++i) {
            longCurve.push_back(static_cast<double>(i) * 0.25);
        }
        value = terminalFixture();
        value["curveHistogram"] = longCurve;
        const RenderTerminalV2 decodedLong = expectTerminalValid(value);
        const std::vector<double>* longSamples = curveSamples(decodedLong);
        CAPTRAW_CHECK(longSamples != nullptr);
        if (longSamples != nullptr) {
            CAPTRAW_CHECK(longSamples->size() == 5000);
            CAPTRAW_CHECK(longSamples->front() == 0.0);
            CAPTRAW_CHECK(longSamples->back() == 1249.75);
        }
        const std::string longEncoded = encodeRenderTerminalV2(decodedLong);
        CAPTRAW_CHECK(isCompactSingleLine(longEncoded));
        const RenderTerminalV2 longAgain = expectTerminalValid(json::parse(longEncoded));
        CAPTRAW_CHECK(sameTerminal(decodedLong, longAgain));
    }
    for (const json& bad : {json("curve"), json(5), json(true), json(false),
                            json::object()}) {
        json value = terminalFixture();
        value["curveHistogram"] = bad;
        expectTerminalInvalid(value, "render.terminal.curveHistogram");
    }
    for (const json& bad : {json(-1), json(-0.1), json(-1e-300), nanValue(),
                            infinityValue(), negInfinityValue(), json("1"),
                            json(nullptr), json(true), json(false), json::array(),
                            json::object()}) {
        json value = terminalFixture();
        value["curveHistogram"] = json::array({0, bad});
        expectTerminalInvalid(value, "render.terminal.curveHistogram[1]");
    }
    // trace: open keys, empty object valid, finite non-negative number values.
    for (const json& good : {json::object(),
                             json::parse(R"({"stopWaitMs":0,"rtMs":12.5,"customMetric":3})"),
                             json::parse(R"({"a.b":1,"":2,"rtMs":-0.0})"),
                             json::parse(R"({"big":18446744073709551615,"tiny":1e-300})")}) {
        json value = terminalFixture();
        value["trace"] = good;
        const RenderTerminalV2 decoded = expectTerminalValid(value);
        CAPTRAW_CHECK(decoded.trace.has_value());
        CAPTRAW_CHECK(decoded.trace.has_value() && decoded.trace->size() == good.size());
        if (decoded.trace) {
            for (auto it = good.begin(); it != good.end(); ++it) {
                const auto found = decoded.trace->find(it.key());
                CAPTRAW_CHECK(found != decoded.trace->end());
                if (found != decoded.trace->end()) {
                    CAPTRAW_CHECK(found->second == it.value().get<double>());
                }
            }
        }
        const std::string encoded = encodeRenderTerminalV2(decoded);
        CAPTRAW_CHECK(isCompactSingleLine(encoded));
        const RenderTerminalV2 again = expectTerminalValid(json::parse(encoded));
        CAPTRAW_CHECK(sameTerminal(decoded, again));
        CAPTRAW_CHECK(encodeRenderTerminalV2(again) == encoded);
    }
    {
        // Standard v1 trace metric names roundtrip.
        const RenderTerminalV2 decoded = expectTerminalValid(multiTerminalFixture());
        CAPTRAW_CHECK(decoded.trace.has_value() && decoded.trace->size() == 7);
        CAPTRAW_CHECK(traceValue(decoded, "stopWaitMs") == 1.2);
        CAPTRAW_CHECK(traceValue(decoded, "rtMs") == 30.0);
        CAPTRAW_CHECK(traceValue(decoded, "totalMs") == 40.0);
        const std::string encoded = encodeRenderTerminalV2(decoded);
        CAPTRAW_CHECK(json::parse(encoded) == multiTerminalFixture());
        const RenderTerminalV2 again = expectTerminalValid(json::parse(encoded));
        CAPTRAW_CHECK(sameTerminal(decoded, again));
    }
    for (const json& bad : {json(nullptr), json::array(), json("trace"), json(5),
                            json(true), json(false), json(1.5)}) {
        json value = terminalFixture();
        value["trace"] = bad;
        expectTerminalInvalid(value, "render.terminal.trace");
    }
    for (const json& bad : {json(-1), json(-0.1), json(-1e-300), nanValue(),
                            infinityValue(), negInfinityValue(), json("2"),
                            json(nullptr), json(true), json(false), json::array(),
                            json::object()}) {
        json value = multiTerminalFixture();
        value["trace"]["rtMs"] = bad;
        expectTerminalInvalid(value, "render.terminal.trace.rtMs");
        value = terminalFixture();
        value["trace"] = json::object();
        value["trace"]["badMetric"] = bad;
        expectTerminalInvalid(value, "render.terminal.trace.badMetric");
    }
    {
        // Other keys stay open; a dotted key is reported with the same dotted
        // path suffix and a non-first bad key is still found.
        json value = terminalFixture();
        value["trace"] = json::parse(R"({"stopWaitMs":1,"bad":-2,"ok":3})");
        expectTerminalInvalid(value, "render.terminal.trace.bad");
        value = terminalFixture();
        value["trace"] = json::parse(R"({"a.b":-1})");
        expectTerminalInvalid(value, "render.terminal.trace.a.b");
        value = terminalFixture();
        value["trace"] = json::parse(R"({"ok":1,"zero":0,"fraction":0.125})");
        const RenderTerminalV2 decoded = expectTerminalValid(value);
        CAPTRAW_CHECK(traceValue(decoded, "ok") == 1.0);
        CAPTRAW_CHECK(traceValue(decoded, "zero") == 0.0);
        CAPTRAW_CHECK(traceValue(decoded, "fraction") == 0.125);
    }
    // Null vs omitted vs wrong type for every optional terminal field.
    {
        json value = terminalFixture();
        value["elapsedMs"] = nullptr;
        expectTerminalInvalid(value, "render.terminal.elapsedMs");
        value = terminalFixture();
        value["trace"] = nullptr;
        expectTerminalInvalid(value, "render.terminal.trace");
        value = terminalFixture();
        value["curveHistogram"] = nullptr;
        CAPTRAW_CHECK(expectTerminalValid(value).curveHistogram.has_value());
    }
}

// ---------------------------------------------------------------------------
// Text-level JSON boundaries (nlohmann parse; the codec consumes values)
// ---------------------------------------------------------------------------

void testJsonParsingBoundaries() {
    // Duplicate object members: last occurrence wins, like JSON.parse.
    const std::string duplicateKeys =
        R"({"event":"render.terminal","sessionId":"s","generation":7,"generation":8,"jobId":"j","kind":"fit","fullWidth":10,"fullHeight":10,"leases":[{"leaseId":"first","leaseId":"second","sessionId":"s","generation":7,"generation":8,"kind":"fit","role":"base","x":0,"y":0,"width":2,"height":2,"rowBytes":8,"encoding":"rgba8","colorSpace":"srgb"}]})";
    const RenderTerminalV2 decoded =
        expectTerminalValid(json::parse(duplicateKeys));
    CAPTRAW_CHECK(decoded.generation == 8);
    CAPTRAW_CHECK(decoded.leases.size() == 1 &&
                  decoded.leases[0].generation == 8);
    CAPTRAW_CHECK(decoded.leases.size() == 1 &&
                  decoded.leases[0].leaseId == "second");
    {
        const std::string duplicateMetric =
            R"({"event":"render.terminal","sessionId":"s","generation":1,"jobId":"j","kind":"fit","fullWidth":2,"fullHeight":2,"leases":[{"leaseId":"l","sessionId":"s","generation":1,"kind":"fit","role":"base","x":0,"y":0,"width":2,"height":2,"rowBytes":8,"encoding":"rgba8","colorSpace":"srgb"}],"trace":{"rtMs":1,"rtMs":2}})";
        const RenderTerminalV2 metricDecoded =
            expectTerminalValid(json::parse(duplicateMetric));
        CAPTRAW_CHECK(traceValue(metricDecoded, "rtMs") == 2.0);
    }
    {
        const std::string duplicateRole =
            R"({"event":"render.terminal","sessionId":"s","generation":1,"jobId":"j","kind":"fit","fullWidth":2,"fullHeight":2,"leases":[{"leaseId":"l","sessionId":"s","generation":1,"kind":"fit","role":"mask","role":"base","x":0,"y":0,"width":2,"height":2,"rowBytes":8,"encoding":"rgba8","colorSpace":"srgb"}]})";
        const RenderTerminalV2 roleDecoded =
            expectTerminalValid(json::parse(duplicateRole));
        CAPTRAW_CHECK(roleDecoded.leases.size() == 1 &&
                      roleDecoded.leases[0].role == protocol::LeaseRole::Base);
        CAPTRAW_CHECK(!roleDecoded.leases[0].maskId.has_value());
    }
    // Leading/trailing JSON whitespace is fine.
    {
        const std::string padded = " \n\t" + terminalFixture().dump() + "\r\n ";
        CAPTRAW_CHECK(expectTerminalValid(json::parse(padded)).leases.size() == 1);
    }
    // Trailing garbage, a second value, truncation and non-JSON literals fail
    // JSON parsing itself (the codec only ever sees parsed values).
    const std::string validText = terminalFixture().dump();
    for (const std::string& garbage : {std::string(" x"), std::string("{}"),
                                       std::string("garbage"), std::string(","),
                                       std::string("]"), std::string("null"),
                                       std::string(" 1")}) {
        CAPTRAW_CHECK(!parsesAsJson(validText + garbage));
    }
    CAPTRAW_CHECK(!parsesAsJson(validText.substr(0, validText.size() - 1)));
    CAPTRAW_CHECK(!parsesAsJson(""));
    CAPTRAW_CHECK(!parsesAsJson("   "));
    for (const char* badText : {"NaN", "Infinity", "-Infinity", "{'event':'render.terminal'}",
                                R"({"event":"render.terminal",})",
                                R"({"event":"render.terminal" /* comment */})",
                                R"({"event":"render.terminal"} // comment)",
                                R"({"event":"render.terminal")", R"(render.terminal)"}) {
        CAPTRAW_CHECK(!parsesAsJson(badText));
    }
}

// ---------------------------------------------------------------------------
// Encoding: compactness, escaping/injection, roundtrip, raw ignored
// ---------------------------------------------------------------------------

void testEncodingRoundtripAndEscaping() {
    const std::string unicode = json::parse(R"("\u4e2d\u6587")").get<std::string>();
    const std::string nasty = std::string("id\"quote\\slash\nline\r\ttab") + unicode +
                              "{\"event\":\"render.error\",\"pixels\":[1,2]}";
    json injected = terminalFixture();
    injected["sessionId"] = nasty;
    injected["jobId"] = nasty + "-job";
    injected["leases"][0]["leaseId"] = nasty + "-lease";
    // Also give a second attachment a maskId with the same content.
    json mask = maskLeaseFixture();
    mask["leaseId"] = "lease-mask-18";
    mask["sessionId"] = nasty;
    mask["maskId"] = nasty + "-mask";
    injected["generation"] = 8;
    injected["kind"] = "detail";
    injected["leases"][0]["sessionId"] = nasty;
    injected["leases"][0]["generation"] = 8;
    injected["leases"][0]["kind"] = "detail";
    injected["leases"].push_back(mask);

    const RenderTerminalV2 decoded = expectTerminalValid(injected);
    CAPTRAW_CHECK(decoded.sessionId == nasty);
    CAPTRAW_CHECK(decoded.jobId == nasty + "-job");
    CAPTRAW_CHECK(decoded.leases.size() == 2);
    if (decoded.leases.size() == 2) {
        CAPTRAW_CHECK(decoded.leases[0].leaseId == nasty + "-lease");
        CAPTRAW_CHECK(decoded.leases[1].maskId.has_value() &&
                      *decoded.leases[1].maskId == nasty + "-mask");
    }

    const std::string encoded = encodeRenderTerminalV2(decoded);
    CAPTRAW_CHECK(isCompactSingleLine(encoded));
    CAPTRAW_CHECK(encoded.find('\n') == std::string::npos);
    CAPTRAW_CHECK(encoded.find('\r') == std::string::npos);
    CAPTRAW_CHECK(encoded.find("\\\"") != std::string::npos);
    CAPTRAW_CHECK(encoded.find("\\\\") != std::string::npos);
    CAPTRAW_CHECK(encoded.find("\\n") != std::string::npos);
    CAPTRAW_CHECK(encoded.find("\\r") != std::string::npos);
    CAPTRAW_CHECK(encoded.find("\\t") != std::string::npos);
    const json reparsed = json::parse(encoded);
    CAPTRAW_CHECK(reparsed == injected);
    CAPTRAW_CHECK(objectKeys(reparsed) ==
                  (std::vector<std::string>{"event", "fullHeight", "fullWidth", "generation",
                                            "jobId", "kind", "leases", "sessionId"}));
    CAPTRAW_CHECK(reparsed["event"] == "render.terminal");
    CAPTRAW_CHECK(reparsed["sessionId"] == nasty);
    CAPTRAW_CHECK(reparsed.contains("leases") && reparsed["leases"].size() == 2);
    if (reparsed.contains("leases") && reparsed["leases"].is_array() &&
        reparsed["leases"].size() == 2) {
        CAPTRAW_CHECK(objectKeys(reparsed["leases"][1]) ==
                      (std::vector<std::string>{"colorSpace", "encoding", "generation",
                                                "height", "kind", "leaseId", "maskId", "role",
                                                "rowBytes", "sessionId", "width", "x", "y"}));
    }
    const RenderTerminalV2 again = expectTerminalValid(reparsed);
    CAPTRAW_CHECK(sameTerminal(decoded, again));
    CAPTRAW_CHECK(again.sessionId == nasty);
    CAPTRAW_CHECK(encodeRenderTerminalV2(again) == encoded);

    // Trace keys are also escaped and cannot inject members.
    {
        json value = terminalFixture();
        value["trace"] = json::object();
        value["trace"][nasty] = 1.5;
        const RenderTerminalV2 traced = expectTerminalValid(value);
        CAPTRAW_CHECK(traced.trace.has_value() && traced.trace->size() == 1);
        CAPTRAW_CHECK(traceValue(traced, nasty) == 1.5);
        const std::string traceEncoded = encodeRenderTerminalV2(traced);
        CAPTRAW_CHECK(isCompactSingleLine(traceEncoded));
        CAPTRAW_CHECK(traceEncoded.find('\n') == std::string::npos);
        const json traceReparsed = json::parse(traceEncoded);
        CAPTRAW_CHECK(traceReparsed == value);
        CAPTRAW_CHECK(objectKeys(traceReparsed) ==
                      (std::vector<std::string>{"event", "fullHeight", "fullWidth",
                                                "generation", "jobId", "kind", "leases",
                                                "sessionId", "trace"}));
        const RenderTerminalV2 traceAgain = expectTerminalValid(traceReparsed);
        CAPTRAW_CHECK(sameTerminal(traced, traceAgain));
    }

    // raw is diagnostic only: the encoder rebuilds from typed fields.
    {
        RenderTerminalV2 value = expectTerminalValid(multiTerminalFixture());
        const std::string before = encodeRenderTerminalV2(value);
        value.raw = json::parse(
            R"({"event":"render.error","pixels":[1,2,3],"sessionId":"hijacked","leases":[]})");
        CAPTRAW_CHECK(encodeRenderTerminalV2(value) == before);
        value.leases[0].raw = json::parse(R"({"pixels":"AAAA","extra":true})");
        CAPTRAW_CHECK(encodeRenderTerminalV2(value) == before);
    }

    // Hand-built (not decoded) structs with every optional shape.
    {
        RenderTerminalV2 value;
        value.sessionId = "hand-built";
        value.generation = 1;
        value.jobId = "job-1";
        value.kind = protocol::StreamKind::Detail;
        value.fullWidth = 4;
        value.fullHeight = 4;
        FrameLeaseV2 base;
        base.leaseId = "lease-a";
        base.sessionId = value.sessionId;
        base.generation = value.generation;
        base.kind = value.kind;
        base.role = protocol::LeaseRole::Base;
        base.x = 0;
        base.y = 0;
        base.width = 4;
        base.height = 4;
        base.rowBytes = 4 * 8;
        base.encoding = FrameEncodingV2::Rgba16floatLe;
        base.colorSpace = FrameColorSpaceV2::Rec709Linear;
        HistogramV2 histogram(kHistogramChannelsV2, std::vector<std::int64_t>(256, 0));
        histogram[0][1] = 1;
        histogram[2][255] = kMax;
        base.histogram = histogram;
        value.leases.push_back(base);
        FrameLeaseV2 linear = base;
        linear.leaseId = "lease-b";
        linear.role = protocol::LeaseRole::Linear;
        linear.outputProfile = OutputPreviewColorSpaceV2::ProphotoRgb;
        value.leases.push_back(linear);
        value.elapsedMs = -0.0;
        value.curveHistogram = CurveHistogramV2{}; // explicit JSON null
        value.trace = PreviewTraceV2{{"b", 2.0}, {"a", 1.0}};
        const std::string handEncoded = encodeRenderTerminalV2(value);
        CAPTRAW_CHECK(isCompactSingleLine(handEncoded));
        const json handReparsed = json::parse(handEncoded);
        CAPTRAW_CHECK(handReparsed["event"] == "render.terminal");
        CAPTRAW_CHECK(handReparsed["sessionId"] == "hand-built");
        CAPTRAW_CHECK(handReparsed["kind"] == "detail");
        CAPTRAW_CHECK(handReparsed["leases"].size() == 2);
        CAPTRAW_CHECK(handReparsed["leases"][0]["role"] == "base");
        CAPTRAW_CHECK(!handReparsed["leases"][0].contains("outputProfile"));
        CAPTRAW_CHECK(handReparsed["leases"][1]["role"] == "linear");
        CAPTRAW_CHECK(handReparsed["leases"][1]["outputProfile"] == "prophoto-rgb");
        CAPTRAW_CHECK(handReparsed["leases"][0]["encoding"] == "rgba16float-le");
        CAPTRAW_CHECK(handReparsed["leases"][0]["colorSpace"] == "rec709-linear");
        CAPTRAW_CHECK(handReparsed["leases"][0]["histogram"][2][255] == kMax);
        CAPTRAW_CHECK(handReparsed.contains("curveHistogram") &&
                      handReparsed["curveHistogram"].is_null());
        CAPTRAW_CHECK(handReparsed.contains("trace") && handReparsed["trace"].is_object());
        CAPTRAW_CHECK(handReparsed["trace"].size() == 2);
        // Lexicographic member order: "a" precedes "b".
        const std::vector<std::string> traceKeys = objectKeys(handReparsed["trace"]);
        CAPTRAW_CHECK(traceKeys.size() == 2 && traceKeys[0] == "a" && traceKeys[1] == "b");
        const RenderTerminalV2 handDecoded = expectTerminalValid(handReparsed);
        CAPTRAW_CHECK(sameTerminal(value, handDecoded));
        CAPTRAW_CHECK(handDecoded.trace.has_value() &&
                      handDecoded.trace->at("a") == 1.0 &&
                      handDecoded.trace->at("b") == 2.0);
        CAPTRAW_CHECK(handDecoded.elapsedMs.has_value() &&
                      std::signbit(*handDecoded.elapsedMs));
        CAPTRAW_CHECK(encodeRenderTerminalV2(handDecoded) == handEncoded);
        const std::string leaseEncoded = encodeFrameLeaseV2(base);
        CAPTRAW_CHECK(isCompactSingleLine(leaseEncoded));
        CAPTRAW_CHECK(json::parse(leaseEncoded) == handReparsed["leases"][0]);
        const std::string linearEncoded = encodeFrameLeaseV2(linear);
        CAPTRAW_CHECK(isCompactSingleLine(linearEncoded));
        CAPTRAW_CHECK(json::parse(linearEncoded) == handReparsed["leases"][1]);
    }
    // Optional nullopt fields are omitted, engaged null/empty shapes kept.
    {
        RenderTerminalV2 value = expectTerminalValid(terminalFixture());
        CAPTRAW_CHECK(encodeRenderTerminalV2(value).find("curveHistogram") ==
                      std::string::npos);
        value.curveHistogram = CurveHistogramV2{std::vector<double>{}};
        const std::string emptyEncoded = encodeRenderTerminalV2(value);
        CAPTRAW_CHECK(emptyEncoded.find("\"curveHistogram\":[]") != std::string::npos);
        const RenderTerminalV2 emptyDecoded =
            expectTerminalValid(json::parse(emptyEncoded));
        CAPTRAW_CHECK(emptyDecoded.curveHistogram.has_value() &&
                      emptyDecoded.curveHistogram->has_value() &&
                      emptyDecoded.curveHistogram->value().empty());
        value.curveHistogram = CurveHistogramV2{};
        CAPTRAW_CHECK(encodeRenderTerminalV2(value).find("\"curveHistogram\":null") !=
                      std::string::npos);
    }
}

// ---------------------------------------------------------------------------
// Encoder: invalid programmer inputs throw std::invalid_argument
// ---------------------------------------------------------------------------

void testEncoderInvalidInputs() {
    const RenderTerminalV2 validTerminal = expectTerminalValid(multiTerminalFixture());
    const FrameLeaseV2 validLease = expectLeaseValid(leaseFixture());
    const std::string u3000 = json::parse(R"("\u3000")").get<std::string>();
    const std::string zeroWidth = json::parse(R"("\u200B")").get<std::string>();
    CAPTRAW_CHECK(validTerminal.leases.size() == 4);
    CAPTRAW_CHECK(validLease.role == protocol::LeaseRole::Base);

    // Sanity: the pristine copies encode fine.
    CAPTRAW_CHECK(isCompactSingleLine(encodeRenderTerminalV2(validTerminal)));
    CAPTRAW_CHECK(isCompactSingleLine(encodeFrameLeaseV2(validLease)));

    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) { v.sessionId.clear(); },
                                "empty sessionId");
    expectTerminalEncodeInvalid(validTerminal,
                                [u3000](RenderTerminalV2& v) { v.sessionId = u3000; },
                                "whitespace-only sessionId");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) { v.jobId = " \t\n"; },
                                "blank jobId");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) { v.generation = 0; },
                                "generation 0");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) { v.generation = -1; },
                                "negative generation");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) { v.generation = kMax + 1; },
                                "generation 2^53");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) { v.fullWidth = 0; },
                                "fullWidth 0");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) { v.fullWidth = kMax + 1; },
                                "fullWidth 2^53");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) { v.fullHeight = -4; },
                                "negative fullHeight");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.kind = static_cast<protocol::StreamKind>(7);
                                },
                                "out-of-range StreamKind");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) { v.leases.clear(); },
                                "empty leases");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.leases.erase(v.leases.begin());
                                },
                                "missing base");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.leases[1].role = protocol::LeaseRole::Base;
                                },
                                "two base leases");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.leases[2].role = protocol::LeaseRole::Mask;
                                },
                                "duplicate mask");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.leases[3].role = protocol::LeaseRole::Luminance;
                                },
                                "duplicate luminance");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.leases[2].role = protocol::LeaseRole::Linear;
                                },
                                "duplicate linear");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.leases[1].role = static_cast<protocol::LeaseRole>(9);
                                },
                                "out-of-range LeaseRole");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) { v.leases[1].sessionId = "other"; },
                                "lease sessionId mismatch");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) { v.leases[1].generation += 1; },
                                "lease generation mismatch");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) { v.leases[1].kind = protocol::StreamKind::Fit; },
                                "lease kind mismatch");
    // Lease-level invalid fields inside the terminal.
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) { v.leases[0].leaseId.clear(); },
                                "empty leaseId");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) { v.leases[0].x = -1; },
                                "negative x");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) { v.leases[0].y = -1; },
                                "negative y");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) { v.leases[0].width = 0; },
                                "width 0");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) { v.leases[0].height = 0; },
                                "height 0");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) { v.leases[0].rowBytes = 0; },
                                "rowBytes 0");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) { v.leases[0].rowBytes += 1; },
                                "rowBytes mismatch");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.leases[0].width = kMax;
                                    v.leases[0].rowBytes = kMax;
                                },
                                "width overflow");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.leases[0].height = kTwo53 - 1;
                                    v.leases[0].rowBytes = 257 * 8;
                                    v.leases[0].width = 257;
                                },
                                "rowBytes * height overflow");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.leases[0].encoding =
                                        static_cast<FrameEncodingV2>(9);
                                },
                                "out-of-range FrameEncodingV2");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.leases[0].colorSpace =
                                        static_cast<FrameColorSpaceV2>(9);
                                },
                                "out-of-range FrameColorSpaceV2");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.leases[0].encoding = FrameEncodingV2::Rgba8;
                                    v.leases[0].colorSpace = FrameColorSpaceV2::DisplayP3;
                                },
                                "incompatible encoding/colorSpace");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.leases[0].maskId = "mask-1";
                                },
                                "maskId on base");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) { v.leases[1].maskId = "  "; },
                                "blank maskId on mask");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.leases[1].outputProfile =
                                        OutputPreviewColorSpaceV2::Srgb;
                                },
                                "outputProfile on mask");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.leases[3].outputProfile = static_cast<OutputPreviewColorSpaceV2>(9);
                                },
                                "out-of-range OutputPreviewColorSpaceV2");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.leases[0].histogram->pop_back();
                                },
                                "histogram 2 channels");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.leases[0].histogram->at(0).pop_back();
                                },
                                "histogram 255 bins");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.leases[0].histogram->at(0)[0] = -1;
                                },
                                "negative histogram count");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.leases[0].histogram->at(0)[1] = kMax + 1;
                                },
                                "unsafe histogram count");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.leases[0].histogram->clear();
                                },
                                "histogram empty outer");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) { v.elapsedMs = -1.0; },
                                "negative elapsedMs");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.elapsedMs = std::numeric_limits<double>::quiet_NaN();
                                },
                                "NaN elapsedMs");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.elapsedMs = std::numeric_limits<double>::infinity();
                                },
                                "+Inf elapsedMs");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.elapsedMs = -std::numeric_limits<double>::infinity();
                                },
                                "-Inf elapsedMs");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.curveHistogram = CurveHistogramV2{
                                        std::vector<double>{-1.0}};
                                },
                                "negative curveHistogram sample");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.curveHistogram = CurveHistogramV2{
                                        std::vector<double>{0.0,
                                            std::numeric_limits<double>::quiet_NaN()}};
                                },
                                "NaN curveHistogram sample");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.curveHistogram = CurveHistogramV2{
                                        std::vector<double>{0.0,
                                            std::numeric_limits<double>::infinity()}};
                                },
                                "+Inf curveHistogram sample");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.curveHistogram = CurveHistogramV2{
                                        std::vector<double>{-std::numeric_limits<double>::infinity()}};
                                },
                                "-Inf curveHistogram sample");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.trace = PreviewTraceV2{{"rtMs", -1.0}};
                                },
                                "negative trace metric");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.trace = PreviewTraceV2{
                                        {"rtMs", std::numeric_limits<double>::quiet_NaN()}};
                                },
                                "NaN trace metric");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.trace = PreviewTraceV2{
                                        {"rtMs", std::numeric_limits<double>::infinity()}};
                                },
                                "+Inf trace metric");
    expectTerminalEncodeInvalid(validTerminal,
                                [](RenderTerminalV2& v) {
                                    v.trace = PreviewTraceV2{
                                        {"rtMs", -std::numeric_limits<double>::infinity()}};
                                },
                                "-Inf trace metric");

    // Valid edge values do NOT throw.
    {
        RenderTerminalV2 value = validTerminal;
        value.elapsedMs = -0.0;
        value.curveHistogram = CurveHistogramV2{}; // null
        value.trace = PreviewTraceV2{};            // empty object
        value.leases[0].histogram =
            HistogramV2(kHistogramChannelsV2, std::vector<std::int64_t>(256, kMax));
        const std::string encoded = encodeRenderTerminalV2(value);
        CAPTRAW_CHECK(isCompactSingleLine(encoded));
        const RenderTerminalV2 decoded = expectTerminalValid(json::parse(encoded));
        CAPTRAW_CHECK(sameTerminal(value, decoded));
        value.curveHistogram = CurveHistogramV2{std::vector<double>{}};
        CAPTRAW_CHECK(isCompactSingleLine(encodeRenderTerminalV2(value)));
        value.curveHistogram = CurveHistogramV2{std::vector<double>{0.0, 0.5, 1.0}};
        CAPTRAW_CHECK(isCompactSingleLine(encodeRenderTerminalV2(value)));
        value.leases[1].maskId = "mask";
        value.leases[3].outputProfile = OutputPreviewColorSpaceV2::Rec2020;
        value.leases[0].leaseId = zeroWidth + " ";
        const std::string more = encodeRenderTerminalV2(value);
        CAPTRAW_CHECK(isCompactSingleLine(more));
        const RenderTerminalV2 moreDecoded = expectTerminalValid(json::parse(more));
        CAPTRAW_CHECK(sameTerminal(value, moreDecoded));
    }

    // Standalone lease encoder rejects invalid programmer inputs.
    expectLeaseEncodeInvalid(validLease,
                             [](FrameLeaseV2& v) { v.leaseId.clear(); },
                             "lease: empty leaseId");
    expectLeaseEncodeInvalid(validLease,
                             [](FrameLeaseV2& v) { v.sessionId = " "; },
                             "lease: blank sessionId");
    expectLeaseEncodeInvalid(validLease,
                             [](FrameLeaseV2& v) { v.generation = 0; },
                             "lease: generation 0");
    expectLeaseEncodeInvalid(validLease,
                             [](FrameLeaseV2& v) { v.generation = kTwo53; },
                             "lease: generation 2^53");
    expectLeaseEncodeInvalid(validLease,
                             [](FrameLeaseV2& v) { v.kind = static_cast<protocol::StreamKind>(5); },
                             "lease: bad kind enum");
    expectLeaseEncodeInvalid(validLease,
                             [](FrameLeaseV2& v) { v.role = static_cast<protocol::LeaseRole>(5); },
                             "lease: bad role enum");
    expectLeaseEncodeInvalid(validLease,
                             [](FrameLeaseV2& v) { v.x = -1; },
                             "lease: negative x");
    expectLeaseEncodeInvalid(validLease,
                             [](FrameLeaseV2& v) { v.y = -1; },
                             "lease: negative y");
    expectLeaseEncodeInvalid(validLease,
                             [](FrameLeaseV2& v) { v.width = 0; },
                             "lease: width 0");
    expectLeaseEncodeInvalid(validLease,
                             [](FrameLeaseV2& v) { v.height = 0; },
                             "lease: height 0");
    expectLeaseEncodeInvalid(validLease,
                             [](FrameLeaseV2& v) { v.rowBytes = 0; },
                             "lease: rowBytes 0");
    expectLeaseEncodeInvalid(validLease,
                             [](FrameLeaseV2& v) { v.rowBytes = 2556; },
                             "lease: rowBytes mismatch");
    expectLeaseEncodeInvalid(validLease,
                             [](FrameLeaseV2& v) {
                                 v.width = 2251799813685248LL;
                                 v.rowBytes = 4503599627370496LL;
                             },
                             "lease: width overflow");
    expectLeaseEncodeInvalid(validLease,
                             [](FrameLeaseV2& v) {
                                 v.width = 257;
                                 v.height = kMax;
                                 v.rowBytes = 257 * 8;
                                 v.encoding = FrameEncodingV2::Rgba16floatLe;
                                 v.colorSpace = FrameColorSpaceV2::DisplayP3;
                             },
                             "lease: rowBytes * height overflow");
    expectLeaseEncodeInvalid(validLease,
                             [](FrameLeaseV2& v) { v.encoding = static_cast<FrameEncodingV2>(5); },
                             "lease: bad encoding enum");
    expectLeaseEncodeInvalid(validLease,
                             [](FrameLeaseV2& v) { v.colorSpace = static_cast<FrameColorSpaceV2>(5); },
                             "lease: bad colorSpace enum");
    expectLeaseEncodeInvalid(validLease,
                             [](FrameLeaseV2& v) { v.colorSpace = FrameColorSpaceV2::DisplayP3; },
                             "lease: incompatible colorSpace");
    expectLeaseEncodeInvalid(validLease,
                             [](FrameLeaseV2& v) { v.maskId = "mask-1"; },
                             "lease: maskId on base");
    expectLeaseEncodeInvalid(validLease,
                             [](FrameLeaseV2& v) { v.outputProfile = OutputPreviewColorSpaceV2::Srgb; },
                             "lease: outputProfile on base");
    expectLeaseEncodeInvalid(validLease,
                             [](FrameLeaseV2& v) {
                                 v.role = protocol::LeaseRole::Mask;
                                 v.maskId = "   ";
                             },
                             "lease: blank maskId on mask");
    expectLeaseEncodeInvalid(validLease,
                             [](FrameLeaseV2& v) {
                                 v.role = protocol::LeaseRole::Linear;
                                 v.width = 128;
                                 v.height = 72;
                                 v.rowBytes = 128 * 8;
                                 v.encoding = FrameEncodingV2::Rgba16floatLe;
                                 v.colorSpace = FrameColorSpaceV2::DisplayP3;
                                 v.outputProfile = static_cast<OutputPreviewColorSpaceV2>(7);
                             },
                             "lease: bad outputProfile enum");
    expectLeaseEncodeInvalid(validLease,
                             [](FrameLeaseV2& v) {
                                 v.histogram = HistogramV2(2, std::vector<std::int64_t>(256, 0));
                             },
                             "lease: histogram 2 channels");
    expectLeaseEncodeInvalid(validLease,
                             [](FrameLeaseV2& v) {
                                 HistogramV2 h(kHistogramChannelsV2,
                                               std::vector<std::int64_t>(256, 0));
                                 h[1][100] = -1;
                                 v.histogram = h;
                             },
                             "lease: negative histogram count");
    expectLeaseEncodeInvalid(validLease,
                             [](FrameLeaseV2& v) {
                                 HistogramV2 h(kHistogramChannelsV2,
                                               std::vector<std::int64_t>(256, 0));
                                 h[2][255] = kMax + 1;
                                 v.histogram = h;
                             },
                             "lease: unsafe histogram count");
    expectLeaseEncodeInvalid(validLease,
                             [](FrameLeaseV2& v) {
                                 HistogramV2 h(kHistogramChannelsV2,
                                               std::vector<std::int64_t>(255, 0));
                                 v.histogram = h;
                             },
                             "lease: histogram 255 bins");

    // std::invalid_argument diagnostics carry the decoder's path prefix.
    {
        RenderTerminalV2 value = validTerminal;
        value.sessionId.clear();
        bool pathOk = false;
        try {
            (void)encodeRenderTerminalV2(value);
        } catch (const std::invalid_argument& error) {
            const std::string message = error.what();
            pathOk = message.find("encodeRenderTerminalV2: render.terminal.sessionId:") !=
                     std::string::npos;
        } catch (...) {
        }
        CAPTRAW_CHECK(pathOk);
        FrameLeaseV2 lease = validLease;
        lease.rowBytes = 2561;
        pathOk = false;
        try {
            (void)encodeFrameLeaseV2(lease);
        } catch (const std::invalid_argument& error) {
            const std::string message = error.what();
            pathOk = message.find("encodeFrameLeaseV2: frame.lease.rowBytes:") !=
                     std::string::npos;
        } catch (...) {
        }
        CAPTRAW_CHECK(pathOk);
    }
}

// ---------------------------------------------------------------------------
// Large histogram sanity (3 x 256): encode/decode/roundtrip, no benchmark
// ---------------------------------------------------------------------------

void testHistogramScaleSanity() {
    for (int round = 0; round < 3; ++round) {
        RenderTerminalV2 value = expectTerminalValid(multiTerminalFixture());
        FrameLeaseV2& base = value.leases[0];
        HistogramV2 histogram(kHistogramChannelsV2, std::vector<std::int64_t>(256, 0));
        for (std::size_t channel = 0; channel < kHistogramChannelsV2; ++channel) {
            for (std::size_t bin = 0; bin < kHistogramBinsV2; ++bin) {
                histogram[channel][bin] =
                    (bin == 255) ? kMax
                                 : static_cast<std::int64_t>((channel * 256 + bin) * 1000 + round);
            }
        }
        base.histogram = histogram;
        const std::string encoded = encodeRenderTerminalV2(value);
        CAPTRAW_CHECK(isCompactSingleLine(encoded));
        CAPTRAW_CHECK(encoded.size() > 3 * 256 * 3);
        CAPTRAW_CHECK(encoded.find("\"histogram\"") != std::string::npos);
        const RenderTerminalV2 decoded = expectTerminalValid(json::parse(encoded));
        CAPTRAW_CHECK(sameTerminal(value, decoded));
        CAPTRAW_CHECK(decoded.leases.size() == 4);
        if (decoded.leases.size() == 4 && decoded.leases[0].histogram &&
            decoded.leases[0].histogram->size() == 3) {
            const HistogramV2& h = *decoded.leases[0].histogram;
            CAPTRAW_CHECK(h[0][0] == round);
            CAPTRAW_CHECK(h[0][255] == kMax);
            CAPTRAW_CHECK(h[1][255] == kMax);
            CAPTRAW_CHECK(h[2][0] == static_cast<std::int64_t>(2 * 256 * 1000 + round));
            CAPTRAW_CHECK(h[2][254] == static_cast<std::int64_t>((2 * 256 + 254) * 1000 + round));
            CAPTRAW_CHECK(h[2][255] == kMax);
        }
        CAPTRAW_CHECK(encodeRenderTerminalV2(decoded) == encoded);
    }
}

} // namespace

int main() {
    testConstantsAndWire();
    testProtocolExample();
    testMinimalTerminalAndExactEncoding();
    testRolesAndOptionalFields();
    testEnumsAndCompatibility();
    testLeaseShapeAndRequiredFields();
    testLeaseIdentifiersAndNumbers();
    testLeaseGeometryOverflow();
    testLeaseRoleSpecificFields();
    testHistogramValidation();
    testTerminalShapeAndRequiredFields();
    testTerminalIdentifiersAndNumbers();
    testTerminalRoleRules();
    testTerminalOptionalNumbers();
    testTerminalCurveHistogramAndTrace();
    testJsonParsingBoundaries();
    testEncodingRoundtripAndEscaping();
    testEncoderInvalidInputs();
    testHistogramScaleSanity();
    return captraw::rpc::test::summary("captraw_rpc_terminal_codec");
}
