// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#ifndef CAPTRAW_PROTOCOL_TEST_SUPPORT_HPP
#define CAPTRAW_PROTOCOL_TEST_SUPPORT_HPP

#include <cstdio>

namespace captraw::protocol::test {

inline int checks = 0;
inline int failures = 0;

inline void check(bool condition, const char* expression, const char* file, int line) {
    ++checks;
    if (!condition) {
        ++failures;
        std::printf("FAIL %s:%d: %s\n", file, line, expression);
    }
}

inline int summary(const char* suite) {
    std::printf("%s: %d checks, %d failures\n", suite, checks, failures);
    return failures == 0 ? 0 : 1;
}

}  // namespace captraw::protocol::test

#define CAPTRAW_CHECK(condition) \
    ::captraw::protocol::test::check((condition), #condition, __FILE__, __LINE__)

#endif  // CAPTRAW_PROTOCOL_TEST_SUPPORT_HPP
