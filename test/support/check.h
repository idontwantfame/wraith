// check.h — the assertion used by the host suites. Prints "FAIL <file>:<line>"
// (what test_custom_runner.py looks for) and counts, so one run shows every
// failed check.
#pragma once

#include <cstdio>

inline int g_failures = 0;

#define CHECK(cond)                                               \
  do {                                                            \
    if (!(cond)) {                                                \
      std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
      ++g_failures;                                               \
    }                                                             \
  } while (0)

// Call at the end of main(): prints the verdict and returns the exit code.
inline int finishSuite(const char* what) {
  if (g_failures == 0) {
    std::printf("OK: all %s tests passed\n", what);
    return 0;
  }
  std::printf("%d assertion(s) failed\n", g_failures);
  return 1;
}
