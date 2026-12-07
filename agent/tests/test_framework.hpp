#pragma once

#include <cmath>
#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace petit::test {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

struct Registrar {
    Registrar(std::string name, std::function<void()> fn) {
        registry().push_back({std::move(name), std::move(fn)});
    }
};

class AssertionFailure : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

inline void fail(const char* file, int line, const std::string& msg) {
    std::ostringstream oss;
    oss << file << ":" << line << ": " << msg;
    throw AssertionFailure(oss.str());
}

} // namespace petit::test

#define PETIT_TEST(name)                                                              \
    static void petit_test_fn_##name();                                               \
    static ::petit::test::Registrar petit_test_reg_##name(#name, petit_test_fn_##name); \
    static void petit_test_fn_##name()

#define EXPECT_TRUE(cond)                                                             \
    do {                                                                              \
        if (!(cond)) {                                                                \
            ::petit::test::fail(__FILE__, __LINE__, std::string("EXPECT_TRUE failed: ") + #cond); \
        }                                                                             \
    } while (0)

#define EXPECT_FALSE(cond) EXPECT_TRUE(!(cond))

#define EXPECT_EQ(a, b)                                                               \
    do {                                                                              \
        const auto _va = (a);                                                         \
        const auto _vb = (b);                                                         \
        if (!(_va == _vb)) {                                                          \
            std::ostringstream _oss;                                                  \
            _oss << "EXPECT_EQ failed: " << #a << " vs " << #b;                       \
            ::petit::test::fail(__FILE__, __LINE__, _oss.str());                      \
        }                                                                             \
    } while (0)

#define EXPECT_NEAR(a, b, eps)                                                        \
    do {                                                                              \
        const double _va = static_cast<double>(a);                                    \
        const double _vb = static_cast<double>(b);                                    \
        const double _ve = static_cast<double>(eps);                                  \
        if (std::abs(_va - _vb) > _ve) {                                              \
            std::ostringstream _oss;                                                  \
            _oss << "EXPECT_NEAR failed: " << #a << "=" << _va                        \
                 << " vs " << #b << "=" << _vb << " (eps=" << _ve << ")";             \
            ::petit::test::fail(__FILE__, __LINE__, _oss.str());                      \
        }                                                                             \
    } while (0)
