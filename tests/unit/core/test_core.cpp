#include "vi/core/json.h"
#include "vi/core/test.h"
#include "vi/core/timer.h"

VI_TEST(json_object_roundtrip_shape) {
  vi::json::Value v;
  v["name"] = "Arc 140V";
  v["uma"] = true;
  v["xe_cores"] = 8;
  v["list"].push(1);
  v["list"].push("two");
  VI_CHECK_EQ(v.dump(0), std::string(R"({"name":"Arc 140V","uma":true,"xe_cores":8,"list":[1,"two"]})"));
}

VI_TEST(json_escaping) {
  VI_CHECK_EQ(vi::json::escape("a\"b\\c\n\x01"), std::string("a\\\"b\\\\c\\n\\u0001"));
}

VI_TEST(json_nonfinite_is_null) {
  vi::json::Value v;
  v["x"] = 1.0 / 0.0 * 0.0;
  VI_CHECK_EQ(v.dump(0), std::string(R"({"x":null})"));
}

VI_TEST(timer_monotonic) {
  vi::Stopwatch sw;
  volatile int sink = 0;
  for (int i = 0; i < 100000; ++i) sink = sink + i;
  VI_CHECK(sw.elapsed_ns() > 0.0);
  VI_CHECK(vi::qpc_frequency() > 0);
}
