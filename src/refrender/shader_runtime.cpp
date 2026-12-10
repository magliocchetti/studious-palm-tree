#include "shader_runtime.h"

#include <windows.h>
#include <wrl/client.h>

#include <dxcapi.h>

#include <cstdio>
#include <filesystem>
#include <iterator>
#include <mutex>
#include <random>

#include "refrender_hlsl_sources.h"  // generated at configure time: kCommonHlsli, kScenePsHlsl
#include "vi/core/timer.h"
#include "vi/core/win.h"

namespace vi::refrender::detail {

namespace {

using Microsoft::WRL::ComPtr;

std::filesystem::path exe_dir() {
  std::wstring buf(MAX_PATH, L'\0');
  for (;;) {
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (n == 0) return {};
    if (n < buf.size()) {
      buf.resize(n);
      break;
    }
    buf.resize(buf.size() * 2);
  }
  return std::filesystem::path(buf).parent_path();
}

struct Dxc {
  vi::UniqueModule module;
  DxcCreateInstanceProc create = nullptr;
  std::string error;
};

// Loaded once and kept for the process lifetime (unloading dxcompiler.dll while COM objects may linger is unsafe).
Dxc& dxc() {
  static Dxc d;
  static std::once_flag once;
  std::call_once(once, [] {
    const std::filesystem::path p = exe_dir() / L"dxcompiler.dll";
    d.module.reset(LoadLibraryExW(p.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32));
    if (!d.module) {
      d.error = "dxcompiler.dll not loadable from the executable directory: " + vi::win32_error_string(GetLastError());
      return;
    }
    d.create = reinterpret_cast<DxcCreateInstanceProc>(GetProcAddress(d.module.get(), "DxcCreateInstance"));
    if (!d.create) d.error = "dxcompiler.dll has no DxcCreateInstance export";
  });
  return d;
}

std::string hr_text(HRESULT hr) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "HRESULT 0x%08X", static_cast<unsigned>(hr));
  return buf;
}

}  // namespace

uint32_t random_salt() {
  std::random_device rd;  // MSVC: OS cryptographic RNG
  std::uniform_int_distribution<uint32_t> dist(1u, 0xFFFFFFFEu);
  return dist(rd);
}

std::expected<RuntimeShader, std::string> compile_scene_ps(uint32_t salt) {
  Dxc& d = dxc();
  if (!d.create) return std::unexpected(d.error);
  vi::Stopwatch sw;
  ComPtr<IDxcCompiler3> compiler;
  HRESULT hr = d.create(CLSID_DxcCompiler, IID_PPV_ARGS(&compiler));
  if (FAILED(hr)) return std::unexpected("DxcCreateInstance(CLSID_DxcCompiler): " + hr_text(hr));

  // The runtime source is common.hlsli followed by scene_ps.hlsl; VI_RUNTIME_COMPILE skips the #include.
  std::string src(reinterpret_cast<const char*>(kCommonHlsli), sizeof kCommonHlsli);
  src += "\n";
  src.append(reinterpret_cast<const char*>(kScenePsHlsl), sizeof kScenePsHlsl);
  DxcBuffer buf{};
  buf.Ptr = src.data();
  buf.Size = src.size();
  buf.Encoding = DXC_CP_UTF8;

  const std::wstring salt_def = L"VI_SALT=" + std::to_wstring(salt) + L"u";
  LPCWSTR args[] = {L"-T",  L"ps_6_6", L"-E", L"main", L"-HV", L"2021", L"-WX", L"-O3", L"-Qstrip_debug",
                    L"-Qstrip_reflect", L"-D", L"VI_RUNTIME_COMPILE=1", L"-D", salt_def.c_str()};
  ComPtr<IDxcResult> result;
  hr = compiler->Compile(&buf, args, static_cast<UINT32>(std::size(args)), nullptr, IID_PPV_ARGS(&result));
  if (FAILED(hr)) return std::unexpected("IDxcCompiler3::Compile: " + hr_text(hr));
  HRESULT status = S_OK;
  result->GetStatus(&status);
  if (FAILED(status)) {
    std::string msg = "scene_ps runtime compile failed (" + hr_text(status) + ")";
    ComPtr<IDxcBlobUtf8> errors;
    if (SUCCEEDED(result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&errors), nullptr)) && errors &&
        errors->GetStringLength())
      msg += ": " + std::string(errors->GetStringPointer(), errors->GetStringLength());
    return std::unexpected(msg);
  }
  ComPtr<IDxcBlob> object;
  hr = result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&object), nullptr);
  if (FAILED(hr) || !object || object->GetBufferSize() == 0)
    return std::unexpected("scene_ps runtime compile produced no object (" + hr_text(hr) + ")");
  RuntimeShader out;
  const auto* p = static_cast<const uint8_t*>(object->GetBufferPointer());
  out.dxil.assign(p, p + object->GetBufferSize());
  out.compile_ms = sw.elapsed_ms();
  return out;
}

}  // namespace vi::refrender::detail
