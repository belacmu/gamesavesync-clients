// Tiny test helper: no framework needed.
#pragma once
#include <cstdio>
#include <string>

namespace gsstest
{
    inline int &failures() { static int count = 0; return count; }
    inline int &checks() { static int count = 0; return count; }
}

#define CHECK(condition)                                                                         \
    do {                                                                                         \
        ++gsstest::checks();                                                                     \
        if (!(condition)) { ++gsstest::failures(); std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #condition); } \
    } while (0)

#define CHECK_EQ(actual, expected)                                                               \
    do {                                                                                         \
        ++gsstest::checks();                                                                     \
        const auto a_ = (actual); const auto e_ = (expected);                                    \
        if (!(a_ == e_)) { ++gsstest::failures(); std::printf("  FAIL %s:%d  %s == %s\n", __FILE__, __LINE__, #actual, #expected); } \
    } while (0)
