// vi_tune doctor: a one-screen readiness report with fix-it text. Read-only: it starts no ETW session, changes no
// setting, and opens no process beyond what the telemetry environment fingerprint documents (vi/telemetry/environment.h).
#include <windows.h>
// After windows.h: EVENT_TRACE_PROPERTIES / QueryAllTracesW (evntrace.h), ID3D12Debug / PFN_D3D12_GET_DEBUG_INTERFACE
// (d3d12.h:29954).
#include <d3d12.h>
#include <evntrace.h>

#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <format>

#include "commands.h"
#include "vi/capture/capture.h"
#include "vi/core/fs.h"
#include "vi/core/win.h"
#include "vi/runtime/probe.h"
#include "vi/telemetry/environment.h"

namespace vi::tune::cli {

using json::Value;

namespace {

// Visible ETW session names (QueryAllTracesW; ControlTrace is never called). Without Performance Log Users or an
// elevated token the list holds only the sessions this user may query (Microsoft Learn, QueryAllTracesW remarks).
Value etw_sessions() {
  constexpr ULONG kNameChars = 1024;  // room for a session name and a log file name (the Microsoft Learn example's size)
  constexpr size_t kPropsBytes = sizeof(EVENT_TRACE_PROPERTIES) + 2 * kNameChars * sizeof(wchar_t);
  static_assert(kPropsBytes % alignof(EVENT_TRACE_PROPERTIES) == 0);
  Value out = Value::object();
  Value names = Value::array();
  ULONG capacity = 64, count = 0, status = ERROR_MORE_DATA;
  std::vector<uint64_t> storage;  // 8-byte aligned backing for the property blocks
  for (int attempt = 0; attempt < 4 && status == ERROR_MORE_DATA; ++attempt) {
    storage.assign((kPropsBytes * capacity + 7) / 8, 0);
    std::vector<EVENT_TRACE_PROPERTIES*> ptrs(capacity);
    for (ULONG i = 0; i < capacity; ++i) {
      auto* p = reinterpret_cast<EVENT_TRACE_PROPERTIES*>(reinterpret_cast<std::byte*>(storage.data()) + i * kPropsBytes);
      p->Wnode.BufferSize = static_cast<ULONG>(kPropsBytes);
      p->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
      p->LogFileNameOffset = static_cast<ULONG>(sizeof(EVENT_TRACE_PROPERTIES) + kNameChars * sizeof(wchar_t));
      ptrs[i] = p;
    }
    status = QueryAllTracesW(ptrs.data(), capacity, &count);
    if (status == ERROR_MORE_DATA && count > capacity) {
      capacity = count;
      continue;
    }
    if (status != ERROR_SUCCESS && status != ERROR_MORE_DATA) break;
    for (ULONG i = 0; i < std::min(count, capacity); ++i) {
      const auto* p = ptrs[i];
      if (p->LoggerNameOffset == 0 || p->LoggerNameOffset >= kPropsBytes) continue;
      const auto* name = reinterpret_cast<const wchar_t*>(reinterpret_cast<const std::byte*>(p) + p->LoggerNameOffset);
      names.push(vi::to_utf8(std::wstring_view(name, wcsnlen(name, (kPropsBytes - p->LoggerNameOffset) / sizeof(wchar_t)))));
    }
    status = ERROR_SUCCESS;
  }
  out["query_error"] = status == ERROR_SUCCESS ? Value() : Value(vi::win32_error_string(status));
  // Sessions that consume the same present events as a capture (heuristic, by name): PresentMon tools and other
  // vi_tune capture instances.
  Value competing = Value::array();
  for (const Value& n : *names.as_array()) {
    const std::string& s = *n.as_string();
    if (s.find("PresentMon") != std::string::npos || s.starts_with("VI-Capture-")) competing.push(s);
  }
  out["visible"] = static_cast<uint64_t>(names.as_array()->size());
  out["names"] = std::move(names);
  out["competing"] = std::move(competing);
  return out;
}

// Graphics Tools (OA-5): the in-box D3D12 debug layer ships with that optional feature. Only the OS d3d12.dll is used
// (vi_tune exports no Agility SDK version) and only D3D12GetDebugInterface is called: EnableDebugLayer never is.
Value graphics_tools() {
  Value o = Value::object();
  o["method"] = "D3D12GetDebugInterface(ID3D12Debug) from System32 d3d12.dll, without EnableDebugLayer";
  vi::UniqueModule d3d12(LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
  if (!d3d12) {
    o["present"] = false;
    o["hresult"] = vi::win32_error_string(GetLastError());
    return o;
  }
  const auto get = reinterpret_cast<PFN_D3D12_GET_DEBUG_INTERFACE>(
      reinterpret_cast<void*>(GetProcAddress(d3d12.get(), "D3D12GetDebugInterface")));
  if (!get) {
    o["present"] = false;
    o["hresult"] = "D3D12GetDebugInterface not exported";
    return o;
  }
  void* dbg = nullptr;
  const HRESULT hr = get(__uuidof(ID3D12Debug), &dbg);
  if (dbg) static_cast<IUnknown*>(dbg)->Release();
  char buf[16];
  std::snprintf(buf, sizeof buf, "0x%08lX", static_cast<unsigned long>(hr));
  o["hresult"] = buf;
  o["sdk_component_missing"] = hr == DXGI_ERROR_SDK_COMPONENT_MISSING;
  o["present"] = SUCCEEDED(hr);
  return o;
}

// Pending entries of the undo journal. A missing journal file means none (nothing is created here); an open journal
// held by another vi_tune instance is reported, not waited for.
Value journal_state() {
  Value o = Value::object();
  Value entries = Value::array();
  std::error_code ec;
  const auto dir = UndoJournal::default_dir();
  if (std::filesystem::is_regular_file(dir / std::string(UndoJournal::kFileName), ec)) {
    try {
      UndoJournal j(dir);
      for (const JournalEntry& p : j.pending()) {
        Value e = Value::object();
        e["id"] = p.id;
        e["kind"] = p.kind;
        // settings_file keys are absolute paths (they can contain the user name): the file name only.
        e["what"] = p.kind == "settings_file" ? vi::to_utf8(std::filesystem::path(vi::to_wide(p.key)).filename().wstring()) : p.key;
        entries.push(std::move(e));
      }
    } catch (const std::exception& ex) {
      o["error"] = std::string("cannot open the journal (another vi_tune running?): ") + ex.what();
    }
  }
  o["pending"] = static_cast<uint64_t>(entries.as_array()->size());
  o["entries"] = std::move(entries);
  return o;
}

struct Check {
  std::string id, status, summary, fix;  // status: ok | info | warn | block
  std::vector<std::string> blocks;        // capture modes a "block" status prevents ("etw", "inproc")
};

Value check_json(const Check& c) {
  Value o = Value::object();
  o["id"] = c.id;
  o["status"] = c.status;
  o["summary"] = c.summary;
  o["fix"] = c.fix;
  Value b = Value::array();
  for (const std::string& m : c.blocks) b.push(m);
  o["blocks"] = std::move(b);
  return o;
}

std::string yes_no(const std::optional<bool>& b) { return b ? (*b ? "yes" : "no") : "unknown"; }
Value opt(const std::optional<bool>& b) { return b ? Value(*b) : Value(); }

}  // namespace

int cmd_doctor(Context& ctx, std::span<const std::string> args) {
  auto a = parse_args(args, {{"json", "strict"}, {"capture"}, {}, 0, 0});
  if (!a) return report_error(ctx, a.error());
  const std::string requested = a->value("capture") ? *a->value("capture") : "etw";
  if (requested != "etw" && requested != "inproc" && requested != "auto")
    return report_error(ctx, make_error(ExitCode::usage, "--capture must be etw, inproc or auto"));
  auto env = open_env(ctx, false);
  if (!env) return report_error(ctx, env.error());
  Env& e = **env;
  std::vector<Check> checks;
  Value doc = Value::object();
  doc["schema"] = 1;
  doc["tool"] = "vi_tune doctor";
  doc["requested_capture"] = requested;

  // ---- capture privilege + elevation policy ----
  const capture::PrivilegeReport pr = capture::probe_capture_privilege();
  Value cp = Value::object();
  cp["level"] = capture::to_string(pr.level);
  cp["elevated"] = pr.elevated;
  cp["perf_log_users_member"] = pr.perf_log_users_member;
  cp["admin_deny_only"] = pr.admin_deny_only;
  cp["query_error"] = pr.query_error;
  cp["oa4_satisfied"] = pr.perf_log_users_member;
  doc["capture_privilege"] = std::move(cp);
  {
    Check c{"capture_privilege", "ok", "", "", {}};
    if (pr.level == capture::CapturePrivilege::None) {
      c.status = "block";
      c.blocks = {"etw"};
      c.summary = std::string("live ETW capture unavailable: not in Performance Log Users (OA-4), not elevated") +
                  (pr.admin_deny_only ? " (UAC-filtered administrator)" : "");
      c.fix = pr.owner_action.empty() ? "OA-4: as administrator run  net localgroup \"Performance Log Users\" %USERNAME% /add  then sign out and in"
                                      : pr.owner_action;
    } else {
      c.summary = std::string("live ETW capture allowed (") + capture::to_string(pr.level) + ")";
    }
    checks.push_back(std::move(c));
  }
  const bool elevated = is_elevated(e.s);
  Value ep = Value::object();
  ep["elevated"] = elevated;
  ep["launches_allowed"] = elevated ? "manual only (direct and uri launches exit 7)" : "direct, uri and manual";
  doc["elevation"] = std::move(ep);
  checks.push_back(elevated ? Check{"elevation", "warn", "the token is elevated (or its state is unknown): vi_tune only allows manual launches",
                                    "run vi_tune from an unelevated terminal; join Performance Log Users (OA-4) for capture instead", {}}
                            : Check{"elevation", "ok", "unelevated: vi_tune may launch titles directly or through their platform URI", "", {}});

  // ---- environment fingerprint (read-only) ----
  std::string adapter_desc;
  const auto luid = telemetry::default_adapter_luid(&adapter_desc);
  std::optional<telemetry::EnvironmentFingerprint> fp;
  if (luid) fp = telemetry::query_environment(*luid);
  const Value power_probe = runtime::probe_power();
  const Value* epm = power_probe.find("effective_power_mode");
  Value pw = Value::object();
  pw["ac_online"] = fp ? opt(fp->ac_online) : Value();
  pw["battery_saver_on"] = fp ? opt(fp->battery_saver_on) : Value();
  pw["effective_power_mode"] = epm && epm->as_string() ? *epm->as_string() : Value();
  doc["power"] = std::move(pw);
  if (fp && fp->ac_online == std::optional<bool>(false))
    checks.push_back({"ac_power", "warn", "on battery: results are not comparable with AC runs", "plug in AC power before measuring", {}});
  else
    checks.push_back({"ac_power", fp && fp->ac_online ? "ok" : "info", "AC power: " + (fp ? yes_no(fp->ac_online) : std::string("unknown")), "", {}});
  checks.push_back({"power_mode", "info",
                    "effective power mode: " + (epm && epm->as_string() ? *epm->as_string() : std::string("unknown")) +
                        " (vi_tune changes it only with --power-mode, after a dry run)", "", {}});

  Value hags = Value::object();
  hags["supported"] = fp ? opt(fp->hags.supported) : Value();
  hags["enabled"] = fp ? opt(fp->hags.enabled) : Value();
  hags["error_stage"] = fp ? Value(fp->hags.stage) : Value("no adapter");
  doc["hags"] = std::move(hags);
  checks.push_back({"hags", "info",
                    "hardware-accelerated GPU scheduling: " + (fp ? yes_no(fp->hags.enabled) : std::string("unknown")) +
                        " (the environment gate invalidates runs if it changes mid-sweep)", "", {}});

  Value displays = Value::array();
  uint32_t primary_hz = 0;
  bool mixed = false;
  if (fp) {
    for (const telemetry::DisplayMode& d : fp->displays) {
      Value x = Value::object();
      x["device"] = d.device;
      x["primary"] = d.primary;
      x["width"] = d.width;
      x["height"] = d.height;
      x["refresh_hz"] = d.refresh_hz;
      displays.push(std::move(x));
      if (d.primary) primary_hz = d.refresh_hz;
    }
    for (const telemetry::DisplayMode& d : fp->displays) mixed = mixed || d.refresh_hz != primary_hz;
  }
  const size_t display_count = displays.as_array()->size();
  doc["displays"] = std::move(displays);
  Value refresh = Value::object();
  refresh["primary_hz"] = primary_hz;
  refresh["display_count"] = static_cast<uint64_t>(display_count);
  refresh["mixed_refresh"] = mixed;
  refresh["source"] = "EnumDisplaySettingsW(ENUM_CURRENT_SETTINGS), never DWM timing";
  doc["refresh"] = std::move(refresh);
  {
    std::string s = std::to_string(display_count) + " display(s) attached, primary " + std::to_string(primary_hz) + " Hz";
    if (display_count > 1 || mixed)
      checks.push_back({"displays", "warn", s + (mixed ? " (other displays at a different refresh rate change DWM composition timing)" : ""),
                        "for measurement runs disconnect the extra displays, or set them to the primary's refresh rate", {}});
    else
      checks.push_back({"displays", "ok", s, "", {}});
  }

  Value bg = Value::object();
  bg["wsl_vm_running"] = fp ? Value(fp->wsl_vm_running_heuristic) : Value();
  bg["defender_cpu_s"] = fp && fp->defender_cpu_s ? Value(*fp->defender_cpu_s) : Value();
  bg["defender_window_ms"] = fp ? Value(fp->defender_window_ms) : Value();
  doc["background"] = std::move(bg);
  if (fp && fp->wsl_vm_running_heuristic)
    checks.push_back({"wsl_vm", "warn", "the WSL 2 VM is running (heuristic: vmmem images): background noise", "wsl --shutdown before measuring", {}});
  else
    checks.push_back({"wsl_vm", "ok", "the WSL 2 VM is not running (heuristic)", "", {}});
  if (fp && fp->defender_cpu_s && *fp->defender_cpu_s >= GateConfig{}.defender_active_s)
    checks.push_back({"defender", "warn", std::format("Microsoft Defender used {:.2f} CPU s in a {} ms window (scan in progress?)",
                                                      *fp->defender_cpu_s, fp->defender_window_ms),
                      "wait for the scan to finish; runs during scans are tagged defender_active", {}});
  else
    checks.push_back({"defender", "ok", "Microsoft Defender is quiet", "", {}});

  Value od = Value::object();
  od["documents_on_onedrive"] = fp ? opt(fp->documents_on_onedrive_heuristic) : Value();
  doc["onedrive"] = std::move(od);
  if (fp && fp->documents_on_onedrive_heuristic == std::optional<bool>(true))
    checks.push_back({"onedrive", "warn", "Documents is under OneDrive (heuristic): sync can race settings writes",
                      "pause OneDrive sync while sweeping; vi_tune verifies every write and re-checks after each run", {}});
  else
    checks.push_back({"onedrive", "ok", "Documents is not under OneDrive (heuristic)", "", {}});

  // ---- journal, ETW sessions, Graphics Tools, vendored inputs ----
  Value journal = journal_state();
  const uint64_t pending = *journal.find("pending")->as_uint64();
  if (const Value* err = journal.find("error"))
    checks.push_back({"journal", "warn", *err->as_string(), "let the other vi_tune instance finish", {}});
  else if (pending)
    checks.push_back({"journal", "block", std::to_string(pending) + " unrestored undo-journal entr" + (pending == 1 ? "y" : "ies") +
                                              " from an earlier run (runs and sweeps exit 6)", "vi_tune recover", {"etw", "inproc"}});
  else
    checks.push_back({"journal", "ok", "no pending undo-journal entries", "", {}});
  doc["journal"] = std::move(journal);

  Value sessions = etw_sessions();
  {
    const Value* qe = sessions.find("query_error");
    std::string s = sessions.find("visible")->dump(0) + " ETW session(s) visible" +
                    (pr.level == capture::CapturePrivilege::None ? " (partial view: unprivileged)" : "");
    if (qe && !qe->is_null()) s += "; query failed: " + *qe->as_string();
    const size_t comp = sessions.find("competing")->as_array()->size();
    if (comp)
      checks.push_back({"etw_sessions", "warn", s + "; " + std::to_string(comp) + " other frame-capture session(s) running",
                        "close PresentMon / other capture tools before a sweep", {}});
    else
      checks.push_back({"etw_sessions", "info", s + "; no other frame-capture session seen", "", {}});
  }
  doc["etw_sessions"] = std::move(sessions);

  Value gt = graphics_tools();
  gt["oa5_satisfied"] = gt.find("present")->as_bool() == std::optional<bool>(true);
  if (gt.find("present")->as_bool() == std::optional<bool>(true))
    checks.push_back({"graphics_tools", "ok", "Graphics Tools present: the D3D12 debug layer is available", "", {}});
  else
    checks.push_back({"graphics_tools", "warn",
                      "Graphics Tools absent (OA-5): no D3D12 debug layer, so the stand-in's barrier correctness stays unverified",
                      "OA-5: as administrator add the optional feature: Settings > System > Optional features > Graphics Tools", {}});
  doc["graphics_tools"] = std::move(gt);

  std::error_code ec;
  Value pm = Value::object();
  pm["available"] = capture::presentmon_available();
  pm["commit"] = std::string(capture::presentmon_commit());
  pm["promoted"] = !ctx.repo_dir.empty() && std::filesystem::is_directory(ctx.repo_dir / "third_party" / "GameTechDev__PresentMon", ec);
  checks.push_back(capture::presentmon_available()
                       ? Check{"presentmon", "ok", "PresentMon subset compiled in (" + std::string(capture::presentmon_commit()).substr(0, 8) + ")", "", {}}
                       : Check{"presentmon", "block", "this build has no PresentMon subset", "fetch / promote PresentMon (tools/fetch_deps.py), then rebuild", {"etw"}});
  doc["presentmon"] = std::move(pm);
  Value isa = Value::object();
  size_t xml_files = 0;
  const auto isa_dir = ctx.repo_dir / "third_party" / "amd_isa_xml";
  if (!ctx.repo_dir.empty() && std::filesystem::is_directory(isa_dir, ec))
    for (const auto& f : std::filesystem::recursive_directory_iterator(isa_dir, ec))
      if (f.is_regular_file(ec) && f.path().extension() == L".xml") ++xml_files;
  isa["present"] = xml_files > 0;
  isa["xml_files"] = static_cast<uint64_t>(xml_files);
  doc["isa_xml"] = std::move(isa);
  checks.push_back({"isa_xml", xml_files ? "ok" : "info",
                    xml_files ? "AMD ISA XML present (" + std::to_string(xml_files) + " files; Track B decoder)"
                              : "AMD ISA XML absent (Track B only)",
                    xml_files ? "" : "tools/fetch_deps.py (OA-3)", {}});
  Value rr = Value::object();
  rr["present"] = std::filesystem::is_regular_file(ctx.bin_dir / "refrender.exe", ec);
  checks.push_back(rr.find("present")->as_bool() == std::optional<bool>(true)
                       ? Check{"refrender", "ok", "stand-in renderer present (in-process capture works without OA-4)", "", {}}
                       : Check{"refrender", "block", "refrender.exe missing next to vi_tune", "build the refrender target", {"inproc"}});
  doc["refrender"] = std::move(rr);

  // ---- games (manifests only: knobs_from would run the title's executable) ----
  Value games = Value::array();
  for (const std::string& id : list_game_ids(e)) {
    Value g = Value::object();
    g["id"] = id;
    if (auto m = load_manifest(*e.s.fs, ctx.games_dir, id)) {
      g["learned"] = m->overlay_applied;
      g["process_known"] = !m->process_match.image_names.empty();
      g["writable_knobs"] = static_cast<uint64_t>(m->writable_knob_count());
      g["knobs_from_schema"] = m->knobs_from.has_value();
      g["status"] = !m->process_match.image_names.empty() && (m->writable_knob_count() || m->knobs_from) ? "ready" : "needs learn mode";
    } else {
      g["status"] = "invalid";
      g["error"] = to_string(m.error());
    }
    games.push(std::move(g));
  }
  {
    std::string s;
    for (const Value& g : *games.as_array()) s += (s.empty() ? "" : ", ") + *g.find("id")->as_string() + " (" + *g.find("status")->as_string() + ")";
    checks.push_back({"games", "info", "known games: " + (s.empty() ? std::string("none") : s), "", {}});
  }
  doc["games"] = std::move(games);

  // ---- verdict ----
  auto blocked = [&](const std::string& mode) {
    return std::any_of(checks.begin(), checks.end(), [&](const Check& c) {
      return c.status == "block" && std::find(c.blocks.begin(), c.blocks.end(), mode) != c.blocks.end();
    });
  };
  Value ready = Value::object();
  ready["etw"] = !blocked("etw");
  ready["inproc"] = !blocked("inproc");
  ready["auto"] = !blocked("etw") || !blocked("inproc");
  const bool requested_ok = *ready.find(requested)->as_bool();
  doc["ready"] = std::move(ready);
  Value cj = Value::array();
  Value actions = Value::array();
  for (const Check& c : checks) {
    cj.push(check_json(c));
    if (!c.fix.empty() && c.status != "ok" && c.status != "info") actions.push(c.id + ": " + c.fix);
  }
  doc["checks"] = std::move(cj);
  doc["owner_actions"] = std::move(actions);

  if (a->has("json")) {
    print_json(e.out(), doc);
  } else {
    std::ostream& o = e.out();
    o << "vi_tune doctor (" << (adapter_desc.empty() ? std::string("no GPU adapter") : adapter_desc) << ")\n";
    for (const Check& c : checks) {
      const char* tag = c.status == "ok" ? "[ ok  ]" : c.status == "info" ? "[info ]" : c.status == "warn" ? "[warn ]" : "[BLOCK]";
      o << tag << " " << c.id << ": " << c.summary << "\n";
      if (!c.fix.empty() && c.status != "ok") o << "        fix: " << c.fix << "\n";
    }
    o << "capture readiness: etw " << (doc["ready"].find("etw")->as_bool() == std::optional<bool>(true) ? "ready" : "BLOCKED")
      << ", inproc " << (doc["ready"].find("inproc")->as_bool() == std::optional<bool>(true) ? "ready" : "BLOCKED") << "\n";
  }
  return a->has("strict") && !requested_ok ? 1 : 0;
}

}  // namespace vi::tune::cli
