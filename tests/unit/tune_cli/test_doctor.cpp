// vi_tune doctor --json: parses, carries every key, and agrees with independent probes of the same facts (Performance
// Log Users membership, attached monitors, the in-box D3D12 debug layer). Read-only: doctor changes nothing.
#include <string_view>

#include "cli_test_util.h"
#include "vi/core/test.h"
#include "vi/core/undo_journal.h"
#include "vi/tune/interfaces.h"

using namespace vi;
using namespace vi::tune::cli_test;

namespace {

bool has_keys(const json::Value& o, std::initializer_list<const char*> keys) {
  bool ok = o.is_object();
  for (const char* k : keys)
    if (!o.find(k)) {
      ok = false;
      ::vi::test::report_failure(__FILE__, __LINE__, std::string("missing key ") + k);
    }
  return ok;
}

// CheckTokenMembership(WinBuiltinPerfLoggingUsersSid) on this process's token (an independent re-implementation).
bool perf_log_users_member() {
  BYTE sid[SECURITY_MAX_SID_SIZE];
  DWORD size = sizeof sid;
  if (!CreateWellKnownSid(WinBuiltinPerfLoggingUsersSid, nullptr, sid, &size)) return false;
  BOOL member = FALSE;
  return CheckTokenMembership(nullptr, sid, &member) && member;
}

}  // namespace

VI_TEST(doctor_json_has_every_key) {
  (void)fresh_dir("journal");
  const Result r = run_vi_tune({"doctor", "--json"});
  VI_REQUIRE(r.exit_code == 0);
  const json::Value d = parse_json(r.out);
  VI_REQUIRE(has_keys(d, {"schema", "tool", "requested_capture", "ready", "checks", "capture_privilege", "elevation", "power",
                          "hags", "displays", "refresh", "background", "onedrive", "journal", "etw_sessions",
                          "graphics_tools", "presentmon", "isa_xml", "refrender", "games", "owner_actions"}));
  VI_CHECK(has_keys(*d.find("ready"), {"etw", "inproc", "auto"}));
  VI_CHECK(has_keys(*d.find("capture_privilege"),
                    {"level", "elevated", "perf_log_users_member", "admin_deny_only", "query_error", "oa4_satisfied"}));
  VI_CHECK(has_keys(*d.find("elevation"), {"elevated", "launches_allowed"}));
  VI_CHECK(has_keys(*d.find("power"), {"ac_online", "battery_saver_on", "effective_power_mode"}));
  VI_CHECK(has_keys(*d.find("hags"), {"supported", "enabled", "error_stage"}));
  VI_CHECK(has_keys(*d.find("refresh"), {"primary_hz", "display_count", "mixed_refresh", "source"}));
  VI_CHECK(has_keys(*d.find("background"), {"wsl_vm_running", "defender_cpu_s", "defender_window_ms"}));
  VI_CHECK(has_keys(*d.find("journal"), {"pending", "entries"}));
  VI_CHECK(has_keys(*d.find("etw_sessions"), {"query_error", "visible", "names", "competing"}));
  VI_CHECK(has_keys(*d.find("graphics_tools"), {"method", "present", "hresult", "oa5_satisfied"}));
  VI_CHECK(has_keys(*d.find("presentmon"), {"available", "commit", "promoted"}));
  VI_CHECK(has_keys(*d.find("isa_xml"), {"present", "xml_files"}));
  const json::Array* checks = d.find("checks")->as_array();
  VI_REQUIRE(checks && !checks->empty());
  for (const json::Value& c : *checks) VI_CHECK(has_keys(c, {"id", "status", "summary", "fix", "blocks"}));
  for (const json::Value& g : *d.find("games")->as_array()) VI_CHECK(has_keys(g, {"id", "status"}));
  VI_CHECK(*d.find("journal")->find("pending")->as_uint64() == 0u);

  // Accuracy against independent probes.
  VI_CHECK(d.find("capture_privilege")->find("perf_log_users_member")->as_bool() == std::optional<bool>(perf_log_users_member()));
  VI_CHECK(d.find("displays")->as_array()->size() == static_cast<size_t>(GetSystemMetrics(SM_CMONITORS)));
  uint64_t primaries = 0;
  for (const json::Value& x : *d.find("displays")->as_array())
    if (x.find("primary")->as_bool() == std::optional<bool>(true)) ++primaries;
  VI_CHECK_EQ(primaries, 1u);
  wchar_t sysdir[MAX_PATH] = {};
  VI_REQUIRE(GetSystemDirectoryW(sysdir, MAX_PATH) > 0);
  std::error_code ec;
  const bool layers = std::filesystem::exists(std::filesystem::path(sysdir) / L"d3d12SDKLayers.dll", ec);
  VI_CHECK(d.find("graphics_tools")->find("present")->as_bool() == std::optional<bool>(layers));
  VI_CHECK(d.find("hags")->find("enabled")->is_null() || d.find("hags")->find("enabled")->is_bool());

  // No absolute user path in the report (it is archived by the campaign).
  wchar_t profile[MAX_PATH] = {};
  if (GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH)) {
    std::string p = vi::to_utf8(profile);
    VI_CHECK(r.out.find(p) == std::string::npos);
    for (char& c : p)
      if (c == '\\') c = '/';
    VI_CHECK(r.out.find(p) == std::string::npos);
  }
}

VI_TEST(doctor_strict_blocks_on_pending_journal_and_missing_privilege) {
  const auto jdir = fresh_dir("journal");
  const Result clean = run_vi_tune({"doctor", "--json", "--strict", "--capture", "inproc"});
  const json::Value d = parse_json(clean.out);
  const bool inproc_ready = d.find("ready")->find("inproc")->as_bool() == std::optional<bool>(true);
  VI_CHECK_EQ(clean.exit_code, inproc_ready ? 0 : 1);
  const Result etw = run_vi_tune({"doctor", "--json", "--strict", "--capture", "etw"});
  VI_CHECK_EQ(etw.exit_code, d.find("ready")->find("etw")->as_bool() == std::optional<bool>(true) ? 0 : 1);
  VI_CHECK_EQ(run_vi_tune({"doctor"}).exit_code, 0);  // without --strict doctor only reports

  {  // a pending entry blocks every capture mode
    UndoJournal j(jdir);
    json::Value before = json::Value::object();
    before["note"] = "test";
    VI_REQUIRE(j.record("test_only_kind", "doctor-test", before, json::Value::object()).has_value());
  }
  const Result pend = run_vi_tune({"doctor", "--json", "--strict", "--capture", "inproc"});
  VI_CHECK_EQ(pend.exit_code, 1);
  const json::Value p = parse_json(pend.out);
  VI_CHECK(*p.find("journal")->find("pending")->as_uint64() == 1u);
  VI_CHECK(p.find("ready")->find("inproc")->as_bool() == std::optional<bool>(false));
  VI_CHECK_EQ(run_vi_tune({"doctor", "--capture", "bogus"}).exit_code, 2);
  (void)fresh_dir("journal");
}

// The fix-it text for a build without the PresentMon subset (doctor's `presentmon` check and the ETW capture
// availability share it) names the real intake: quarantine, audit and promotion with security/audit_repo.py, then a
// CMake configure that checks the subset lock. tools/fetch_deps.py never fetches PresentMon.
VI_TEST(presentmon_owner_action_names_the_promotion_procedure) {
  const std::string_view a = vi::tune::kPresentMonOwnerAction;
  VI_CHECK(a.find("fetch_deps") == std::string_view::npos);
  for (const char* part : {"third_party/_quarantine", "security/audit_repo.py audit --defender", "promote",
                           "RUNBOOK.md section 1.1", "config/pm_subset.lock.json", "rebuild"})
    VI_CHECK(a.find(part) != std::string_view::npos);
}
