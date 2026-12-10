#pragma once

// A test framework small enough to read in a minute. TEST(name) registers
// a function; CHECK records a failure and carries on, so one run reports
// everything that is wrong.

#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace testing {

struct Case {
  const char* name;
  std::function<void()> body;
};

inline std::vector<Case>& cases() {
  static std::vector<Case> all;
  return all;
}

inline int& failures() {
  static int count = 0;
  return count;
}

struct Registrar {
  Registrar(const char* name, std::function<void()> body) { cases().push_back({name, std::move(body)}); }
};

inline void fail(const char* file, int line, const std::string& what) {
  ++failures();
  std::printf("    %s:%d: %s\n", file, line, what.c_str());
}

}  // namespace testing

#define TEST(name)                                                  \
  static void test_##name();                                        \
  static const testing::Registrar registrar_##name(#name, test_##name); \
  static void test_##name()

#define CHECK(condition)                                                   \
  do {                                                                     \
    if (!(condition)) testing::fail(__FILE__, __LINE__, "CHECK(" #condition ") failed"); \
  } while (false)

#define CHECK_EQ(actual, expected)                                                         \
  do {                                                                                     \
    const auto actual_value = (actual);                                                    \
    const auto expected_value = (expected);                                                \
    if (!(actual_value == expected_value)) {                                               \
      testing::fail(__FILE__, __LINE__,                                                    \
                    std::string(#actual " == " #expected ": got ") + std::to_string(actual_value) + \
                        ", expected " + std::to_string(expected_value));                   \
    }                                                                                      \
  } while (false)

#define CHECK_NEAR(actual, expected, tolerance)                                            \
  do {                                                                                     \
    const double actual_value = static_cast<double>(actual);                               \
    const double expected_value = static_cast<double>(expected);                           \
    const double difference = actual_value > expected_value ? actual_value - expected_value \
                                                            : expected_value - actual_value; \
    if (!(difference <= static_cast<double>(tolerance))) {                                 \
      testing::fail(__FILE__, __LINE__,                                                    \
                    std::string(#actual ": got ") + std::to_string(actual_value) + ", expected " + \
                        std::to_string(expected_value) + " +/- " + std::to_string(static_cast<double>(tolerance))); \
    }                                                                                      \
  } while (false)
