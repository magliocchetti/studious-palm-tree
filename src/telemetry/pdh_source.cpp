// PdhSource: performance counters (per-LP frequency / performance / limits, GPU engine utilisation, GPU memory,
// thermal-zone throttle state), unelevated. One query, English counter paths (PdhAddEnglishCounterW is
// locale-independent), one priming collect, then PdhGetFormattedCounterArrayW per counter at every sample.
// Counter sets verified with typeperf on build 26340 (research). Measured collection cost: ~1.3 ms for the CPU
// counters and ~0.9 ms for all ~760 GPU Engine instances (max spikes ~31 ms), hence 10 Hz on its own thread.
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <iterator>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "internal.h"
#include "vi/core/timer.h"
#include "vi/runtime/topology.h"
#include "vi/telemetry/sources.h"

namespace vi::telemetry {
namespace pdh {

namespace {

// Consumes `lit` at the front of `s`.
bool eat(std::string_view& s, std::string_view lit) {
  if (s.substr(0, lit.size()) != lit) return false;
  s.remove_prefix(lit.size());
  return true;
}

// Decimal digits (at least one) into an unsigned integer that must fit `max`.
template <class T>
bool eat_dec(std::string_view& s, T& out, uint64_t max) {
  size_t n = 0;
  while (n < s.size() && s[n] >= '0' && s[n] <= '9') ++n;
  if (n == 0) return false;
  uint64_t v = 0;
  const auto r = std::from_chars(s.data(), s.data() + n, v, 10);
  if (r.ec != std::errc() || v > max) return false;
  out = static_cast<T>(v);
  s.remove_prefix(n);
  return true;
}

// "0x" followed by 1..8 hex digits.
bool eat_hex32(std::string_view& s, uint32_t& out) {
  if (!eat(s, "0x") && !eat(s, "0X")) return false;
  size_t n = 0;
  while (n < s.size() && n < 9 && std::isxdigit(static_cast<unsigned char>(s[n]))) ++n;
  if (n == 0 || n > 8) return false;
  const auto r = std::from_chars(s.data(), s.data() + n, out, 16);
  if (r.ec != std::errc()) return false;
  s.remove_prefix(n);
  return true;
}

bool eat_luid(std::string_view& s, Luid& out) {
  uint32_t hi = 0, lo = 0;
  if (!eat(s, "luid_") || !eat_hex32(s, hi) || !eat(s, "_") || !eat_hex32(s, lo)) return false;
  out.high = static_cast<int32_t>(hi);
  out.low = lo;
  return true;
}

}  // namespace

std::optional<GpuEngineInstance> parse_gpu_engine_instance(std::string_view s) {
  GpuEngineInstance r;
  if (!eat(s, "pid_") || !eat_dec(s, r.pid, UINT32_MAX) || !eat(s, "_") || !eat_luid(s, r.luid) ||
      !eat(s, "_phys_") || !eat_dec(s, r.phys, UINT32_MAX) || !eat(s, "_eng_") || !eat_dec(s, r.eng, UINT32_MAX) ||
      !eat(s, "_engtype_"))
    return std::nullopt;
  r.engtype = std::string(s);
  return r;
}

std::optional<GpuProcessMemoryInstance> parse_gpu_process_memory_instance(std::string_view s) {
  GpuProcessMemoryInstance r;
  if (!eat(s, "pid_") || !eat_dec(s, r.pid, UINT32_MAX) || !eat(s, "_") || !eat_luid(s, r.luid) ||
      !eat(s, "_phys_") || !eat_dec(s, r.phys, UINT32_MAX) || !s.empty())
    return std::nullopt;
  return r;
}

std::optional<GpuAdapterMemoryInstance> parse_gpu_adapter_memory_instance(std::string_view s) {
  GpuAdapterMemoryInstance r;
  if (!eat_luid(s, r.luid) || !eat(s, "_phys_") || !eat_dec(s, r.phys, UINT32_MAX) || !s.empty()) return std::nullopt;
  return r;
}

std::optional<ProcessorInstance> parse_processor_instance(std::string_view s) {
  ProcessorInstance r;
  if (!eat_dec(s, r.group, UINT16_MAX) || !eat(s, ",") || !eat_dec(s, r.number, UINT8_MAX) || !s.empty())
    return std::nullopt;
  return r;
}

GpuUtilAggregate aggregate_gpu_engines(std::span<const EngineUtil> items, Luid adapter,
                                       std::optional<uint32_t> target_pid) {
  struct Key {
    uint32_t phys, eng;
    auto operator<=>(const Key&) const = default;
  };
  struct Acc {
    double all = 0, target = 0;
    bool is_3d = false, has_target = false;
  };
  std::map<Key, Acc> engines;
  for (const auto& it : items) {
    if (!(it.inst.luid == adapter) || !std::isfinite(it.pct) || it.pct < 0) continue;
    Acc& a = engines[Key{it.inst.phys, it.inst.eng}];
    a.all += it.pct;
    a.is_3d = a.is_3d || it.inst.engtype == "3D";
    if (target_pid && it.inst.pid == *target_pid) {
      a.target += it.pct;
      a.has_target = true;
    }
  }
  GpuUtilAggregate r;
  r.engines = engines.size();
  const auto upd = [](double& m, double v) { m = std::isnan(m) ? v : std::max(m, v); };
  for (const auto& [k, a] : engines) {
    upd(r.busiest_pct, a.all);
    if (a.is_3d) upd(r.busiest_3d_pct, a.all);
    if (a.has_target) {
      upd(r.target_busiest_pct, a.target);
      if (a.is_3d) upd(r.target_3d_pct, a.target);
    }
  }
  return r;
}

}  // namespace pdh

namespace {

// The CPU counters come first, in EXACTLY the order of pdh::kCpuFields ("freq_mhz", "perf_pct", "utility_pct",
// "perf_limit_pct", "perf_limit_flags", "parking"): sample() stores counter f under channel field f.
enum class Counter : uint8_t {
  CpuFreq, CpuPerf, CpuUtility, CpuLimit, CpuLimitFlags, CpuParking,
  GpuEngineUtil, GpuProcShared, GpuProcLocal, GpuAdapterShared, ThermalPassive, ThermalReasons, Count
};

constexpr bool cpu_counter_order_matches_fields() {
  constexpr std::string_view want[] = {"freq_mhz", "perf_pct", "utility_pct", "perf_limit_pct", "perf_limit_flags",
                                       "parking"};
  constexpr Counter ids[] = {Counter::CpuFreq, Counter::CpuPerf, Counter::CpuUtility, Counter::CpuLimit,
                             Counter::CpuLimitFlags, Counter::CpuParking};
  for (size_t i = 0; i < std::size(ids); ++i)
    if (static_cast<size_t>(ids[i]) != i || std::string_view(pdh::kCpuFields[i]) != want[i]) return false;
  return true;
}
static_assert(cpu_counter_order_matches_fields());

// Channels after the per-LP CPU block, in SourceInfo::channels order.
enum Tail : size_t {
  kTailGpuBusiest, kTailGpu3d, kTailTargetPid, kTailTargetBusiest, kTailTarget3d, kTailTargetShared, kTailTargetLocal,
  kTailAdapterShared, kTailThermalMinPassive, kTailThermalReasons, kTailThermalZones, kTailCount
};
constexpr const char* kTailNames[kTailCount] = {
    pdh::kGpuBusiestPct, pdh::kGpu3dPct, pdh::kTargetPid, pdh::kTargetBusiestPct, pdh::kTarget3dPct,
    pdh::kTargetSharedBytes, pdh::kTargetLocalBytes, pdh::kAdapterSharedBytes, pdh::kThermalMinPassiveLimitPct,
    pdh::kThermalThrottleReasons, pdh::kThermalZones};

struct CounterSpec {
  Counter id;
  const wchar_t* path;
  DWORD format;
};

// % counters that legitimately exceed 100 (turbo, summed engines) need PDH_FMT_NOCAP100: plain PDH_FMT_DOUBLE caps
// them at 100, which would corrupt effective MHz = Processor Frequency x % Processor Performance / 100.
constexpr DWORD kDbl = PDH_FMT_DOUBLE;
constexpr DWORD kDblNoCap = PDH_FMT_DOUBLE | PDH_FMT_NOCAP100;
constexpr CounterSpec kCounters[] = {
    {Counter::CpuPerf, L"\\Processor Information(*)\\% Processor Performance", kDblNoCap},
    {Counter::CpuFreq, L"\\Processor Information(*)\\Processor Frequency", kDbl},
    {Counter::CpuUtility, L"\\Processor Information(*)\\% Processor Utility", kDblNoCap},
    {Counter::CpuLimit, L"\\Processor Information(*)\\% Performance Limit", kDblNoCap},
    {Counter::CpuLimitFlags, L"\\Processor Information(*)\\Performance Limit Flags", kDbl},  // bit meanings UNVERIFIED: raw
    {Counter::CpuParking, L"\\Processor Information(*)\\Parking Status", kDbl},
    {Counter::GpuEngineUtil, L"\\GPU Engine(*)\\Utilization Percentage", kDblNoCap},
    {Counter::GpuProcShared, L"\\GPU Process Memory(*)\\Shared Usage", kDbl},
    {Counter::GpuProcLocal, L"\\GPU Process Memory(*)\\Local Usage", kDbl},
    {Counter::GpuAdapterShared, L"\\GPU Adapter Memory(*)\\Shared Usage", kDbl},
    {Counter::ThermalPassive, L"\\Thermal Zone Information(*)\\% Passive Limit", kDblNoCap},
    {Counter::ThermalReasons, L"\\Thermal Zone Information(*)\\Throttle Reasons", kDbl},
};
// The CPU fields map 1:1 onto pdh::kCpuFields (index = Counter value).
static_assert(static_cast<int>(Counter::CpuParking) + 1 == std::size(pdh::kCpuFields));

// Second half of the chain channel field -> Counter -> PDH path: the counter that sample() stores under field f
// (Counter value f) is the one whose English name that field promises. Together with
// cpu_counter_order_matches_fields() this rules out the freq_mhz / perf_pct swap class of bug at compile time.
constexpr bool cpu_counter_paths_match_fields() {
  constexpr std::wstring_view kPrefix = L"\\Processor Information(*)\\";
  constexpr std::wstring_view names[] = {L"Processor Frequency",     L"% Processor Performance",
                                         L"% Processor Utility",     L"% Performance Limit",
                                         L"Performance Limit Flags", L"Parking Status"};
  for (size_t f = 0; f < std::size(names); ++f) {
    size_t hits = 0;
    for (const auto& c : kCounters) {
      if (static_cast<size_t>(c.id) != f) continue;
      const std::wstring_view p(c.path);
      if (p.size() != kPrefix.size() + names[f].size() || p.substr(0, kPrefix.size()) != kPrefix ||
          p.substr(kPrefix.size()) != names[f])
        return false;
      ++hits;
    }
    if (hits != 1) return false;
  }
  return true;
}
static_assert(cpu_counter_paths_match_fields());

struct Item {
  std::string name;  // ASCII-narrowed instance name
  double value = kNaN;
};

// Instance names are ASCII on every counter set used here; anything else becomes '?' (and fails the parsers).
void narrow_ascii(const wchar_t* w, std::string& out) {
  out.clear();
  if (!w) return;
  for (; *w; ++w) out.push_back(*w < 0x80 ? static_cast<char>(*w) : '?');
}

bool valid_status(DWORD s) {
  return s == static_cast<DWORD>(PDH_CSTATUS_VALID_DATA) || s == static_cast<DWORD>(PDH_CSTATUS_NEW_DATA);
}

class PdhSource final : public Source {
 public:
  PdhSource(std::optional<Luid> adapter, const std::atomic<uint32_t>* target) : adapter_(adapter), target_(target) {}
  ~PdhSource() override { close(); }
  SourceKind kind() const override { return SourceKind::Pdh; }

  SourceInfo open() override {
    SourceInfo info;
    info.kind = SourceKind::Pdh;
    info.meta = json::Value::object();
    PDH_STATUS st = PdhOpenQueryW(nullptr, 0, &query_);
    if (st != ERROR_SUCCESS) {
      query_ = nullptr;
      info.reason = "PdhOpenQueryW failed: " + detail::hex32(static_cast<uint32_t>(st));
      return info;
    }
    json::Value added = json::Value::array();
    json::Value missing = json::Value::array();
    size_t n_added = 0;
    for (const auto& c : kCounters) {
      PDH_HCOUNTER h = nullptr;
      st = PdhAddEnglishCounterW(query_, c.path, 0, &h);
      const std::string path = to_utf8_ascii(c.path);
      if (st == ERROR_SUCCESS && h) {
        counters_[static_cast<size_t>(c.id)] = h;
        formats_[static_cast<size_t>(c.id)] = c.format;
        added.push(path);
        ++n_added;
      } else {
        json::Value m = json::Value::object();
        m["path"] = path;
        m["status"] = detail::hex32(static_cast<uint32_t>(st));
        missing.push(m);
      }
    }
    info.meta["counters"] = added;
    info.meta["missing_counters"] = missing;
    if (n_added == 0) {
      info.reason = "no PDH counter could be added";
      close();
      return info;
    }
    // Priming collect: rate counters need two collects before they format.
    st = PdhCollectQueryData(query_);
    if (st != ERROR_SUCCESS) {
      info.reason = "PdhCollectQueryData (priming) failed: " + detail::hex32(static_cast<uint32_t>(st));
      close();
      return info;
    }

    // Channels: per logical processor from the OS topology (never hard-coded LP indices).
    const auto& topo = runtime::system_topology();
    std::vector<std::pair<uint16_t, uint8_t>> lps;
    for (const auto& cs : topo.cpu_sets) lps.emplace_back(cs.group, cs.logical_processor_index);
    std::sort(lps.begin(), lps.end());
    lps.erase(std::unique(lps.begin(), lps.end()), lps.end());
    for (const auto& [g, n] : lps) {
      lp_slot_[(static_cast<uint32_t>(g) << 8) | n] = lp_count_++;
      const std::string inst = std::to_string(g) + "," + std::to_string(n);
      for (const char* f : pdh::kCpuFields) info.channels.push_back(std::string(pdh::kCpuPrefix) + inst + "." + f);
    }
    cpu_channels_ = info.channels.size();
    for (const char* c : kTailNames) info.channels.push_back(c);

    if (!adapter_) adapter_ = default_adapter_luid();
    info.meta["adapter_luid"] = adapter_ ? to_string(*adapter_) : std::string("none (GPU channels stay null)");
    info.meta["gpu_utilization"] = "busiest engine of the adapter, engines summed over processes (Task Manager)";
    info.meta["performance_limit_flags"] = "raw value; bit meanings UNVERIFIED";
    info.version = "PDH English counters; " + std::to_string(n_added) + "/" + std::to_string(std::size(kCounters)) +
                   " counters";
    info.available = true;
    return info;
  }

  bool sample(RawSample& out) override {
    if (!query_) return false;
    LONGLONG ts = 0;
    const int64_t q0 = qpc_now();
    const PDH_STATUS st = PdhCollectQueryDataWithTime(query_, &ts);
    const int64_t q1 = qpc_now();
    if (st != ERROR_SUCCESS) return false;
    out.kind = SourceKind::Pdh;
    out.qpc = q0 + (q1 - q0) / 2;
    out.source_time_s = static_cast<double>(ts) * 1e-7;  // FILETIME units
    const size_t nf = std::size(pdh::kCpuFields);
    out.values.assign(cpu_channels_ + kTailCount, kNaN);
    auto& v = out.values;

    // Per-LP CPU counters: counter f (Counter order == kCpuFields order, static_asserted) -> channel field f.
    for (size_t f = 0; f < nf; ++f) {
      fetch(static_cast<Counter>(f));
      for (const auto& it : items_) {
        const auto pi = pdh::parse_processor_instance(it.name);
        if (!pi) continue;
        const auto slot = lp_slot_.find((static_cast<uint32_t>(pi->group) << 8) | pi->number);
        if (slot != lp_slot_.end()) v[slot->second * nf + f] = it.value;
      }
    }
    double* tail = v.data() + cpu_channels_;
    const uint32_t tpid = target_ ? target_->load(std::memory_order_relaxed) : 0;
    const std::optional<uint32_t> target = tpid ? std::optional<uint32_t>(tpid) : std::nullopt;
    tail[kTailTargetPid] = tpid ? static_cast<double>(tpid) : kNaN;
    if (adapter_) {
      // GPU engines (Task Manager convention).
      fetch(Counter::GpuEngineUtil);
      engines_.clear();
      for (const auto& it : items_)
        if (auto e = pdh::parse_gpu_engine_instance(it.name)) engines_.push_back({std::move(*e), it.value});
      const auto agg = pdh::aggregate_gpu_engines(engines_, *adapter_, target);
      tail[kTailGpuBusiest] = agg.busiest_pct;
      tail[kTailGpu3d] = agg.busiest_3d_pct;
      tail[kTailTargetBusiest] = agg.target_busiest_pct;
      tail[kTailTarget3d] = agg.target_3d_pct;
      // Per-process GPU memory of the target (summed over physical adapters of the LUID).
      if (target) {
        tail[kTailTargetShared] = sum_process_memory(Counter::GpuProcShared, *target);
        tail[kTailTargetLocal] = sum_process_memory(Counter::GpuProcLocal, *target);
      }
      fetch(Counter::GpuAdapterShared);
      double shared = 0;
      bool any = false;
      for (const auto& it : items_) {
        const auto a = pdh::parse_gpu_adapter_memory_instance(it.name);
        if (a && a->luid == *adapter_ && std::isfinite(it.value)) {
          shared += it.value;
          any = true;
        }
      }
      if (any) tail[kTailAdapterShared] = shared;
    }
    // Thermal zones: min % Passive Limit (100 = not throttled), OR of Throttle Reasons.
    fetch(Counter::ThermalPassive);
    double min_passive = kNaN;
    for (const auto& it : items_)
      if (std::isfinite(it.value)) min_passive = std::isnan(min_passive) ? it.value : std::min(min_passive, it.value);
    tail[kTailThermalMinPassive] = min_passive;
    if (counters_[static_cast<size_t>(Counter::ThermalPassive)])
      tail[kTailThermalZones] = static_cast<double>(items_.size());
    fetch(Counter::ThermalReasons);
    uint32_t reasons = 0;
    bool any_reason = false;
    for (const auto& it : items_)
      if (std::isfinite(it.value) && it.value >= 0) {
        reasons |= static_cast<uint32_t>(it.value);
        any_reason = true;
      }
    if (any_reason) tail[kTailThermalReasons] = static_cast<double>(reasons);
    return true;
  }

  void close() override {
    if (query_) PdhCloseQuery(query_);  // also removes every counter of the query
    query_ = nullptr;
    for (auto& c : counters_) c = nullptr;
    lp_slot_.clear();
    lp_count_ = 0;
    cpu_channels_ = 0;
  }

 private:
  static std::string to_utf8_ascii(const wchar_t* w) {
    std::string s;
    narrow_ascii(w, s);
    return s;
  }

  // Formatted array of one counter into items_ (cleared on failure). Invalid instances are skipped.
  void fetch(Counter id) {
    items_.clear();
    PDH_HCOUNTER h = counters_[static_cast<size_t>(id)];
    if (!h) return;
    const DWORD fmt = formats_[static_cast<size_t>(id)];
    for (int attempt = 0; attempt < 4; ++attempt) {
      DWORD bytes = 0, count = 0;
      PDH_STATUS st = PdhGetFormattedCounterArrayW(h, fmt, &bytes, &count, nullptr);
      if (st != static_cast<PDH_STATUS>(PDH_MORE_DATA) || bytes == 0) return;
      buf_.assign((bytes + sizeof(uint64_t) - 1) / sizeof(uint64_t), 0);  // 8-byte aligned for the item structs
      DWORD got_bytes = static_cast<DWORD>(buf_.size() * sizeof(uint64_t));
      auto* arr = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf_.data());
      st = PdhGetFormattedCounterArrayW(h, fmt, &got_bytes, &count, arr);
      if (st == static_cast<PDH_STATUS>(PDH_MORE_DATA)) continue;  // the instance set grew between the two calls
      if (st != ERROR_SUCCESS) return;
      items_.reserve(count);
      for (DWORD i = 0; i < count; ++i) {
        if (!valid_status(arr[i].FmtValue.CStatus)) continue;
        Item it;
        narrow_ascii(arr[i].szName, it.name);
        it.value = arr[i].FmtValue.doubleValue;
        items_.push_back(std::move(it));
      }
      return;
    }
  }

  double sum_process_memory(Counter id, uint32_t pid) {
    fetch(id);
    double sum = 0;
    bool any = false;
    for (const auto& it : items_) {
      const auto p = pdh::parse_gpu_process_memory_instance(it.name);
      if (p && p->pid == pid && p->luid == *adapter_ && std::isfinite(it.value)) {
        sum += it.value;
        any = true;
      }
    }
    return any ? sum : kNaN;
  }

  std::optional<Luid> adapter_;
  const std::atomic<uint32_t>* target_ = nullptr;
  PDH_HQUERY query_ = nullptr;
  PDH_HCOUNTER counters_[static_cast<size_t>(Counter::Count)] = {};
  DWORD formats_[static_cast<size_t>(Counter::Count)] = {};
  std::map<uint32_t, size_t> lp_slot_;
  size_t lp_count_ = 0;
  size_t cpu_channels_ = 0;
  std::vector<uint64_t> buf_;
  std::vector<Item> items_;
  std::vector<pdh::EngineUtil> engines_;
};

}  // namespace

std::unique_ptr<Source> make_pdh_source(std::optional<Luid> adapter, const std::atomic<uint32_t>* target_pid) {
  return std::make_unique<PdhSource>(adapter, target_pid);
}

}  // namespace vi::telemetry
