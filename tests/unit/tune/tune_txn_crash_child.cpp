// Helper child of test_tune_settings_txn: applies a settings transaction on REAL files inside the test's build-tree
// data directory and kills itself with TerminateProcess at the requested stage, so the parent can prove that journal
// recovery restores the original bytes. TerminateProcess (not std::exit) runs no destructor or atexit handler, which is
// exactly what a crash looks like (design critique: crash tests must not use std::exit).
//   tune_txn_crash_child <journal_dir> <settings_file> <backup_dir> <stage: recorded|backed_up|written|none>
#include <cstdio>
#include <string>

#include "vi/core/json_read.h"
#include "vi/core/undo_journal.h"
#include "vi/core/win.h"
#include "vi/tune/settings_txn.h"

int wmain(int argc, wchar_t** argv) {
  if (argc != 5) {
    std::fprintf(stderr, "usage: tune_txn_crash_child <journal_dir> <settings_file> <backup_dir> <stage>\n");
    return 2;
  }
  const std::filesystem::path journal_dir = argv[1];
  const std::filesystem::path settings = argv[2];
  const std::filesystem::path backups = argv[3];
  const std::string stage = vi::to_utf8(argv[4]);
  try {
    vi::UndoJournal journal(journal_dir);
    auto fs = vi::tune::real_file_system();
    vi::tune::GameManifest m;
    m.id = "crash";
    m.display_name = "crash test";
    vi::tune::SettingsFile f;
    f.role = "primary";
    f.format = vi::tune::SettingsFormat::JsonPointer;
    f.path = vi::to_utf8(settings.generic_wstring());
    f.provenance = vi::tune::Provenance::InTree;
    m.settings_files.push_back(f);
    vi::tune::Knob k;
    k.name = "render_scale";
    k.file = "primary";
    k.locator = "/render_scale";
    k.type = vi::tune::KnobType::Number;
    k.range = std::make_pair(0.25, 1.0);
    k.provenance = vi::tune::Provenance::InTree;
    m.knobs.push_back(k);
    vi::tune::PathContext ctx;
    auto plan = vi::tune::plan_settings(m, {{"render_scale", vi::json::Value(0.5)}}, *fs, ctx);
    if (!plan) {
      std::fprintf(stderr, "plan failed: %s\n", plan.error().message.c_str());
      return 3;
    }
    vi::tune::TxnHooks hooks;
    hooks.on_stage = [&](std::string_view s, const vi::tune::FileWrite&) {
      if (s == stage) TerminateProcess(GetCurrentProcess(), 77);
    };
    vi::tune::SettingsTxn txn(journal, fs, backups, hooks);
    if (auto a = txn.apply(*plan, {}); !a) {
      std::fprintf(stderr, "apply failed: %s\n", a.error().message.c_str());
      return 4;
    }
    // stage "none": exit without restoring (also a crash as far as the journal is concerned).
    TerminateProcess(GetCurrentProcess(), 0);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
    return 5;
  }
  return 6;
}
