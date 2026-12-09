#include "vi/gpu/device.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "vi/core/log.h"

namespace vi::gpu {

// ---------------------------------------------------------------------------------------------------
// Error / string helpers
// ---------------------------------------------------------------------------------------------------
std::string hr_string(HRESULT hr) { return vi::log::hresult_string(hr); }

void throw_hr(HRESULT hr, const char* expr, const char* file, int line) {
  const char* base = file;
  for (const char* p = file; *p; ++p)
    if (*p == '/' || *p == '\\') base = p + 1;
  throw GpuError(std::string(expr) + " failed: " + hr_string(hr) + " (" + base + ":" + std::to_string(line) + ")",
                 hr);
}

std::string to_utf8(std::wstring_view w) {
  if (w.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
  if (n <= 0) return {};
  std::string s(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
  return s;
}

std::wstring to_wide(std::string_view s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring w(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

std::string feature_level_string(D3D_FEATURE_LEVEL fl) {
  switch (fl) {
    case D3D_FEATURE_LEVEL_12_2: return "12_2";
    case D3D_FEATURE_LEVEL_12_1: return "12_1";
    case D3D_FEATURE_LEVEL_12_0: return "12_0";
    case D3D_FEATURE_LEVEL_11_1: return "11_1";
    case D3D_FEATURE_LEVEL_11_0: return "11_0";
    default: break;
  }
  char buf[32];
  std::snprintf(buf, sizeof buf, "0x%X", static_cast<unsigned>(fl));
  return buf;
}

std::string shader_model_string(D3D_SHADER_MODEL sm) {
  if (sm == D3D_SHADER_MODEL_NONE) return "none";
  const unsigned v = static_cast<unsigned>(sm);
  return std::to_string(v >> 4) + "." + std::to_string(v & 0xF);
}

namespace {

bool env_flag(const char* name) {
  char buf[16] = {};
  const DWORD n = GetEnvironmentVariableA(name, buf, sizeof buf);
  if (n == 0 || n >= sizeof buf) return false;
  return std::strcmp(buf, "1") == 0 || _stricmp(buf, "true") == 0 || _stricmp(buf, "on") == 0;
}

std::wstring module_path(HMODULE m) {
  std::wstring path(MAX_PATH, L'\0');
  for (;;) {
    const DWORD n = GetModuleFileNameW(m, path.data(), static_cast<DWORD>(path.size()));
    if (n == 0) return {};
    if (n < path.size()) {
      path.resize(n);
      return path;
    }
    if (path.size() > 32768) return {};
    path.resize(path.size() * 2);
  }
}

// File version (VS_FIXEDFILEINFO) of a module on disk. Returns false if no version resource.
bool file_version(const std::wstring& path, uint64_t& raw, std::string& text) {
  DWORD handle = 0;
  const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &handle);
  if (size == 0) return false;
  std::vector<std::byte> data(size);
  if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return false;
  VS_FIXEDFILEINFO* ffi = nullptr;
  UINT len = 0;
  if (!VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&ffi), &len) || !ffi ||
      len < sizeof(VS_FIXEDFILEINFO) || ffi->dwSignature != 0xFEEF04BDu)
    return false;
  raw = (static_cast<uint64_t>(ffi->dwFileVersionMS) << 32) | ffi->dwFileVersionLS;
  text = std::to_string(HIWORD(ffi->dwFileVersionMS)) + "." + std::to_string(LOWORD(ffi->dwFileVersionMS)) + "." +
         std::to_string(HIWORD(ffi->dwFileVersionLS)) + "." + std::to_string(LOWORD(ffi->dwFileVersionLS));
  return true;
}

void detect_runtime(RuntimeInfo& rt) {
  rt.header_sdk_version = D3D12_SDK_VERSION;

  // Exports of the host executable (VI_D3D12_AGILITY_SDK_EXPORTS). These are data exports, so the
  // GetProcAddress result is the address of the variable, not a function.
  HMODULE exe = GetModuleHandleW(nullptr);
  if (exe) {
    const FARPROC ver = GetProcAddress(exe, "D3D12SDKVersion");
    const FARPROC path = GetProcAddress(exe, "D3D12SDKPath");
    if (ver) {
      rt.exe_exports_found = true;
      rt.exe_sdk_version = *reinterpret_cast<const unsigned int*>(ver);
    }
    if (path) {
      const char* const* p = reinterpret_cast<const char* const*>(path);
      if (*p) rt.exe_sdk_path = *p;
    }
  }

  std::filesystem::path exe_dir = std::filesystem::path(module_path(exe)).parent_path();
  const std::filesystem::path expected = exe_dir / L"D3D12" / L"D3D12Core.dll";
  rt.exe_local_d3d12core = to_utf8(expected.wstring());
  std::error_code ec;
  rt.exe_local_d3d12core_present = std::filesystem::is_regular_file(expected, ec);
  if (rt.exe_local_d3d12core_present) {
    uint64_t raw = 0;
    file_version(expected.wstring(), raw, rt.exe_local_d3d12core_version);
  }

  if (HMODULE core = GetModuleHandleW(L"D3D12Core.dll")) {
    rt.d3d12core_loaded = true;
    const std::wstring loaded = module_path(core);
    rt.d3d12core_path = to_utf8(loaded);
    file_version(loaded, rt.d3d12core_version_raw, rt.d3d12core_version);
    if (rt.exe_local_d3d12core_present) {
      // equivalent() compares file identity (volume + file index), immune to case/short-name/\\?\ forms.
      rt.agility_exe_local = std::filesystem::equivalent(expected, std::filesystem::path(loaded), ec) && !ec;
    }
  }
  if (HMODULE layers = GetModuleHandleW(L"d3d12SDKLayers.dll")) rt.sdk_layers_path = to_utf8(module_path(layers));
}

const char* severity_name(D3D12_MESSAGE_SEVERITY s) {
  switch (s) {
    case D3D12_MESSAGE_SEVERITY_CORRUPTION: return "CORRUPTION";
    case D3D12_MESSAGE_SEVERITY_ERROR: return "ERROR";
    case D3D12_MESSAGE_SEVERITY_WARNING: return "WARNING";
    case D3D12_MESSAGE_SEVERITY_INFO: return "INFO";
    case D3D12_MESSAGE_SEVERITY_MESSAGE: return "MESSAGE";
    default: return "?";
  }
}

}  // namespace

DeviceOptions DeviceOptions::from_env() {
  DeviceOptions o;
  o.gpu_based_validation = env_flag("VI_D3D12_GBV");
  o.debug_layer = env_flag("VI_D3D12_DEBUG") || o.gpu_based_validation;
  return o;
}

vi::json::Value AdapterInfo::to_json() const {
  vi::json::Value v;
  char hex[16];
  v["name"] = name;
  std::snprintf(hex, sizeof hex, "0x%04X", vendor_id);
  v["vendor_id"] = hex;
  std::snprintf(hex, sizeof hex, "0x%04X", device_id);
  v["device_id"] = hex;
  std::snprintf(hex, sizeof hex, "0x%08X", subsys_id);
  v["subsys_id"] = hex;
  v["revision"] = revision;
  v["dedicated_video_memory_bytes"] = dedicated_video_memory;
  v["dedicated_system_memory_bytes"] = dedicated_system_memory;
  v["shared_system_memory_bytes"] = shared_system_memory;
  v["software"] = (flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
  v["umd_version"] = umd_version_valid ? vi::json::Value(umd_version) : vi::json::Value("unavailable");
  return v;
}

vi::json::Value RuntimeInfo::to_json() const {
  vi::json::Value v;
  v["d3d12core_loaded"] = d3d12core_loaded;
  v["d3d12core_path"] = d3d12core_path;
  v["d3d12core_file_version"] = d3d12core_version;
  v["agility_exe_local_loaded"] = agility_exe_local;
  v["exe_local_d3d12core_path"] = exe_local_d3d12core;
  v["exe_local_d3d12core_present"] = exe_local_d3d12core_present;
  v["exe_local_d3d12core_file_version"] = exe_local_d3d12core_version;
  v["exe_exports_found"] = exe_exports_found;
  v["exe_D3D12SDKVersion"] = exe_sdk_version;
  v["exe_D3D12SDKPath"] = exe_sdk_path;
  v["header_D3D12_SDK_VERSION"] = header_sdk_version;
  v["device_configuration_available"] = device_configuration_available;
  if (device_configuration_available) v["device_configuration_sdk_version"] = device_configuration_sdk_version;
  v["sdk_layers_path"] = sdk_layers_path;
  v["debug_layer_requested"] = debug_layer_requested;
  if (!debug_layer_error.empty()) v["debug_layer_error"] = debug_layer_error;
  v["debug_layer"] = debug_layer;
  v["gpu_based_validation"] = gpu_based_validation;
  v["dxgi_debug_factory"] = dxgi_debug_factory;
  v["info_queue_callback"] = info_queue_callback;
  return v;
}

AdapterInfo query_adapter_info(IDXGIAdapter1* adapter) {
  AdapterInfo info;
  DXGI_ADAPTER_DESC1 d{};
  if (SUCCEEDED(adapter->GetDesc1(&d))) {
    d.Description[127] = L'\0';
    info.name = to_utf8(d.Description);
    info.vendor_id = d.VendorId;
    info.device_id = d.DeviceId;
    info.subsys_id = d.SubSysId;
    info.revision = d.Revision;
    info.dedicated_video_memory = d.DedicatedVideoMemory;
    info.dedicated_system_memory = d.DedicatedSystemMemory;
    info.shared_system_memory = d.SharedSystemMemory;
    info.luid = d.AdapterLuid;
    info.flags = d.Flags;
  }
  // UMD version: the documented way is CheckInterfaceSupport(IDXGIDevice), which returns the user-mode
  // driver version as a 64-bit a.b.c.d (16 bits each) even though D3D10+ interfaces are not "supported".
  LARGE_INTEGER umd{};
  if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd))) {
    info.umd_version_valid = true;
    info.umd_version_raw = static_cast<uint64_t>(umd.QuadPart);
    const auto hi = static_cast<uint32_t>(umd.HighPart);
    const uint32_t lo = umd.LowPart;
    info.umd_version = std::to_string(hi >> 16) + "." + std::to_string(hi & 0xFFFF) + "." +
                       std::to_string(lo >> 16) + "." + std::to_string(lo & 0xFFFF);
  }
  return info;
}

// ---------------------------------------------------------------------------------------------------
// Device
// ---------------------------------------------------------------------------------------------------
void __stdcall Device::on_debug_message(D3D12_MESSAGE_CATEGORY, D3D12_MESSAGE_SEVERITY severity,
                                        D3D12_MESSAGE_ID id, LPCSTR description, void* context) {
  auto* self = static_cast<Device*>(context);
  switch (severity) {
    case D3D12_MESSAGE_SEVERITY_CORRUPTION:
    case D3D12_MESSAGE_SEVERITY_ERROR:
      if (self) self->validation_errors_.fetch_add(1);
      VI_WARN("D3D12 %s [%d]: %s", severity_name(severity), static_cast<int>(id), description ? description : "");
      break;
    case D3D12_MESSAGE_SEVERITY_WARNING:
      if (self) self->validation_warnings_.fetch_add(1);
      VI_WARN("D3D12 %s [%d]: %s", severity_name(severity), static_cast<int>(id), description ? description : "");
      break;
    default:
      VI_DEBUG("D3D12 %s [%d]: %s", severity_name(severity), static_cast<int>(id), description ? description : "");
      break;
  }
}

std::unique_ptr<Device> Device::create(const DeviceOptions& options) {
  std::unique_ptr<Device> dev(new Device());
  RuntimeInfo& rt = dev->runtime_;

  // Debug layer must be enabled before the device exists. With the Agility SDK the layer is the
  // redistributed d3d12SDKLayers.dll next to D3D12Core.dll (copied by vi_copy_runtime_dlls).
  if (options.debug_layer || options.gpu_based_validation) {
    rt.debug_layer_requested = true;
    ComPtr<ID3D12Debug> debug;
    const HRESULT hr = D3D12GetDebugInterface(IID_PPV_ARGS(&debug));
    if (SUCCEEDED(hr)) {
      debug->EnableDebugLayer();
      rt.debug_layer = true;
      if (options.gpu_based_validation) {
        ComPtr<ID3D12Debug1> debug1;
        if (SUCCEEDED(debug.As(&debug1))) {
          debug1->SetEnableGPUBasedValidation(TRUE);
          rt.gpu_based_validation = true;
        } else {
          VI_WARN("GPU-based validation requested but ID3D12Debug1 unavailable");
        }
      }
    } else {
      // Observed on the target (Agility 1.621, no Graphics Tools optional feature): 0x887A002D
      // DXGI_ERROR_SDK_COMPONENT_MISSING even with d3d12SDKLayers.dll present in <exe>\D3D12\.
      rt.debug_layer_error = hr_string(hr);
      VI_WARN("D3D12 debug layer requested but unavailable: %s", rt.debug_layer_error.c_str());
    }
  }

  // DXGI factory (debug flag needs the Graphics Tools optional feature: fall back silently-ish).
  {
    HRESULT hr = E_FAIL;
    if (options.debug_layer) {
      hr = CreateDXGIFactory2(DXGI_CREATE_FACTORY_DEBUG, IID_PPV_ARGS(&dev->factory_));
      if (SUCCEEDED(hr)) rt.dxgi_debug_factory = true;
      else VI_WARN("DXGI debug factory unavailable (%s); using a regular factory", hr_string(hr).c_str());
    }
    if (FAILED(hr)) VI_GPU_CHECK(CreateDXGIFactory2(0, IID_PPV_ARGS(&dev->factory_)));
  }

  // Candidate feature levels, highest first, never below options.min_feature_level.
  std::vector<D3D_FEATURE_LEVEL> levels;
  for (D3D_FEATURE_LEVEL fl : {D3D_FEATURE_LEVEL_12_2, D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0})
    if (fl >= options.min_feature_level) levels.push_back(fl);

  auto try_adapter = [&](IDXGIAdapter1* a) -> bool {
    DXGI_ADAPTER_DESC1 d{};
    if (FAILED(a->GetDesc1(&d)) || (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) return false;  // skip WARP etc.
    for (D3D_FEATURE_LEVEL fl : levels) {
      ComPtr<ID3D12Device> device;
      if (SUCCEEDED(D3D12CreateDevice(a, fl, IID_PPV_ARGS(&device)))) {
        dev->device_ = device;
        dev->feature_level_ = fl;
        return true;
      }
    }
    return false;
  };

  // Any enumeration failure ends the scan: DXGI_ERROR_NOT_FOUND is the normal end, and any other error
  // (with a null adapter) would otherwise repeat for every index and spin forever.
  ComPtr<IDXGIFactory6> f6;
  if (SUCCEEDED(dev->factory_.As(&f6))) {
    for (UINT i = 0;; ++i) {
      ComPtr<IDXGIAdapter1> a;
      if (FAILED(f6->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&a))) || !a)
        break;
      if (try_adapter(a.Get())) {
        dev->adapter_ = a;
        break;
      }
    }
  } else {
    for (UINT i = 0;; ++i) {
      ComPtr<IDXGIAdapter1> a;
      if (FAILED(dev->factory_->EnumAdapters1(i, &a)) || !a) break;
      if (try_adapter(a.Get())) {
        dev->adapter_ = a;
        break;
      }
    }
  }
  if (!dev->device_) throw NoAdapterError("no hardware adapter supports D3D12 at the requested feature level",
                                          DXGI_ERROR_NOT_FOUND);

  dev->device_->SetName(L"vi.device");
  dev->adapter_info_ = query_adapter_info(dev->adapter_.Get());

  if (rt.debug_layer) {
    // ID3D12InfoQueue1 (callback API) exists only on newer runtimes/SDK layers; tolerate its absence.
    if (SUCCEEDED(dev->device_.As(&dev->info_queue_))) {
      const HRESULT hr = dev->info_queue_->RegisterMessageCallback(&Device::on_debug_message,
                                                                   D3D12_MESSAGE_CALLBACK_FLAG_NONE, dev.get(),
                                                                   &dev->callback_cookie_);
      if (SUCCEEDED(hr)) rt.info_queue_callback = true;
      else VI_WARN("ID3D12InfoQueue1::RegisterMessageCallback failed: %s", hr_string(hr).c_str());
    } else {
      VI_WARN("ID3D12InfoQueue1 unavailable: debug messages will not be forwarded to the log");
    }
  }

  // Which runtime actually got loaded (D3D12Core.dll is loaded by now).
  detect_runtime(rt);
  ComPtr<ID3D12DeviceConfiguration> config;
  if (SUCCEEDED(dev->device_.As(&config))) {
    rt.device_configuration_available = true;
    rt.device_configuration_sdk_version = config->GetDesc().SDKVersion;
  }

  dev->direct_queue_ = std::make_unique<CommandQueue>(dev->device_.Get(), D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                      L"vi.direct_queue");

  VI_INFO("vi_gpu: %s (FL %s, UMD %s) runtime %s %s%s", dev->adapter_info_.name.c_str(),
          feature_level_string(dev->feature_level_).c_str(), dev->adapter_info_.umd_version.c_str(),
          rt.d3d12core_version.c_str(), rt.d3d12core_path.c_str(), rt.agility_exe_local ? " [agility exe-local]" : "");
  return dev;
}

Device::~Device() {
  direct_queue_.reset();
  if (info_queue_ && callback_cookie_) info_queue_->UnregisterMessageCallback(callback_cookie_);
}

// ---------------------------------------------------------------------------------------------------
// CommandQueue / CommandContext
// ---------------------------------------------------------------------------------------------------
CommandQueue::CommandQueue(ID3D12Device* device, D3D12_COMMAND_LIST_TYPE type, const wchar_t* name)
    : device_(device), type_(type) {
  D3D12_COMMAND_QUEUE_DESC desc{};
  desc.Type = type;
  desc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
  desc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
  desc.NodeMask = 0;
  VI_GPU_CHECK(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue_)));
  VI_GPU_CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)));
  if (name) queue_->SetName(name);
  event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (!event_) throw GpuError("CreateEventW failed", HRESULT_FROM_WIN32(GetLastError()));
}

CommandQueue::~CommandQueue() {
  // Never destroy a queue with work in flight that references resources about to be released.
  if (fence_ && queue_ && event_) {
    try {
      flush(5000);
    } catch (const std::exception& e) {
      VI_WARN("CommandQueue flush on destruction failed: %s", e.what());
    }
  }
  if (event_) CloseHandle(event_);
}

uint64_t CommandQueue::signal() {
  const uint64_t v = next_value_++;
  VI_GPU_CHECK(queue_->Signal(fence_.Get(), v));
  return v;
}

uint64_t CommandQueue::execute(CommandContext& ctx) {
  if (ctx.is_open()) ctx.close();
  ID3D12CommandList* lists[] = {ctx.list()};
  return execute(lists);
}

uint64_t CommandQueue::execute(std::span<ID3D12CommandList* const> lists) {
  queue_->ExecuteCommandLists(static_cast<UINT>(lists.size()), lists.data());
  return signal();
}

uint64_t CommandQueue::completed_value() const { return fence_->GetCompletedValue(); }

void CommandQueue::wait(uint64_t value, uint32_t timeout_ms) {
  const ULONGLONG start = GetTickCount64();
  while (fence_->GetCompletedValue() < value) {
    VI_GPU_CHECK(fence_->SetEventOnCompletion(value, event_));
    const ULONGLONG elapsed = GetTickCount64() - start;
    const DWORD remaining = elapsed >= timeout_ms ? 0 : static_cast<DWORD>(timeout_ms - elapsed);
    const DWORD r = WaitForSingleObject(event_, remaining);
    if (r == WAIT_TIMEOUT && fence_->GetCompletedValue() < value) {
      const HRESULT removed = device_->GetDeviceRemovedReason();
      throw GpuError("fence wait timed out after " + std::to_string(timeout_ms) +
                         " ms (device removed reason: " + hr_string(removed) + ")",
                     FAILED(removed) ? removed : HRESULT_FROM_WIN32(WAIT_TIMEOUT));
    }
    if (r == WAIT_FAILED) throw GpuError("WaitForSingleObject failed", HRESULT_FROM_WIN32(GetLastError()));
  }
  // A removed device completes every fence with UINT64_MAX: surface it instead of "succeeding".
  const HRESULT removed = device_->GetDeviceRemovedReason();
  if (FAILED(removed)) throw GpuError("device removed: " + hr_string(removed), removed);
}

void CommandQueue::execute_and_wait(CommandContext& ctx, uint32_t timeout_ms) { wait(execute(ctx), timeout_ms); }

uint64_t CommandQueue::timestamp_frequency() const {
  UINT64 f = 0;
  if (FAILED(queue_->GetTimestampFrequency(&f))) return 0;
  return f;
}

CommandContext::CommandContext(ID3D12Device* device, D3D12_COMMAND_LIST_TYPE type, const wchar_t* name) {
  VI_GPU_CHECK(device->CreateCommandAllocator(type, IID_PPV_ARGS(&allocator_)));
  VI_GPU_CHECK(device->CreateCommandList(0, type, allocator_.Get(), nullptr, IID_PPV_ARGS(&list_)));
  if (name) list_->SetName(name);
}

void CommandContext::reset(ID3D12PipelineState* initial) {
  if (open_) close();
  VI_GPU_CHECK(allocator_->Reset());
  VI_GPU_CHECK(list_->Reset(allocator_.Get(), initial));
  open_ = true;
}

void CommandContext::close() {
  if (!open_) return;
  open_ = false;
  VI_GPU_CHECK(list_->Close());
}

// ---------------------------------------------------------------------------------------------------
// Resource helpers
// ---------------------------------------------------------------------------------------------------
D3D12_RESOURCE_DESC buffer_desc(uint64_t size, D3D12_RESOURCE_FLAGS flags) {
  D3D12_RESOURCE_DESC d{};
  d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  d.Alignment = 0;
  d.Width = size;
  d.Height = 1;
  d.DepthOrArraySize = 1;
  d.MipLevels = 1;
  d.Format = DXGI_FORMAT_UNKNOWN;
  d.SampleDesc.Count = 1;
  d.SampleDesc.Quality = 0;
  d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  d.Flags = flags;
  return d;
}

D3D12_HEAP_PROPERTIES heap_properties(D3D12_HEAP_TYPE type) {
  D3D12_HEAP_PROPERTIES p{};
  p.Type = type;
  p.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
  p.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
  p.CreationNodeMask = 0;
  p.VisibleNodeMask = 0;
  return p;
}

ComPtr<ID3D12Resource> create_buffer(ID3D12Device* device, uint64_t size, const D3D12_HEAP_PROPERTIES& heap,
                                     D3D12_RESOURCE_STATES initial_state, D3D12_RESOURCE_FLAGS flags,
                                     const wchar_t* name) {
  const D3D12_RESOURCE_DESC desc = buffer_desc(size, flags);
  ComPtr<ID3D12Resource> res;
  VI_GPU_CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, initial_state, nullptr,
                                               IID_PPV_ARGS(&res)));
  if (name) res->SetName(name);
  return res;
}

void transition(ID3D12GraphicsCommandList* cl, ID3D12Resource* res, D3D12_RESOURCE_STATES before,
                D3D12_RESOURCE_STATES after, UINT subresource) {
  if (before == after) return;
  D3D12_RESOURCE_BARRIER b{};
  b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
  b.Transition.pResource = res;
  b.Transition.Subresource = subresource;
  b.Transition.StateBefore = before;
  b.Transition.StateAfter = after;
  cl->ResourceBarrier(1, &b);
}

void uav_barrier(ID3D12GraphicsCommandList* cl, ID3D12Resource* res) {
  D3D12_RESOURCE_BARRIER b{};
  b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
  b.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
  b.UAV.pResource = res;
  cl->ResourceBarrier(1, &b);
}

namespace {
// Root/copy GPU addressing has no bounds checks: an out-of-range CopyBufferRegion is a GPU page fault
// (device removal) at best. The debug layer would catch it, but it is unavailable on the target
// (DXGI_ERROR_SDK_COMPONENT_MISSING), so the helpers validate ranges themselves.
void check_buffer_range(ID3D12Resource* res, uint64_t offset, uint64_t size, const char* what) {
  if (!res) throw std::invalid_argument(std::string(what) + ": null resource");
  const D3D12_RESOURCE_DESC d = res->GetDesc();
  if (d.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER)
    throw std::invalid_argument(std::string(what) + ": resource is not a buffer");
  if (offset > d.Width || size > d.Width - offset)
    throw std::out_of_range(std::string(what) + ": range [" + std::to_string(offset) + ", +" + std::to_string(size) +
                            ") exceeds buffer size " + std::to_string(d.Width));
}
}  // namespace

std::vector<std::byte> readback_buffer(Device& dev, ID3D12Resource* src, uint64_t offset, uint64_t size,
                                       D3D12_RESOURCE_STATES state) {
  check_buffer_range(src, offset, size, "readback_buffer");
  std::vector<std::byte> out(static_cast<size_t>(size));
  if (size == 0) return out;
  ComPtr<ID3D12Resource> rb = create_buffer(dev.d3d(), size, heap_properties(D3D12_HEAP_TYPE_READBACK),
                                            D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_FLAG_NONE, L"vi.readback");
  CommandContext ctx(dev.d3d(), D3D12_COMMAND_LIST_TYPE_DIRECT, L"vi.readback_cl");
  const bool needs_transition = state != D3D12_RESOURCE_STATE_COMMON && (state & D3D12_RESOURCE_STATE_COPY_SOURCE) == 0;
  if (needs_transition) transition(ctx.list(), src, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
  ctx->CopyBufferRegion(rb.Get(), 0, src, offset, size);
  if (needs_transition) transition(ctx.list(), src, D3D12_RESOURCE_STATE_COPY_SOURCE, state);
  dev.queue().execute_and_wait(ctx);

  // READBACK pages are WRITE_BACK (CPU-cached): reading them is fast, unlike WC upload memory.
  void* p = nullptr;
  const D3D12_RANGE read{0, static_cast<SIZE_T>(size)};
  VI_GPU_CHECK(rb->Map(0, &read, &p));
  std::memcpy(out.data(), p, static_cast<size_t>(size));
  const D3D12_RANGE written{0, 0};
  rb->Unmap(0, &written);
  return out;
}

void upload_buffer(Device& dev, ID3D12Resource* dst, uint64_t dst_offset, std::span<const std::byte> data,
                   D3D12_RESOURCE_STATES state) {
  check_buffer_range(dst, dst_offset, data.size(), "upload_buffer");
  if (data.empty()) return;
  ComPtr<ID3D12Resource> staging =
      create_buffer(dev.d3d(), data.size(), heap_properties(D3D12_HEAP_TYPE_UPLOAD),
                    D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_RESOURCE_FLAG_NONE, L"vi.upload_staging");
  void* p = nullptr;
  const D3D12_RANGE no_read{0, 0};  // upload memory is write-combined: never read it on the CPU
  VI_GPU_CHECK(staging->Map(0, &no_read, &p));
  std::memcpy(p, data.data(), data.size());
  staging->Unmap(0, nullptr);

  CommandContext ctx(dev.d3d(), D3D12_COMMAND_LIST_TYPE_DIRECT, L"vi.upload_cl");
  const bool needs_transition = state != D3D12_RESOURCE_STATE_COMMON && state != D3D12_RESOURCE_STATE_COPY_DEST;
  if (needs_transition) transition(ctx.list(), dst, state, D3D12_RESOURCE_STATE_COPY_DEST);
  ctx->CopyBufferRegion(dst, dst_offset, staging.Get(), 0, data.size());
  if (needs_transition) transition(ctx.list(), dst, D3D12_RESOURCE_STATE_COPY_DEST, state);
  dev.queue().execute_and_wait(ctx);
}

}  // namespace vi::gpu
