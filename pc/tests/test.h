// Minimal self-contained test harness (no external dependencies).
#pragma once

#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace tt {

struct Case {
    const char* name;
    std::function<void()> fn;
};

inline std::vector<Case>& registry() {
    static std::vector<Case> r;
    return r;
}
inline int& failures() {
    static int f = 0;
    return f;
}
inline bool& current_failed() {
    static bool b = false;
    return b;
}

struct Reg {
    Reg(const char* n, std::function<void()> f) { registry().push_back({n, std::move(f)}); }
};

inline void fail(const char* file, int line, const std::string& msg) {
    std::printf("    %s:%d: %s\n", file, line, msg.c_str());
    current_failed() = true;
}

}  // namespace tt

#define TT_CAT2(a, b) a##b
#define TT_CAT(a, b) TT_CAT2(a, b)
#define TEST(name)                                                    \
    static void TT_CAT(tt_fn_, __LINE__)();                           \
    static ::tt::Reg TT_CAT(tt_reg_, __LINE__)(name, TT_CAT(tt_fn_, __LINE__)); \
    static void TT_CAT(tt_fn_, __LINE__)()

#define CHECK(cond)                                                   \
    do {                                                              \
        if (!(cond)) ::tt::fail(__FILE__, __LINE__, "CHECK(" #cond ")"); \
    } while (0)

#define CHECK_EQ(a, b)                                                                     \
    do {                                                                                   \
        auto&& _a = (a);                                                                   \
        auto&& _b = (b);                                                                   \
        if (!(_a == _b))                                                                   \
            ::tt::fail(__FILE__, __LINE__, "CHECK_EQ(" #a ", " #b ") failed");             \
    } while (0)

#define CHECK_NEAR(a, b, eps)                                                              \
    do {                                                                                   \
        double _a = double(a), _b = double(b);                                             \
        if (std::fabs(_a - _b) > (eps)) {                                                  \
            char _m[256];                                                                  \
            std::snprintf(_m, sizeof _m, "CHECK_NEAR(" #a ", " #b "): %g vs %g", _a, _b);  \
            ::tt::fail(__FILE__, __LINE__, _m);                                            \
        }                                                                                  \
    } while (0)

#define REQUIRE(cond)                                                 \
    do {                                                              \
        if (!(cond)) {                                                \
            ::tt::fail(__FILE__, __LINE__, "REQUIRE(" #cond ")");     \
            return;                                                   \
        }                                                             \
    } while (0)
