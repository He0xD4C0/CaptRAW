// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/rpc/json_codec.hpp"

#include "test_support.hpp"

#include <nlohmann/json.hpp>

#include <cstdio>
#include <string>
#include <variant>

namespace {

using captraw::rpc::CodecError;
using captraw::rpc::DecodedRequestV2;
using captraw::rpc::decodeRequestLine;
using captraw::rpc::encodeError;

const std::string kGoodAck =
    R"({"id":"a-1","method":"frame.ack","params":{"leaseId":"lease-1","sessionId":"s","generation":1}})";

void expectEncodableParseError(const std::string& line, const char* label) {
    const auto decoded = decodeRequestLine(line);
    const auto* error = std::get_if<CodecError>(&decoded);
    CAPTRAW_CHECK(error != nullptr);
    if (error == nullptr) {
        std::printf("  %s: expected CodecError\n", label);
        return;
    }
    CAPTRAW_CHECK(error->code == captraw::rpc::CodecErrorCode::ParseError);
    const std::string encoded = encodeError(*error);
    bool encodable = false;
    try {
        const auto envelope = nlohmann::json::parse(encoded);
        encodable = envelope.at("error").at("code") == "parse_error" &&
                    envelope.at("id").is_null();
    } catch (const std::exception&) {
        encodable = false;
    }
    CAPTRAW_CHECK(encodable);
    if (!encodable) {
        std::printf("  %s: error envelope was not encodable/parseable\n", label);
    }
}

void testMalformedBytesAndErrorEnvelope() {
    expectEncodableParseError(std::string(1, '\xFF'), "bare invalid byte");
    expectEncodableParseError(kGoodAck + "\xC2", "truncated UTF-8 after valid JSON");
    expectEncodableParseError(kGoodAck + "\xC2\xA0", "non-JSON whitespace after valid JSON");
    expectEncodableParseError(kGoodAck + " \xED\xA0\x80", "surrogate bytes after valid JSON");
    expectEncodableParseError(kGoodAck + " \xF0\x80\x80\x80",
                               "overlong four-byte UTF-8 after valid JSON");
    expectEncodableParseError(kGoodAck + " \xF4\x90\x80\x80",
                               "out-of-range four-byte UTF-8 after valid JSON");
}

void testNulAndBomAreRejected() {
    expectEncodableParseError(kGoodAck + std::string(1, '\0'), "trailing NUL");
    expectEncodableParseError(kGoodAck + std::string(1, '\0') + "garbage",
                               "NUL followed by garbage");
    expectEncodableParseError(kGoodAck + std::string(1, '\0') + kGoodAck,
                               "NUL followed by a second JSON value");
    expectEncodableParseError("\xEF\xBB\xBF" + kGoodAck, "leading UTF-8 BOM");
    expectEncodableParseError("\xEF\xBB\xBF", "BOM-only input");

    const auto valid = decodeRequestLine(kGoodAck);
    CAPTRAW_CHECK(std::holds_alternative<DecodedRequestV2>(valid));
}

void testDeepNestingIsRejectedBeforeParsing() {
    const std::string open(400, '[');
    const std::string close(400, ']');
    expectEncodableParseError(open + "0" + close, "400 nested arrays");
    expectEncodableParseError(std::string(10000, '[') + "0" + std::string(10000, ']') +
                                  "," + kGoodAck,
                              "pathological nested value followed by valid request");
}

} // namespace

int main() {
    testMalformedBytesAndErrorEnvelope();
    testNulAndBomAreRejected();
    testDeepNestingIsRejectedBeforeParsing();
    return captraw::rpc::test::summary("captraw_rpc_json_hardening");
}
