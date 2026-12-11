// refrender --dump-settings-schema (vi_tune's runtime contract) lists the SDK-backed features with their setting
// mapping and availability: xess_sr (upscaler=xess_sr), xefg (frame_gen=on, requires xell=on), xell (xell=on) and
// dstorage (streaming=on). A feature is available exactly when its runtime DLLs sit next to the executable, and an
// unavailable one says why; selecting it then exits 5.
#include <windows.h>

#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

#include "refrender_test_util.h"
#include "vi/core/d3d12_agility.h"
#include "vi/core/json_read.h"
#include "vi/refrender/feature.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::refrender;
using namespace vi::refrender::test;
using vi::json::Value;

namespace {

struct Expected {
  FeatureKind kind;
  std::string value;    // value of setting_key(kind) that selects the feature
  std::string feature;  // registered name
  std::vector<const wchar_t*> dlls;
  std::string requires_key;  // empty: no requirement
};

const std::vector<Expected>& expected() {
  static const std::vector<Expected> e = {
      {FeatureKind::Upscaler, "xess_sr", "xess_sr", {L"libxess.dll"}, ""},
      {FeatureKind::PresentPath, "on", "xefg", {L"libxess_fg.dll"}, "xell"},
      {FeatureKind::LatencyHook, "on", "xell", {L"libxell.dll"}, ""},
      {FeatureKind::Streamer, "on", "dstorage", {L"dstorage.dll", L"dstoragecore.dll"}, ""},
  };
  return e;
}

// Runs `exe args` and captures stdout, like run_refrender_exe for an executable outside the test's directory.
std::optional<ProcessResult> run_exe(const std::filesystem::path& exe, const std::wstring& args) {
  SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
  HANDLE rd = nullptr, wr = nullptr;
  if (!CreatePipe(&rd, &wr, &sa, 0)) return std::nullopt;
  vi::UniqueHandle read_end(rd), write_end(wr);
  SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
  STARTUPINFOW si{};
  si.cb = sizeof si;
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = wr;
  si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  std::wstring cmd = L"\"" + exe.wstring() + L"\" " + args;
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
    return std::nullopt;
  vi::UniqueHandle proc(pi.hProcess), thread(pi.hThread);
  write_end.reset();  // the child holds the only write handle now: ReadFile ends at its exit
  ProcessResult r;
  char chunk[4096];
  DWORD got = 0;
  while (ReadFile(read_end.get(), chunk, sizeof chunk, &got, nullptr) && got > 0) r.out.append(chunk, got);
  WaitForSingleObject(proc.get(), 120000);
  GetExitCodeProcess(proc.get(), &r.exit_code);
  return r;
}

bool dlls_present(const Expected& e) {
  for (const wchar_t* d : e.dlls) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(exe_dir() / d, ec)) return false;
  }
  return true;
}

const Value* named(const Value& array, const char* field, const std::string& name) {
  for (const Value& v : *array.as_array())
    if (*v.find(field)->as_string() == name) return &v;
  return nullptr;
}

void check_schema(const Value& schema) {
  for (const Expected& e : expected()) {
    const std::string key(setting_key(e.kind));
    const Value* k = named(*schema.find("keys"), "name", key);
    VI_REQUIRE(k != nullptr);
    bool in_enum = false;
    for (const Value& v : *k->find("enum")->as_array()) in_enum |= *v.as_string() == e.value;
    VI_CHECK(in_enum);
    const Value* v = named(*k->find("values"), "name", e.value);
    if (!v) std::printf("  %s=%s missing from the schema\n", key.c_str(), e.value.c_str());
    VI_REQUIRE(v != nullptr);
    VI_CHECK_EQ(*v->find("feature")->as_string(), e.feature);
    const bool available = v->find("available")->as_bool().value_or(false);
    VI_CHECK_EQ(available, dlls_present(e));
    VI_CHECK_EQ(available, v->find("reason")->as_string()->empty());
    const vi::json::Array& req = *v->find("requires")->as_array();
    if (e.requires_key.empty()) {
      VI_CHECK(req.empty());
    } else {
      VI_REQUIRE(req.size() == 1);
      VI_CHECK_EQ(*req[0].find("key")->as_string(), e.requires_key);
      VI_CHECK_EQ(*req[0].find("value")->as_string(), std::string("on"));
    }

    const Value* f = named(*schema.find("features"), "name", e.feature);
    VI_REQUIRE(f != nullptr);
    VI_CHECK_EQ(*f->find("kind")->as_string(), std::string(to_string(e.kind)));
    VI_CHECK_EQ(*f->find("setting_key")->as_string(), key);
    VI_CHECK_EQ(*f->find("setting_value")->as_string(), e.value);
    VI_CHECK_EQ(f->find("available")->as_bool().value_or(!available), available);
    VI_CHECK(!f->find("description")->as_string()->empty());
  }
}

}  // namespace

VI_TEST(exe_schema_lists_wave3_features_with_availability) {
  ensure_test_data_dir();
  auto r = run_refrender_exe(L"--dump-settings-schema");
  VI_REQUIRE(r.has_value());
  VI_CHECK_EQ(r->exit_code, 0ul);
  const auto schema = vi::json::parse(r->out);
  VI_REQUIRE(schema.has_value());
  check_schema(*schema);
}

// refrender.exe copied alone into an empty directory (no SDK DLLs, no Agility runtime): the schema lists all four
// features as unavailable with a reason, and selecting any of them exits 5 while the settings are validated, before a
// device exists.
VI_TEST(exe_without_sdk_dlls_marks_unavailable_and_exits_5) {
  const std::filesystem::path dir = ensure_test_data_dir() / "no_sdk_dlls";
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::filesystem::create_directories(dir, ec);
  const std::filesystem::path exe = dir / "refrender.exe";
  VI_REQUIRE(std::filesystem::copy_file(exe_dir() / "refrender.exe", exe, ec) && !ec);

  const auto dump = run_exe(exe, L"--dump-settings-schema");
  VI_REQUIRE(dump.has_value());
  VI_CHECK_EQ(dump->exit_code, 0ul);
  const auto schema = vi::json::parse(dump->out);
  VI_REQUIRE(schema.has_value());
  for (const Expected& e : expected()) {
    const Value* f = named(*schema->find("features"), "name", e.feature);
    VI_REQUIRE(f != nullptr);
    VI_CHECK(!f->find("available")->as_bool().value_or(true));
    VI_CHECK(f->find("reason")->as_string()->find("not found next to the executable") != std::string::npos);
  }

  for (const wchar_t* args : {L"--set upscaler=xess_sr --headless 1", L"--set xell=on --headless 1",
                              L"--set streaming=on --headless 1", L"--set frame_gen=on --set xell=on --headless 1"}) {
    const auto r = run_exe(exe, args);
    VI_REQUIRE(r.has_value());
    if (r->exit_code != static_cast<DWORD>(kExitFeatureUnavailable))
      std::printf("  %ls -> exit %lu\n", args, r->exit_code);
    VI_CHECK_EQ(r->exit_code, static_cast<DWORD>(kExitFeatureUnavailable));
  }
}

VI_TEST(in_process_registry_matches) {
  check_schema(dump_settings_schema());
  for (const Expected& e : expected()) {
    const FeatureRegistration* reg = find_feature_by_name(e.kind, e.feature);
    VI_REQUIRE(reg != nullptr);
    VI_CHECK(reg->factory != nullptr);
    VI_CHECK(find_feature(e.kind, e.value) == reg);
  }
}
