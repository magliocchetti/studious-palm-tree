// TelemetryLog JSON Lines: bit-exact round trip (doubles, NaN as null, 64-bit QPC values, strings needing escapes,
// nested meta), through memory and through a file, and strict rejection of malformed logs.
#include <bit>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <string>

#include "vi/core/fs.h"
#include "vi/core/test.h"
#include "vi/telemetry/telemetry.h"

using namespace vi::telemetry;

namespace {

bool same_double(double a, double b) {
  if (std::isnan(a) || std::isnan(b)) return std::isnan(a) && std::isnan(b);
  return std::bit_cast<uint64_t>(a) == std::bit_cast<uint64_t>(b);
}

TelemetryLog sample_log() {
  TelemetryLog log;
  log.qpc_freq = 10'000'000;
  SourceInfo emi;
  emi.kind = SourceKind::Emi;
  emi.available = true;
  emi.version = "EMI v2; \"quoted\" \\ back\tslash \xC3\xA9";  // escapes + UTF-8
  emi.hz = 100;
  emi.channels = {"RAPL_Package0_PKG.energy_pwh", "RAPL_Package0_PKG.time_100ns"};
  emi.meta = vi::json::Value::object();
  emi.meta["energy_base_pwh"]["RAPL_Package0_PKG"] = uint64_t{1784763180681388};
  emi.meta["devices"].push("path\nwith newline");
  SourceInfo igcl;
  igcl.kind = SourceKind::Igcl;
  igcl.available = false;
  igcl.reason = "built without igcl_api.h";
  igcl.hz = 20;
  SourceInfo pm;
  pm.kind = SourceKind::PowerMode;
  pm.available = true;
  pm.hz = 0;
  log.sources = {emi, igcl, pm};

  const double values[][2] = {{0.0, 50'000'000'000.0},
                              {41'666'666.666666664, 50'000'100'000.0},
                              {std::numeric_limits<double>::quiet_NaN(), 50'000'200'000.0},
                              {9.007199254740991e15, 2.2250738585072014e-308},
                              {-1.5e-300, 1.7976931348623157e308},
                              {0.1, 1.0 / 3.0}};
  int64_t q = INT64_C(7'000'000'000'123);
  for (const auto& v : values) {
    RawSample s;
    s.kind = SourceKind::Emi;
    s.qpc = q;
    q += 100'000;
    s.source_time_s = v[1] * 1e-7;
    s.values = {v[0], v[1]};
    log.samples.push_back(s);
  }
  RawSample nan_time;
  nan_time.kind = SourceKind::Emi;
  nan_time.qpc = INT64_MAX;
  nan_time.values = {std::numeric_limits<double>::infinity(), -0.0};  // inf is written as null -> NaN
  log.samples.push_back(nan_time);

  PowerEvent a;
  a.qpc = INT64_C(7'000'000'000'000);
  a.kind = PowerEventKind::EffectiveMode;
  a.old_value = -1;
  a.new_value = 4;
  a.initial = true;
  a.description = "initial max_performance";
  PowerEvent b;
  b.qpc = INT64_C(7'000'050'000'000);
  b.kind = PowerEventKind::PowerSource;
  b.old_value = 0;
  b.new_value = 1;
  b.description = "ac -> dc";
  log.power_events = {a, b};
  return log;
}

void check_equal(const TelemetryLog& x, const TelemetryLog& y) {
  VI_CHECK_EQ(x.qpc_freq, y.qpc_freq);
  VI_REQUIRE(x.sources.size() == y.sources.size());
  for (size_t i = 0; i < x.sources.size(); ++i) {
    const auto &p = x.sources[i], &q = y.sources[i];
    VI_CHECK(p.kind == q.kind);
    VI_CHECK_EQ(p.available, q.available);
    VI_CHECK_EQ(p.reason, q.reason);
    VI_CHECK_EQ(p.version, q.version);
    VI_CHECK(same_double(p.hz, q.hz));
    VI_CHECK(p.channels == q.channels);
    const auto pm = p.meta.is_null() ? vi::json::Value::object() : p.meta;
    VI_CHECK(pm == q.meta);
  }
  VI_REQUIRE(x.samples.size() == y.samples.size());
  for (size_t i = 0; i < x.samples.size(); ++i) {
    const auto &p = x.samples[i], &q = y.samples[i];
    VI_CHECK(p.kind == q.kind);
    VI_CHECK_EQ(p.qpc, q.qpc);
    const double pt = std::isfinite(p.source_time_s) ? p.source_time_s : kNaN;
    VI_CHECK(same_double(pt, q.source_time_s));
    VI_REQUIRE(p.values.size() == q.values.size());
    for (size_t k = 0; k < p.values.size(); ++k) {
      const double pv = std::isfinite(p.values[k]) ? p.values[k] : kNaN;  // non-finite -> null -> NaN
      if (!same_double(pv, q.values[k]))
        vi::test::report_failure(__FILE__, __LINE__, "sample " + std::to_string(i) + " value " + std::to_string(k));
    }
  }
  VI_REQUIRE(x.power_events.size() == y.power_events.size());
  for (size_t i = 0; i < x.power_events.size(); ++i) {
    const auto &p = x.power_events[i], &q = y.power_events[i];
    VI_CHECK_EQ(p.qpc, q.qpc);
    VI_CHECK(p.kind == q.kind);
    VI_CHECK_EQ(p.old_value, q.old_value);
    VI_CHECK_EQ(p.new_value, q.new_value);
    VI_CHECK_EQ(p.initial, q.initial);
    VI_CHECK_EQ(p.description, q.description);
  }
}

}  // namespace

VI_TEST(jsonl_round_trip_in_memory_is_exact) {
  const auto log = sample_log();
  const std::string text = log.to_jsonl();
  VI_CHECK(text.find("nan") == std::string::npos);
  VI_CHECK(text.find("inf") == std::string::npos);
  VI_CHECK(text.find("null") != std::string::npos);
  const auto back = TelemetryLog::parse_jsonl(text);
  VI_REQUIRE(back.has_value());
  check_equal(log, *back);
  // Serialising the parsed log again gives the same bytes (canonical form).
  VI_CHECK_EQ(back->to_jsonl(), text);
}

VI_TEST(jsonl_round_trip_through_a_file) {
  const auto dir = vi::fs::data_dir();
  std::filesystem::create_directories(dir);
  const auto path = dir / "roundtrip.jsonl";
  const auto log = sample_log();
  VI_REQUIRE(log.write_jsonl(path).has_value());
  const auto back = TelemetryLog::read_jsonl(path);
  VI_REQUIRE(back.has_value());
  check_equal(log, *back);
  std::filesystem::remove(path);
  VI_CHECK(!TelemetryLog::read_jsonl(dir / "missing.jsonl").has_value());
}

VI_TEST(jsonl_rejects_malformed_logs) {
  const std::string header = "{\"type\":\"vi_telemetry_log\",\"schema\":1,\"qpc_freq\":10000000}\n";
  const std::string src =
      "{\"type\":\"source\",\"kind\":\"battery\",\"available\":true,\"reason\":\"\",\"version\":\"\",\"hz\":1.0,"
      "\"channels\":[\"a\",\"b\"],\"meta\":{}}\n";
  VI_CHECK(TelemetryLog::parse_jsonl(header + src).has_value());
  VI_CHECK(!TelemetryLog::parse_jsonl("").has_value());
  VI_CHECK(!TelemetryLog::parse_jsonl(src).has_value());  // no header
  VI_CHECK(!TelemetryLog::parse_jsonl("{\"type\":\"vi_telemetry_log\",\"schema\":2,\"qpc_freq\":1}\n").has_value());
  VI_CHECK(!TelemetryLog::parse_jsonl("{\"type\":\"vi_telemetry_log\",\"schema\":1,\"qpc_freq\":0}\n").has_value());
  VI_CHECK(!TelemetryLog::parse_jsonl(header + "{not json}\n").has_value());
  VI_CHECK(!TelemetryLog::parse_jsonl(header + src + src).has_value());  // duplicate source
  // Sample before its source, wrong value count, wrong value type, unknown kind / type.
  VI_CHECK(!TelemetryLog::parse_jsonl(header + "{\"type\":\"sample\",\"kind\":\"battery\",\"qpc\":1,\"t\":null,\"v\":[1,2]}\n")
                .has_value());
  VI_CHECK(!TelemetryLog::parse_jsonl(header + src + "{\"type\":\"sample\",\"kind\":\"battery\",\"qpc\":1,\"t\":null,\"v\":[1]}\n")
                .has_value());
  VI_CHECK(
      !TelemetryLog::parse_jsonl(header + src + "{\"type\":\"sample\",\"kind\":\"battery\",\"qpc\":1,\"t\":null,\"v\":[1,\"x\"]}\n")
           .has_value());
  VI_CHECK(!TelemetryLog::parse_jsonl(header + "{\"type\":\"source\",\"kind\":\"gpu\",\"available\":true,\"hz\":1,"
                                               "\"channels\":[]}\n")
                .has_value());
  VI_CHECK(!TelemetryLog::parse_jsonl(header + "{\"type\":\"bogus\"}\n").has_value());
  const auto good =
      TelemetryLog::parse_jsonl(header + src + "{\"type\":\"sample\",\"kind\":\"battery\",\"qpc\":5,\"t\":null,\"v\":[1,null]}\r\n");
  VI_REQUIRE(good.has_value());
  VI_REQUIRE(good->samples.size() == 1);
  VI_CHECK(std::isnan(good->samples[0].values[1]));
  // Errors carry the line number.
  const auto err = TelemetryLog::parse_jsonl(header + src + "{\"type\":\"bogus\"}\n");
  VI_REQUIRE(!err.has_value());
  VI_CHECK(err.error().rfind("line 3:", 0) == 0);
}
