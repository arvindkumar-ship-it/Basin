#include <cstring>

#include "test.h"

// Usage: basin_tests [substring]   runs the tests whose name contains it.
int main(int argc, char** argv) {
  const char* filter = argc > 1 ? argv[1] : "";
  int ran = 0;
  int failed_cases = 0;
  for (const testing::Case& test : testing::cases()) {
    if (std::strstr(test.name, filter) == nullptr) continue;
    const int before = testing::failures();
    std::printf("%s\n", test.name);
    std::fflush(stdout);
    test.body();
    ++ran;
    if (testing::failures() != before) ++failed_cases;
  }
  std::printf("\n%d tests, %d failed\n", ran, failed_cases);
  return failed_cases == 0 ? 0 : 1;
}
