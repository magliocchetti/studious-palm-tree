#pragma once
// BackgroundShaper — OPT-IN (default OFF) de-prioritisation of the owner's OTHER processes while a game runs.
//
// Hardware reason (Core Ultra 7 258V): the CPU, the Arc 140V and the NPU share one SoC power budget (17 W base,
// 37 W maximum turbo: docs/KNOWLEDGE_INDEX.md, Intel ARK), and the 12 MiB L3 is reachable only from the 4 P-cores (the
// LP-E cluster's last-level cache is its 4 MiB L2: config/hardware_profile.json, cpu.classes[].llc_bytes). Moving
// background work to EcoQoS on the efficiency cores frees package power and P-core/L3 capacity for the game.
//
//   plan(target, cfg) -> ShapePlan     NO side effects. The exclusion lists are built from a Toolhelp snapshot alone
//                                      (no handle to the target, its process tree or any name-excluded process);
//                                      only the remaining candidates get a short-lived T1 open (create_time, token
//                                      user) and a T3 open that is closed at once (to exclude processes that would
//                                      return ACCESS_DENIED, and to read the current state). Nothing is set.
//   apply(plan)                        per process: re-reads the state, re-derives the change (a field whose
//                                      precondition stopped holding is dropped), journal record (kind
//                                      "process_state", key pid:create_time) FIRST, then the change, then a read-back.
//   restore()                          puts every journaled "before" back; processes that exited or whose PID was
//                                      reused are skipped.
//
// Candidates: same token user (OpenProcessToken + TokenUser) AND same session. Never shaped:
//   * system, shell and input processes (System, smss, csrss, wininit, winlogon, services, lsass, dwm, audiodg,
//     fontdrvhost, explorer, sihost, ctfmon, TextInputHost, ShellExperienceHost, StartMenuExperienceHost, conhost,
//     OpenConsole, WindowsTerminal, ...) — EcoQoS on input-method processes can add input latency;
//   * anti-cheat: BEService*, EasyAntiCheat*, start_protected_game.exe;
//   * PresentMon*, vi_*, and this process's own tree (itself, its ancestors — the console host chain — and its
//     descendants unless allow_own_descendants is set);
//   * the target, its descendants AND its ancestors (the launcher chain);
//   * the manifest's launcher_images (e.g. steam.exe, steamwebhelper.exe);
//   * any process that returns ACCESS_DENIED.
// Changes: EcoQoS (ControlMask = StateMask = EXECUTION_SPEED; the timer-resolution bits are kept), process default
// CPU sets = the efficiency class, optionally BELOW_NORMAL priority (only from NORMAL) and MEMORY_PRIORITY_LOW (only
// when currently higher).
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "vi/procctl/procctl.h"

namespace vi::procctl {

struct ShaperConfig {
  bool eco_qos = true;
  bool efficiency_cpu_sets = true;
  bool below_normal_priority = false;
  bool low_memory_priority = false;
  std::vector<std::wstring> launcher_images;  // manifest launcher_images (file names, case-insensitive, .exe optional)
  std::vector<std::wstring> extra_exclusions;  // more image names to leave alone
  // Allow-list mode: when set, ONLY these PIDs can be candidates (every exclusion still applies). Tests use it so
  // that nothing but test-spawned children is ever touched.
  std::optional<std::vector<uint32_t>> allow_pids;
  // Lets this process's own descendants be shaped (tests: the children ARE descendants of the test). Default false.
  bool allow_own_descendants = false;
};

struct ShapeEntry {
  ProcessIdentity identity;
  ProcessState before;    // full state read at plan time (T1)
  ProcessState intended;  // ONLY the fields that will change
};

struct ShapeExclusion {
  uint32_t pid = 0;
  std::wstring image_name;
  std::string reason;
};

struct ShapePlan {
  ProcessIdentity target;
  std::vector<ShapeEntry> entries;
  std::vector<ShapeExclusion> excluded;  // allow-list mode: only allow-listed PIDs are listed
  uint32_t not_allow_listed = 0;         // allow-list mode: processes skipped because they are not allow-listed
};
json::Value to_json(const ShapePlan& p);
// Dry-run text: one line per entry ("pid image: qos ... -> eco, cpu_sets [...] -> [...]").
std::string describe(const ShapePlan& p);

// No journal_id and no error: nothing was left to change when apply() re-read the process.
struct ShapeApplied {
  ProcessIdentity identity;
  std::optional<uint64_t> journal_id;
  ProcessState before;    // read through the T3 handle just before the change (journaled)
  ProcessState achieved;  // read back after the change (only the changed fields)
  Error error;
};
struct ShapeRestored {
  ProcessIdentity identity;
  RestoreOutcome outcome = RestoreOutcome::Restored;
  Error error;
};

class BackgroundShaper {
 public:
  explicit BackgroundShaper(UndoJournal& journal) : journal_(journal) {}
  BackgroundShaper(const BackgroundShaper&) = delete;
  BackgroundShaper& operator=(const BackgroundShaper&) = delete;

  ShapePlan plan(const ProcessIdentity& target, const ShaperConfig& cfg) const;
  std::vector<ShapeApplied> apply(const ShapePlan& plan);
  std::vector<ShapeRestored> restore();  // newest first

  const std::vector<ShapeApplied>& applied() const { return applied_; }

 private:
  UndoJournal& journal_;
  std::vector<ShapeApplied> applied_;
};

// True when `image_name` is on the built-in never-shape list (system/shell/input, anti-cheat, PresentMon*, vi_*).
// Returns the reason, or nullopt.
std::optional<std::string> builtin_exclusion(std::wstring_view image_name);

// Process-tree helpers used for EXCLUSION. Unlike ancestors()/descendants() (which accept a link only when both
// create_times are known), a link here is rejected only when both create_times are known and the parent is provably
// later (PID reuse): an unknown create_time — e.g. a protected game that refuses even a T1 open — never breaks the
// chain, because wrongly EXCLUDING a process is the safe error for the shaper. PIDs from `snapshot`.
std::vector<uint32_t> exclusion_ancestors(const ProcessIdentity& id, const std::vector<ProcessInfo>& snapshot);
std::vector<uint32_t> exclusion_descendants(const ProcessIdentity& id, const std::vector<ProcessInfo>& snapshot);

}  // namespace vi::procctl
