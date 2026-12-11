// procctl_self_vs_external (docs/PHASE1_DESIGN.md "a_validation" (3); LABELS integration gpu; MUST-RUN W4, no
// privilege). The renderer's own process policy and the same policy applied from outside by procctl read back equal:
//   run 1: refrender with self_cpu_sets=p and self_qos=high: the renderer sets them on itself;
//   run 2: default refrender; procctl applies cpu_sets=p_only and qos=high to it. procctl applies them on the creation
//          handle before the child's first instruction (launch_direct pre-resume knobs, procctl::apply_on_handle): the
//          path vi_tune takes for direct launches (src/tune/orchestrator.cpp, step 6), and the reason the renderer's
//          startup read-back already sees the policy, so the comparison is deterministic.
// Both summary.json "self_policy" blocks must be equal in "achieved" (read at startup) and "achieved_after_run".
// Headless runs (no window). Exits 77 only without a hardware D3D12 adapter.
#include <windows.h>

#include <cstdio>
#include <string>
#include <utility>

#include "aval_util.h"
#include "vi/core/test.h"
#include "vi/core/undo_journal.h"
#include "vi/procctl/procctl.h"
#include "vi/runtime/topology.h"

namespace {

using vi::aval::at;
using vi::aval::fail;
using vi::json::Value;

const wchar_t kLightScene[] =
    L" --set object_count=2000 --set particle_count=20000 --set shading_iterations=8 --set cpu_workers=2"
    L" --set cpu_sim_iterations=200";

struct Run {
  Value summary;
  vi::procctl::KnobResult knobs;
};

Run run_headless(const std::filesystem::path& out, const std::wstring& settings,
                 const vi::procctl::KnobRequest& knobs = {}, vi::UndoJournal* journal = nullptr) {
  vi::procctl::LaunchedProcess child =
      vi::aval::launch(vi::aval::exe_dir() / L"refrender.exe",
                       L"--headless 16 --out " + vi::aval::quoted(out) + kLightScene + settings, knobs, journal);
  const auto code = vi::aval::wait_exit(child, std::chrono::minutes(5));
  if (!code) fail("refrender did not finish within 5 minutes");
  const auto summary_path = out / L"summary.json";
  if (*code != 0) {
    if (std::filesystem::exists(summary_path)) {
      const Value s = vi::aval::read_json(summary_path);
      const std::string* error = s.find("error") ? s.find("error")->as_string() : nullptr;
      if (error && error->starts_with("no hardware D3D12 adapter")) VI_SKIP(*error);
    }
    fail("refrender exited with code " + std::to_string(*code));
  }
  return {vi::aval::read_json(summary_path), std::move(child.knobs)};
}

}  // namespace

VI_TEST(self_policy_equals_external_policy) {
  const auto dir = vi::aval::fresh_data_dir(L"procctl_self_vs_external");

  const Run self = run_headless(dir / L"self", L" --set self_cpu_sets=p --set self_qos=high");

  vi::UndoJournal journal(dir / L"journal");
  vi::procctl::KnobRequest request;
  request.cpu_sets = vi::procctl::CpuSetChoice::POnly;
  request.qos = vi::procctl::QosChoice::High;
  const Run external = run_headless(dir / L"external", L"", request, &journal);
  std::printf("    procctl: %s\n", vi::procctl::to_json(external.knobs).dump(0).c_str());
  VI_CHECK(external.knobs.all_ok());
  // The child has exited: restore() finds it gone and only marks the journal entry restored.
  if (auto r = vi::procctl::restore(external.knobs, journal); !r) fail("restore: " + vi::procctl::to_string(r.error()));
  VI_CHECK(!journal.has_pending());

  const Value& sp_self = at(self.summary, {"self_policy"});
  const Value& sp_ext = at(external.summary, {"self_policy"});
  std::printf("    self:     %s\n    external: %s\n", sp_self.dump(0).c_str(), sp_ext.dump(0).c_str());
  // Run 1 applied the policy itself, run 2 left the process untouched (renderer defaults).
  VI_CHECK(at(sp_self, {"applied", "self_cpu_sets"}) == Value("ok"));
  VI_CHECK(at(sp_self, {"applied", "self_qos"}) == Value("ok"));
  VI_CHECK(at(sp_ext, {"applied", "self_cpu_sets"}) == Value("unchanged"));
  VI_CHECK(at(sp_ext, {"applied", "self_qos"}) == Value("unchanged"));

  // Not vacuous: the policy read back is the performance class's CPU sets and HighQoS (execution-speed throttling
  // controlled and off; processthreadsapi.h PROCESS_POWER_THROTTLING_EXECUTION_SPEED).
  Value p_ids = Value::array();
  for (uint32_t id : vi::runtime::system_topology().performance_class().cpu_set_ids) p_ids.push(id);
  VI_CHECK(at(sp_self, {"achieved", "default_cpu_sets"}) == p_ids);
  const auto control = at(sp_self, {"achieved", "power_throttling", "control_mask"}).as_uint64();
  const auto state = at(sp_self, {"achieved", "power_throttling", "state_mask"}).as_uint64();
  VI_REQUIRE(control && state);
  VI_CHECK((*control & PROCESS_POWER_THROTTLING_EXECUTION_SPEED) != 0);
  VI_CHECK((*state & PROCESS_POWER_THROTTLING_EXECUTION_SPEED) == 0);

  VI_CHECK(at(sp_self, {"achieved"}) == at(sp_ext, {"achieved"}));
  VI_CHECK(at(sp_self, {"achieved_after_run"}) == at(sp_ext, {"achieved_after_run"}));
}
