#pragma once
// Tiny self-contained unit test framework (no third-party supply chain).
//   VI_TEST(suite_name) { VI_CHECK(x == 1); VI_CHECK_EQ(a, b); VI_REQUIRE(ptr); }
// Each test binary links vi_test_main; `exe --list` lists tests, `exe <substring>` filters.
// A test that cannot run on this machine (e.g. no D3D12 device) may call VI_SKIP("reason").
#include <cstdio>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace vi::test {

struct Failure {};
struct Skip {
  std::string reason;
};

struct Case {
  const char* name;
  const char* file;
  int line;
  std::function<void()> fn;
};

std::vector<Case>& registry();
void report_failure(const char* file, int line, const std::string& msg);
int current_failures_value();  // thread-safe read
void reset_failures();

struct Registrar {
  Registrar(const char* name, const char* file, int line, std::function<void()> fn) {
    registry().push_back({name, file, line, std::move(fn)});
  }
};

template <class A, class B>
std::string describe(const A& a, const B& b) {
  std::ostringstream os;
  if constexpr (requires { os << a; os << b; }) {
    os << "lhs=" << a << " rhs=" << b;
  } else {
    os << "(values not printable)";
  }
  return os.str();
}

}  // namespace vi::test

#define VI_TEST_CAT2(a, b) a##b
#define VI_TEST_CAT(a, b) VI_TEST_CAT2(a, b)
#define VI_TEST(name)                                                                            \
  static void VI_TEST_CAT(vi_test_fn_, name)();                                                  \
  static ::vi::test::Registrar VI_TEST_CAT(vi_test_reg_, name){#name, __FILE__, __LINE__,         \
                                                               &VI_TEST_CAT(vi_test_fn_, name)}; \
  static void VI_TEST_CAT(vi_test_fn_, name)()

#define VI_CHECK(cond)                                                     \
  do {                                                                     \
    if (!(cond)) ::vi::test::report_failure(__FILE__, __LINE__, #cond);    \
  } while (0)

#define VI_CHECK_EQ(a, b)                                                                     \
  do {                                                                                        \
    const auto& vi_a_ = (a);                                                                  \
    const auto& vi_b_ = (b);                                                                  \
    if (!(vi_a_ == vi_b_))                                                                    \
      ::vi::test::report_failure(__FILE__, __LINE__,                                          \
                                 std::string(#a " == " #b "  ") + ::vi::test::describe(vi_a_, vi_b_)); \
  } while (0)

#define VI_REQUIRE(cond)                                                    \
  do {                                                                      \
    if (!(cond)) {                                                          \
      ::vi::test::report_failure(__FILE__, __LINE__, "REQUIRE " #cond);     \
      throw ::vi::test::Failure{};                                          \
    }                                                                       \
  } while (0)

#define VI_SKIP(reason) throw ::vi::test::Skip { reason }
