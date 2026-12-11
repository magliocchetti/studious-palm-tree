#pragma once
// GameAdapter (docs/PHASE1_DESIGN.md "tune_core" (d)): probe, read_settings, plan, apply, restore, launch,
// start_benchmark, collect, shutdown. ManifestAdapter implements all of them generically from a GameManifest;
// register_result_parser(name, fn) adds title-specific result parsers (benchmark.result_parser).
//
// Launch policy: direct -> procctl::launch_direct (never for kernel anti-cheat titles: the manifest loader refuses
// that combination); uri -> procctl::launch_uri (no process handle is ever obtained); manual -> the owner starts the
// game (IOwnerPrompt); then the target is found by process_match through Toolhelp (procctl::wait_for_process). If the
// token is elevated (or its state is unknown) only a manual launch is allowed: vi_tune never launches anything while
// elevated.
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "vi/core/json.h"
#include "vi/core/undo_journal.h"
#include "vi/tune/error.h"
#include "vi/tune/interfaces.h"
#include "vi/tune/manifest.h"
#include "vi/tune/settings_txn.h"

namespace vi::tune {

// Everything vi_tune touches, injected (tests pass fakes; the CLI passes the real_* backends).
struct Services {
  std::shared_ptr<IFileSystem> fs;
  std::shared_ptr<IClock> clock;
  std::shared_ptr<IProcessLauncher> launcher;
  std::shared_ptr<IElevationProbe> elevation;
  std::shared_ptr<ICaptureFactory> capture;
  std::shared_ptr<ITelemetry> telemetry;
  std::shared_ptr<IProcCtl> procctl;
  std::shared_ptr<IOwnerPrompt> prompt;
  CalibrationFn calibration;
  UndoJournal* journal = nullptr;
  PathContext paths;
  std::filesystem::path backup_dir;
  TxnHooks txn_hooks;
};

// Elevation through `s.elevation`, failing closed (an error counts as elevated).
bool is_elevated(const Services& s);
// Registers every vi_tune restorer (settings_file) and the procctl ones (process_state, power_mode) on the journal.
// Call it before UndoJournal::restore_all(): an entry whose kind has no registered restorer stays pending.
void register_restorers(UndoJournal& journal, std::shared_ptr<IFileSystem> fs,
                        std::shared_ptr<procctl::PowerApi> power_api = procctl::system_power_api());

struct ProbeResult {
  bool launchable = false;                 // a non-forbidden launch mode exists and can find its target
  std::vector<std::string> notes;
  json::Value settings_files;              // [{role, file_name, exists, provenance, on_onedrive}]
  json::Value install;                     // [{kind, provenance, file_name | app_id, found}]
  size_t knobs = 0, writable_knobs = 0;
  json::Value to_json() const;
};

struct LaunchRequest {
  std::string launch_mode;  // "" = default
  uint32_t frames = 0, warmup_frames = 0, seconds = 0;
  std::filesystem::path run_dir;
  procctl::KnobRequest pre_resume;  // direct launches: applied before the first instruction runs
  std::chrono::milliseconds find_timeout{120000};
};

using ResultParser =
    std::function<std::expected<json::Value, std::string>(IFileSystem& fs, const std::filesystem::path& run_dir)>;
void register_result_parser(std::string name, ResultParser fn);
const ResultParser* find_result_parser(std::string_view name);

class GameAdapter {
 public:
  virtual ~GameAdapter() = default;
  virtual const GameManifest& manifest() const = 0;
  virtual ProbeResult probe() = 0;
  virtual std::vector<KnobReading> read_settings() = 0;
  virtual std::expected<WritePlan, TuneError> plan(const SettingsDelta& delta) = 0;
  virtual std::expected<void, TuneError> apply(const WritePlan& plan) = 0;
  virtual std::vector<DriftEntry> verify() = 0;
  virtual std::expected<void, TuneError> restore() = 0;
  virtual std::expected<LaunchedProcess, TuneError> launch(const LaunchRequest& req) = 0;
  virtual std::expected<void, TuneError> start_benchmark(const LaunchedProcess& p) = 0;
  virtual std::expected<json::Value, TuneError> collect(const std::filesystem::path& run_dir) = 0;
  // Ends the run: waits for a process that is still running to close (WM_CLOSE, then the owner for manual launches)
  // and releases launcher resources.
  virtual std::expected<void, TuneError> shutdown(LaunchedProcess& p) = 0;
};

class ManifestAdapter final : public GameAdapter {
 public:
  ManifestAdapter(Services& services, GameManifest manifest);
  const GameManifest& manifest() const override { return m_; }
  ProbeResult probe() override;
  std::vector<KnobReading> read_settings() override;
  std::expected<WritePlan, TuneError> plan(const SettingsDelta& delta) override;
  std::expected<void, TuneError> apply(const WritePlan& plan) override;
  std::vector<DriftEntry> verify() override;
  std::expected<void, TuneError> restore() override;
  std::expected<LaunchedProcess, TuneError> launch(const LaunchRequest& req) override;
  std::expected<void, TuneError> start_benchmark(const LaunchedProcess& p) override;
  std::expected<json::Value, TuneError> collect(const std::filesystem::path& run_dir) override;
  std::expected<void, TuneError> shutdown(LaunchedProcess& p) override;

 private:
  Services& s_;
  GameManifest m_;
  std::unique_ptr<SettingsTxn> txn_;
};

// Windows command-line quoting of one argument (the CommandLineToArgvW rules: backslashes are literal unless they
// precede a quote).
std::wstring quote_arg(std::wstring_view arg);

}  // namespace vi::tune
