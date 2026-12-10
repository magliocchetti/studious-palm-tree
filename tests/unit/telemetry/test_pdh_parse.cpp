// PDH instance-name parsers and the Task-Manager GPU aggregation, on synthetic names in the format observed with
// typeperf on build 26340 ("pid_<P>_luid_0x<H>_0x<L>_phys_<n>_eng_<n>_engtype_<T>"), then on the REAL instance
// names this machine reports right now (unelevated PDH), and the live PdhSource channel layout. Structure only: no
// counter value is asserted beyond what is certain (finite, the target pid echoed back).
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "vi/core/test.h"
#include "vi/core/win.h"
#include "vi/runtime/topology.h"
#include "vi/telemetry/sources.h"

using namespace vi::telemetry;
using namespace vi::telemetry::pdh;

namespace {

// Instance names PDH reports for a wildcard counter path (English name, two collects so rate counters format).
// `present` is false when the counter set does not exist on this machine.
std::vector<std::string> live_instances(const wchar_t* path, bool& present) {
  std::vector<std::string> out;
  present = false;
  PDH_HQUERY q = nullptr;
  if (PdhOpenQueryW(nullptr, 0, &q) != ERROR_SUCCESS) return out;
  PDH_HCOUNTER c = nullptr;
  if (PdhAddEnglishCounterW(q, path, 0, &c) == ERROR_SUCCESS && PdhCollectQueryData(q) == ERROR_SUCCESS) {
    present = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    if (PdhCollectQueryData(q) == ERROR_SUCCESS) {
      constexpr DWORD fmt = PDH_FMT_DOUBLE | PDH_FMT_NOCAP100;
      for (int attempt = 0; attempt < 4; ++attempt) {
        DWORD bytes = 0, count = 0;
        PDH_STATUS st = PdhGetFormattedCounterArrayW(c, fmt, &bytes, &count, nullptr);
        if (st != static_cast<PDH_STATUS>(PDH_MORE_DATA) || bytes == 0) break;
        std::vector<uint64_t> buf((bytes + sizeof(uint64_t) - 1) / sizeof(uint64_t));
        bytes = static_cast<DWORD>(buf.size() * sizeof(uint64_t));
        auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data());
        st = PdhGetFormattedCounterArrayW(c, fmt, &bytes, &count, items);
        if (st == static_cast<PDH_STATUS>(PDH_MORE_DATA)) continue;  // instance set grew between the two calls
        if (st == ERROR_SUCCESS)
          for (DWORD i = 0; i < count; ++i) out.push_back(vi::to_utf8(items[i].szName));
        break;
      }
    }
  }
  PdhCloseQuery(q);
  return out;
}

bool is_total(std::string_view n) { return n == "_Total" || n.ends_with(",_Total"); }

size_t channel(const SourceInfo& info, std::string_view name) {
  for (size_t i = 0; i < info.channels.size(); ++i)
    if (info.channels[i] == name) return i;
  return info.channels.size();
}

}  // namespace

VI_TEST(pdh_gpu_engine_instance_parses) {
  const auto e = parse_gpu_engine_instance("pid_1234_luid_0x00000000_0x0000FE9E_phys_0_eng_0_engtype_3D");
  VI_REQUIRE(e.has_value());
  VI_CHECK_EQ(e->pid, 1234u);
  VI_CHECK_EQ(e->luid.high, 0);
  VI_CHECK_EQ(e->luid.low, 0xFE9Eu);
  VI_CHECK_EQ(e->phys, 0u);
  VI_CHECK_EQ(e->eng, 0u);
  VI_CHECK_EQ(e->engtype, std::string("3D"));

  const auto v = parse_gpu_engine_instance("pid_4_luid_0x00000001_0xfffffffe_phys_1_eng_13_engtype_VideoDecode");
  VI_REQUIRE(v.has_value());
  VI_CHECK_EQ(v->luid.high, 1);
  VI_CHECK_EQ(v->luid.low, 0xFFFFFFFEu);
  VI_CHECK_EQ(v->phys, 1u);
  VI_CHECK_EQ(v->eng, 13u);
  VI_CHECK_EQ(v->engtype, std::string("VideoDecode"));

  // A negative HighPart is printed as its 32-bit pattern.
  const auto n = parse_gpu_engine_instance("pid_7_luid_0xFFFFFFFF_0x00000010_phys_0_eng_2_engtype_");
  VI_REQUIRE(n.has_value());
  VI_CHECK_EQ(n->luid.high, -1);
  VI_CHECK(n->engtype.empty());
}

VI_TEST(pdh_gpu_engine_instance_rejects_malformed) {
  for (const char* bad : {"", "_Total", "pid_x_luid_0x0_0x0_phys_0_eng_0_engtype_3D",
                          "pid_1_luid_0x00000000_0x0000FE9E_phys_0_eng_0",            // no engtype
                          "pid_1_luid_00000000_0x0000FE9E_phys_0_eng_0_engtype_3D",   // missing 0x
                          "pid_1_luid_0x000000000_0x0000FE9E_phys_0_eng_0_engtype_3D", // 9 hex digits
                          "pid_99999999999_luid_0x0_0x0_phys_0_eng_0_engtype_3D",     // pid overflow
                          "pid__luid_0x0_0x0_phys_0_eng_0_engtype_3D", "pid_1_luid_0xG_0x0_phys_0_eng_0_engtype_3D"})
    VI_CHECK(!parse_gpu_engine_instance(bad).has_value());
}

VI_TEST(pdh_memory_and_processor_instances) {
  const auto p = parse_gpu_process_memory_instance("pid_9000_luid_0x00000000_0x0000FE9E_phys_0");
  VI_REQUIRE(p.has_value());
  VI_CHECK_EQ(p->pid, 9000u);
  VI_CHECK_EQ(p->luid.low, 0xFE9Eu);
  VI_CHECK(!parse_gpu_process_memory_instance("pid_9000_luid_0x00000000_0x0000FE9E_phys_0_extra").has_value());
  VI_CHECK(!parse_gpu_process_memory_instance("luid_0x00000000_0x0000FE9E_phys_0").has_value());

  const auto a = parse_gpu_adapter_memory_instance("luid_0x00000000_0x00010C0D_phys_0");
  VI_REQUIRE(a.has_value());
  VI_CHECK_EQ(a->luid.low, 0x10C0Du);
  VI_CHECK(!parse_gpu_adapter_memory_instance("luid_0x00000000_0x00010C0D").has_value());

  const auto c = parse_processor_instance("0,3");
  VI_REQUIRE(c.has_value());
  VI_CHECK_EQ(c->group, 0);
  VI_CHECK_EQ(c->number, 3);
  VI_REQUIRE(parse_processor_instance("1,255").has_value());
  for (const char* bad : {"_Total", "0,_Total", "0,256", "65536,0", "0", "0,", ",1", "0,1 ", "a,b"})
    VI_CHECK(!parse_processor_instance(bad).has_value());
}

VI_TEST(pdh_luid_spelling_round_trips) {
  const Luid l{0x0000FE9Eu, 0};
  VI_CHECK_EQ(to_string(l), std::string("0x00000000_0x0000FE9E"));
  const auto a = parse_gpu_adapter_memory_instance("luid_" + to_string(l) + "_phys_0");
  VI_REQUIRE(a.has_value());
  VI_CHECK(a->luid == l);
  const Luid neg{0x10u, -2};
  const auto b = parse_gpu_adapter_memory_instance("luid_" + to_string(neg) + "_phys_0");
  VI_REQUIRE(b.has_value());
  VI_CHECK(b->luid == neg);
}

VI_TEST(pdh_gpu_aggregation_follows_task_manager) {
  const Luid arc{0xFE9Eu, 0}, other{0x10B89u, 0};
  const auto eng = [](uint32_t pid, Luid l, uint32_t e, const char* type, double pct) {
    EngineUtil u;
    u.inst.pid = pid;
    u.inst.luid = l;
    u.inst.phys = 0;
    u.inst.eng = e;
    u.inst.engtype = type;
    u.pct = pct;
    return u;
  };
  const std::vector<EngineUtil> items = {
      eng(100, arc, 0, "3D", 30.0),        // 3D engine 0: 30 + 25 = 55 over two processes
      eng(200, arc, 0, "3D", 25.0),
      eng(100, arc, 1, "Copy", 60.0),      // Copy engine: 60 -> the busiest overall
      eng(200, arc, 2, "VideoDecode", 5.0),
      eng(100, other, 0, "3D", 99.0),      // another adapter: ignored
      eng(300, arc, 3, "3D", std::nan("")),  // ignored
      eng(300, arc, 4, "3D", -1.0),          // ignored
  };
  const auto all = aggregate_gpu_engines(items, arc, std::nullopt);
  VI_CHECK_EQ(all.engines, 3u);
  VI_CHECK_EQ(all.busiest_pct, 60.0);
  VI_CHECK_EQ(all.busiest_3d_pct, 55.0);
  VI_CHECK(std::isnan(all.target_busiest_pct));
  VI_CHECK(std::isnan(all.target_3d_pct));

  const auto t = aggregate_gpu_engines(items, arc, 200u);
  VI_CHECK_EQ(t.target_busiest_pct, 25.0);
  VI_CHECK_EQ(t.target_3d_pct, 25.0);
  const auto none = aggregate_gpu_engines(items, Luid{0x1234u, 0}, 100u);
  VI_CHECK_EQ(none.engines, 0u);
  VI_CHECK(std::isnan(none.busiest_pct));
}

VI_TEST(pdh_real_instance_names_parse) {
  const auto adapter = default_adapter_luid();
  VI_REQUIRE(adapter.has_value());
  bool present = false;

  // Processor Information: one "<group>,<number>" instance per logical processor, plus the totals.
  const auto cpu = live_instances(L"\\Processor Information(*)\\% Processor Performance", present);
  VI_REQUIRE(present);
  size_t lps = 0;
  for (const auto& n : cpu) {
    if (is_total(n)) continue;
    if (parse_processor_instance(n)) ++lps;
    else vi::test::report_failure(__FILE__, __LINE__, "Processor Information instance did not parse: " + n);
  }
  std::printf("    Processor Information: %zu instances, %zu logical processors\n", cpu.size(), lps);
  VI_CHECK_EQ(lps, vi::runtime::system_topology().logical_processor_count());

  // GPU Engine: every instance parses; the default adapter (resolved via DXGI, never hard-coded) owns some.
  const auto eng = live_instances(L"\\GPU Engine(*)\\Utilization Percentage", present);
  VI_REQUIRE(present);
  size_t ours = 0;
  for (const auto& n : eng) {
    const auto e = parse_gpu_engine_instance(n);
    if (!e) {
      if (!is_total(n)) vi::test::report_failure(__FILE__, __LINE__, "GPU Engine instance did not parse: " + n);
      continue;
    }
    ours += e->luid == *adapter;
  }
  std::printf("    GPU Engine: %zu instances, %zu on adapter %s\n", eng.size(), ours, to_string(*adapter).c_str());
  VI_CHECK(ours > 0);  // the desktop compositor alone keeps engines of the display adapter listed

  const auto proc_mem = live_instances(L"\\GPU Process Memory(*)\\Shared Usage", present);
  VI_REQUIRE(present);
  for (const auto& n : proc_mem)
    if (!is_total(n) && !parse_gpu_process_memory_instance(n))
      vi::test::report_failure(__FILE__, __LINE__, "GPU Process Memory instance did not parse: " + n);

  const auto ad_mem = live_instances(L"\\GPU Adapter Memory(*)\\Shared Usage", present);
  VI_REQUIRE(present);
  size_t ad_ours = 0;
  for (const auto& n : ad_mem) {
    const auto a = parse_gpu_adapter_memory_instance(n);
    if (!a) {
      if (!is_total(n)) vi::test::report_failure(__FILE__, __LINE__, "GPU Adapter Memory instance did not parse: " + n);
      continue;
    }
    ad_ours += a->luid == *adapter;
  }
  std::printf("    GPU Process Memory: %zu instances; GPU Adapter Memory: %zu instances (%zu on the adapter)\n",
              proc_mem.size(), ad_mem.size(), ad_ours);
  VI_CHECK(ad_ours > 0);
}

VI_TEST(pdh_live_source_channel_layout) {
  std::atomic<uint32_t> target{GetCurrentProcessId()};
  auto src = make_pdh_source(default_adapter_luid(), &target);
  const SourceInfo info = src->open();
  if (!info.available) std::printf("    unavailable: %s\n", info.reason.c_str());
  VI_REQUIRE(info.available);
  std::printf("    %s\n", info.version.c_str());
  const size_t nlp = vi::runtime::system_topology().logical_processor_count();
  constexpr size_t kTail = 11;  // gpu.*, target.*, adapter.*, thermal.* (sources.h)
  VI_CHECK_EQ(info.channels.size(), nlp * std::size(kCpuFields) + kTail);
  for (const char* c : {kGpuBusiestPct, kGpu3dPct, kTargetPid, kTargetBusiestPct, kTarget3dPct, kTargetSharedBytes,
                        kTargetLocalBytes, kAdapterSharedBytes, kThermalMinPassiveLimitPct, kThermalThrottleReasons,
                        kThermalZones})
    VI_CHECK(channel(info, c) < info.channels.size());
  std::vector<RawSample> s(2);
  for (size_t i = 0; i < s.size(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(150));  // rate counters need an interval since the last collect
    VI_REQUIRE(src->sample(s[i]));
    VI_REQUIRE(s[i].values.size() == info.channels.size());
  }
  src->close();
  VI_CHECK(s[1].qpc > s[0].qpc);
  VI_CHECK_EQ(s[1].values[channel(info, kTargetPid)], static_cast<double>(GetCurrentProcessId()));
  // Every logical processor of the OS topology has a channel block; at least one LP reports finite values.
  size_t finite_lps = 0;
  for (size_t lp = 0; lp < nlp; ++lp) {
    const double f = s[1].values[lp * std::size(kCpuFields) + 0], p = s[1].values[lp * std::size(kCpuFields) + 1];
    if (lp == 0)
      std::printf("    %s=%g %s=%g\n", info.channels[0].c_str(), f, info.channels[1].c_str(), p);
    finite_lps += std::isfinite(f) && std::isfinite(p);
  }
  VI_CHECK(finite_lps > 0);
  std::printf("    gpu busiest engine %g %%, thermal zones %g, min passive limit %g %%\n",
              s[1].values[channel(info, kGpuBusiestPct)], s[1].values[channel(info, kThermalZones)],
              s[1].values[channel(info, kThermalMinPassiveLimitPct)]);
  VI_CHECK(std::isfinite(s[1].values[channel(info, kGpuBusiestPct)]));  // engines of the adapter exist (see above)
}
