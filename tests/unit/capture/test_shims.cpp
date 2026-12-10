// test_capture_shims: the PresentMon shims of src/capture/pm_shim (our own code overlaid into the staged subset).
// pmlog_* chains in every form the vendored subset uses compile and emit nothing by default; an installed sink
// receives entries; Except<T> can be thrown and caught; ReportException; ToNarrow; the trivial PrecisionWaiter.
#include <atomic>
#include <cstdint>
#include <format>
#include <stdexcept>
#include <string>

#include "IntelPresentMon/CommonUtilities/Exception.h"
#include "IntelPresentMon/CommonUtilities/PrecisionWaiter.h"
#include "IntelPresentMon/CommonUtilities/log/Log.h"
#include "IntelPresentMon/CommonUtilities/str/String.h"
#include "vi/core/test.h"

PM_DEFINE_EX(ShimTestError);
PM_DEFINE_EX_FROM(ShimTestError, ShimDerivedError);

namespace {

namespace plog = pmon::util::log;

std::atomic<int> g_sink_calls{0};
std::string g_last_text;  // written only by the test thread through the sink
plog::Level g_last_level = plog::Level::None;

void counting_sink(plog::Level level, const char*, int, const std::string& text) noexcept {
  g_sink_calls.fetch_add(1);
  g_last_level = level;
  try {
    g_last_text = text;
  } catch (...) {
  }
}

}  // namespace

VI_TEST(shim_pmlog_chains_emit_nothing_by_default) {
  VI_REQUIRE(plog::GetSink() == nullptr);
  const uint64_t before = plog::EmittedCount();
  const uint32_t pid = 42;
  const uint64_t start_qpc = 1234;
  // Forms used by InterPresentActivity.cpp, Qpc.cpp, TraceLogging.cpp, PresentMonTraceConsumer.cpp,
  // PresentMonTraceSession.cpp and Debug.hpp (DebugAssert in NDEBUG builds).
  pmlog_warn("Inter-present activity start while same activity id is already in flight")
      .pmwatch(pid)
      .pmwatch((uint32_t)7)
      .pmwatch(start_qpc);
  pmlog_error("qpc failed").hr().first(20);
  pmlog_warn("Failure when calling TdhGetEventInformation").hr(0x80004005L);
  pmlog_dbg("Failed to decode trace logging event");
  pmlog_info("Received init event: " + pmon::util::str::ToNarrow(std::wstring(L"name")));
  pmlog_(plog::Level::Debug).note(std::format("ETW event latency stats [{} events]", 3));
  pmlog_error(pmon::util::ReportException());
  const bool condition = false;
  const bool assert_result = !!(condition) || pmlog_warn("PresentData Assert Failed: condition");
  VI_CHECK(!assert_result);
  // ETW latency statistics stay off (PresentMonTraceSession.cpp enables them at Debug or more verbose).
  VI_CHECK(plog::GlobalPolicy::Get().GetLogLevel() < plog::Level::Debug);
  VI_CHECK_EQ(plog::EmittedCount(), before);
}

VI_TEST(shim_pmlog_sink_receives_entries) {
  g_sink_calls = 0;
  plog::SetSink(&counting_sink, plog::Level::Warning);
  const uint32_t pid = 42;
  pmlog_warn("hello").pmwatch(pid);
  VI_CHECK_EQ(g_sink_calls.load(), 1);
  VI_CHECK(g_last_level == plog::Level::Warning);
  VI_CHECK(g_last_text.find("hello") != std::string::npos);
  VI_CHECK(g_last_text.find("pid=42") != std::string::npos);
  pmlog_dbg("filtered: more verbose than the sink level");
  VI_CHECK_EQ(g_sink_calls.load(), 1);
  pmlog_error("error passes");
  VI_CHECK_EQ(g_sink_calls.load(), 2);
  VI_CHECK(g_last_level == plog::Level::Error);
  plog::SetSink(nullptr);
  pmlog_error("no sink any more");
  VI_CHECK_EQ(g_sink_calls.load(), 2);
  VI_CHECK(plog::GetSink() == nullptr);
}

VI_TEST(shim_except_throw_and_catch) {
  bool caught = false;
  try {
    throw pmon::util::Except<ShimTestError>("boom");
  } catch (const ShimTestError& e) {
    caught = true;
    VI_CHECK_EQ(std::string(e.what()), std::string("boom"));
    VI_CHECK_EQ(e.GetNote(), std::string("boom"));
  }
  VI_CHECK(caught);

  caught = false;
  try {
    throw pmon::util::Except<ShimDerivedError>("derived");
  } catch (const pmon::util::Exception& e) {
    caught = true;
    VI_CHECK_EQ(std::string(e.what()), std::string("derived"));
  }
  VI_CHECK(caught);

  caught = false;
  try {
    throw pmon::util::Except<ShimTestError>("as std");
  } catch (const std::exception& e) {
    caught = true;
    VI_CHECK_EQ(std::string(e.what()), std::string("as std"));
  }
  VI_CHECK(caught);

  try {
    throw std::runtime_error("runtime");
  } catch (...) {
    VI_CHECK_EQ(pmon::util::ReportException(), std::string("runtime"));
    VI_CHECK_EQ(pmon::util::ReportException("context"), std::string("context: runtime"));
  }
  try {
    throw 5;
  } catch (...) {
    VI_CHECK_EQ(pmon::util::ReportException(), std::string("non-std exception"));
  }
  VI_CHECK_EQ(pmon::util::ReportException(), std::string("no exception in flight"));

  bool after = false;
  pmquell(throw std::runtime_error("quelled"));
  after = true;
  VI_CHECK(after);
}

VI_TEST(shim_to_narrow_utf8) {
  using pmon::util::str::ToNarrow;
  VI_CHECK_EQ(ToNarrow(std::wstring(L"dwm.exe")), std::string("dwm.exe"));
  VI_CHECK_EQ(ToNarrow(std::wstring()), std::string());
  VI_CHECK_EQ(ToNarrow(static_cast<const wchar_t*>(nullptr)), std::string());
  VI_CHECK_EQ(ToNarrow(std::wstring(L"\u00e9")), std::string("\xC3\xA9"));          // 2-byte form
  VI_CHECK_EQ(ToNarrow(std::wstring(L"\u20ac")), std::string("\xE2\x82\xAC"));      // 3-byte form
  VI_CHECK_EQ(ToNarrow(std::wstring(L"\xD83D\xDE00")), std::string("\xF0\x9F\x98\x80"));  // surrogate pair
  VI_CHECK_EQ(ToNarrow(std::wstring(L"a\xD800" L"b")), std::string("a\xEF\xBF\xBD" "b"));  // lone high
  VI_CHECK_EQ(ToNarrow(std::wstring(L"\xDC00")), std::string("\xEF\xBF\xBD"));             // lone low
}

VI_TEST(shim_precision_waiter_is_trivial) {
  pmon::util::PrecisionWaiter waiter{0.000'5};
  VI_CHECK_EQ(waiter.DefaultWaitBuffer(), 0.0005);
  VI_CHECK_EQ(waiter.Wait(0.0), 0.0);
  VI_CHECK_EQ(waiter.Wait(-1.0), 0.0);
  VI_CHECK_EQ(waiter.Wait(0.001), 0.0);
  VI_CHECK_EQ(waiter.WaitWithBuffer(0.0, 0.1), 0.0);
}
