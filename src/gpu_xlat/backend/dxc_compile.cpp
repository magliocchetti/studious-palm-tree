// HLSL -> DXIL with the pinned DXC (third_party/dxc, deployed beside the executable by vi_copy_runtime_dlls).
// dxcompiler.dll is loaded on first use from the executable's directory only (no search-path planting), so
// executables that never compile do not depend on it.
#include <windows.h>

#include <cstdio>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#include "vi/core/win.h"
#include "vi/gpu_xlat/hlsl_emitter.h"

#if VI_GPU_XLAT_HAVE_DXC
#include <wrl/client.h>

#include <dxcapi.h>
#endif

namespace vi::gpu_xlat::hlsl {

std::vector<std::wstring> dxc_arguments(const Shader& s) {
  // Optimisation: -O3 (Shader::optimization). History, all measured on the Arc 140V (UMD 32.0.101.8860, Agility
  // 1.621) with corpus k07_nested_loop_divergent, seeds 1-3, through vi_gpu_xlat --run:
  //   * Before the salts (hlsl_emitter.h), -O1/-O2/-O3 gave wrong results for every seed, and so did -Od and -O0
  //     under GPU-based validation (VI_D3D12_GBV=1); only -Od and -O0 without validation matched the interpreter.
  //     That is why the backend used to compile at -Od.
  //   * Cause: in the shader the loop-invariant input value v49 is copied into the accumulator v55 when the outer
  //     loop starts. Tracing values into a buffer showed that, after the second outer iteration, v49 held the
  //     accumulator of the first one - the two variables shared storage. The -O3 DXIL is correct (its loop-header
  //     phis for v49 and v55 receive the same value only on the copy edge and stay separate elsewhere), and the
  //     DXIL validator accepted it, so the fault is in the driver's compiler. It appeared both ways tried of giving
  //     two loop-carried variables the same SSA value (the copy, and the same expression written to both) and went
  //     away when one of them was XORed with a run-time zero, hence the salts; other suspects (short-circuit
  //     operands of WaveActiveBallot, selects instead of branches for the phi copies, WaveReadLaneFirst in the
  //     switch, the bfe helpers, the step counter) were each changed with no effect. `vi_gpu_xlat --no-salt
  //     --dxc-opt -O3` on k07 reproduces the fault.
  //   * With the salts, -O3 matches the interpreter for every corpus kernel and seed, with and without GPU-based
  //     validation (test_gpu_xlat_corpus).
  // -Gis: IEEE strictness, so DXC neither contracts a*b+c nor reassociates (the float helpers depend on it).
  // -Zi -Qembed_debug: the design's debug-info policy for translated shaders (PIX can show the emitted HLSL).
  return {L"-T", vi::to_wide(s.profile), L"-E", L"main", L"-HV", L"2021", vi::to_wide(s.optimization), L"-Gis",
          L"-WX", L"-denorm", vi::to_wide(s.denorm), L"-Zi", L"-Qembed_debug"};
}

#if VI_GPU_XLAT_HAVE_DXC

namespace {

using Microsoft::WRL::ComPtr;

std::string hr_text(HRESULT hr) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "HRESULT 0x%08X", static_cast<unsigned>(hr));
  return buf;
}

struct Dxc {
  vi::UniqueModule module;
  DxcCreateInstanceProc create = nullptr;
  std::string error;
};

// Loaded once for the process lifetime: unloading dxcompiler.dll while COM objects may linger is unsafe.
Dxc& dxc() {
  static Dxc d;
  static std::once_flag once;
  std::call_once(once, [] {
    std::wstring exe(MAX_PATH, L'\0');
    for (;;) {
      const DWORD n = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
      if (n == 0) {
        d.error = "GetModuleFileNameW: " + vi::win32_error_string(GetLastError());
        return;
      }
      if (n < exe.size()) {
        exe.resize(n);
        break;
      }
      exe.resize(exe.size() * 2);
    }
    const std::filesystem::path dll = std::filesystem::path(exe).parent_path() / L"dxcompiler.dll";
    d.module.reset(
        LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32));
    if (!d.module) {
      d.error = "dxcompiler.dll not loadable from the executable directory: " + vi::win32_error_string(GetLastError());
      return;
    }
    d.create = reinterpret_cast<DxcCreateInstanceProc>(GetProcAddress(d.module.get(), "DxcCreateInstance"));
    if (d.create == nullptr) d.error = "dxcompiler.dll has no DxcCreateInstance export";
  });
  return d;
}

}  // namespace

std::expected<std::vector<uint8_t>, std::string> compile(const Shader& s) {
  Dxc& d = dxc();
  if (d.create == nullptr) return std::unexpected(d.error);
  ComPtr<IDxcCompiler3> compiler;
  HRESULT hr = d.create(CLSID_DxcCompiler, IID_PPV_ARGS(&compiler));
  if (FAILED(hr)) return std::unexpected("DxcCreateInstance(CLSID_DxcCompiler): " + hr_text(hr));

  DxcBuffer src{};
  src.Ptr = s.source.data();
  src.Size = s.source.size();
  src.Encoding = DXC_CP_UTF8;
  const std::vector<std::wstring> args = dxc_arguments(s);
  std::vector<LPCWSTR> argv;
  for (const std::wstring& a : args) argv.push_back(a.c_str());
  ComPtr<IDxcResult> result;
  hr = compiler->Compile(&src, argv.data(), static_cast<UINT32>(argv.size()), nullptr, IID_PPV_ARGS(&result));
  if (FAILED(hr)) return std::unexpected("IDxcCompiler3::Compile: " + hr_text(hr));
  HRESULT status = S_OK;
  result->GetStatus(&status);
  if (FAILED(status)) {
    std::string msg = s.name + ": DXC failed (" + hr_text(status) + ")";
    ComPtr<IDxcBlobUtf8> errors;
    if (SUCCEEDED(result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&errors), nullptr)) && errors &&
        errors->GetStringLength() != 0) {
      msg += ": " + std::string(errors->GetStringPointer(), errors->GetStringLength());
    }
    return std::unexpected(msg);
  }
  ComPtr<IDxcBlob> object;
  hr = result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&object), nullptr);
  if (FAILED(hr) || !object || object->GetBufferSize() == 0) {
    return std::unexpected(s.name + ": DXC produced no object (" + hr_text(hr) + ")");
  }
  const auto* p = static_cast<const uint8_t*>(object->GetBufferPointer());
  return std::vector<uint8_t>(p, p + object->GetBufferSize());
}

#else

std::expected<std::vector<uint8_t>, std::string> compile(const Shader&) {
  return std::unexpected(std::string("vi_gpu_xlat was built without DXC (third_party/dxc; run tools/fetch_deps.py)"));
}

#endif

}  // namespace vi::gpu_xlat::hlsl
