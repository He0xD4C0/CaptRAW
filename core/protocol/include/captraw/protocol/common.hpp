// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#ifndef CAPTRAW_PROTOCOL_COMMON_HPP
#define CAPTRAW_PROTOCOL_COMMON_HPP

#include <cstdint>
#include <string_view>

namespace captraw::protocol {

// docs/PROTOCOL-V2.md (and packages/contracts/render-v2.ts): generation is a
// positive JavaScript safe integer, i.e. 1 .. 2^53 - 1. `std::int64_t` covers
// that range so negative values are rejected explicitly instead of wrapping.
inline constexpr std::int64_t kMaxGeneration = 9007199254740991LL;  // 2^53 - 1

// fit and detail are independent streams; the numeric values (0, 1) are used
// as indices by StreamWatermarkTable and are not a wire encoding.
enum class StreamKind : std::uint8_t { Fit = 0, Detail = 1 };

// FrameLeaseV2 roles. Only Mask may carry a maskId.
enum class LeaseRole : std::uint8_t {
    Base = 0,
    Mask = 1,
    Luminance = 2,
    Linear = 3
};

inline constexpr bool isValidGeneration(std::int64_t generation) noexcept {
    return generation > 0 && generation <= kMaxGeneration;
}

inline constexpr bool isValidStreamKind(StreamKind kind) noexcept {
    return kind == StreamKind::Fit || kind == StreamKind::Detail;
}

inline constexpr bool isValidLeaseRole(LeaseRole role) noexcept {
    return role == LeaseRole::Base || role == LeaseRole::Mask ||
           role == LeaseRole::Luminance || role == LeaseRole::Linear;
}

// An identifier (sessionId, maskId) is valid when it contains at least one
// non-whitespace byte. Only ASCII whitespace is treated as whitespace, matching
// the JSON contract's "trimmed length must be non-zero" rule for ASCII input.
// Values are opaque bytes: never trimmed, normalised or UTF-8 validated.
inline bool isValidIdentifier(std::string_view value) noexcept {
    for (const char ch : value) {
        if (ch != ' ' && ch != '\t' && ch != '\n' && ch != '\r' &&
            ch != '\f' && ch != '\v') {
            return true;
        }
    }
    return false;
}

}  // namespace captraw::protocol

#endif  // CAPTRAW_PROTOCOL_COMMON_HPP
