#pragma once
// D3D12 device bring-up for the single target machine (Intel Arc 140V / Xe2-LPG, Lunar Lake UMA),
// plus the small set of submission primitives everything else in vi_gpu builds on:
//   Device         - DXGI factory + high-performance hardware adapter + ID3D12Device (FL 12_2 -> 12_0),
//                    optional debug layer / GPU-based validation, InfoQueue1 -> VI_WARN, runtime detection
//                    (which D3D12Core.dll actually loaded: exe-local Agility copy or the OS one).
//   CommandQueue   - queue + monotonically increasing fence + event-based CPU wait (with timeout).
//   CommandContext - allocator + graphics command list pair for one in-flight recording.
//   upload/readback helpers - synchronous staging copies (setup/test paths, not hot paths).
//
// Environment switches (read by DeviceOptions::from_env):
//   VI_D3D12_DEBUG=1  enable the D3D12 debug layer and DXGI factory debug flag
//   VI_D3D12_GBV=1    additionally enable GPU-based validation (slow; implies the debug layer)
//
// Executables creating a Device must invoke VI_D3D12_AGILITY_SDK_EXPORTS() (vi/core/d3d12_agility.h)
// once and call vi_copy_runtime_dlls(<target>) in CMake; this library never exports those symbols.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "vi/core/json.h"
#include "vi/gpu/d3d12_common.h"

namespace vi::gpu {

struct DeviceOptions {
  bool debug_layer = false;
  bool gpu_based_validation = false;
  // Minimum acceptable feature level. Creation tries 12_2, then 12_1, then 12_0 (never below this).
  D3D_FEATURE_LEVEL min_feature_level = D3D_FEATURE_LEVEL_12_0;

  static DeviceOptions from_env();
};

struct AdapterInfo {
  std::string name;
  uint32_t vendor_id = 0, device_id = 0, subsys_id = 0, revision = 0;
  uint64_t dedicated_video_memory = 0, dedicated_system_memory = 0, shared_system_memory = 0;
  LUID luid{};
  uint32_t flags = 0;
  bool umd_version_valid = false;
  uint64_t umd_version_raw = 0;  // IDXGIAdapter::CheckInterfaceSupport(IDXGIDevice) LARGE_INTEGER
  std::string umd_version;       // "a.b.c.d"

  vi::json::Value to_json() const;
};

// Which D3D12 runtime is actually executing. With the Agility SDK, d3d12.dll (OS) reads the exe's
// D3D12SDKVersion/D3D12SDKPath exports and loads D3D12Core.dll from <exe dir>\D3D12\ when that copy is
// usable; otherwise the OS D3D12Core.dll in System32 is used. Never assume - this records what happened.
struct RuntimeInfo {
  bool d3d12core_loaded = false;
  std::string d3d12core_path;        // GetModuleFileNameW of the loaded D3D12Core.dll
  std::string d3d12core_version;     // file version a.b.c.d
  uint64_t d3d12core_version_raw = 0;
  bool agility_exe_local = false;    // loaded module is <exe dir>\D3D12\D3D12Core.dll
  std::string exe_local_d3d12core;   // expected Agility path (whether or not present)
  bool exe_local_d3d12core_present = false;
  std::string exe_local_d3d12core_version;
  bool exe_exports_found = false;    // D3D12SDKVersion export present in the host exe
  uint32_t exe_sdk_version = 0;      // value of the exe's D3D12SDKVersion export
  std::string exe_sdk_path;          // value of the exe's D3D12SDKPath export
  uint32_t header_sdk_version = 0;   // D3D12_SDK_VERSION of the headers we compiled against
  bool device_configuration_available = false;  // ID3D12DeviceConfiguration on the device
  uint32_t device_configuration_sdk_version = 0;
  std::string sdk_layers_path;       // d3d12SDKLayers.dll if loaded (debug layer)
  bool debug_layer_requested = false;
  std::string debug_layer_error;     // HRESULT text when requested but D3D12GetDebugInterface failed
  bool debug_layer = false;
  bool gpu_based_validation = false;
  bool dxgi_debug_factory = false;
  bool info_queue_callback = false;

  vi::json::Value to_json() const;
};

class CommandContext;

class CommandQueue {
 public:
  CommandQueue(ID3D12Device* device, D3D12_COMMAND_LIST_TYPE type, const wchar_t* name);
  ~CommandQueue();
  CommandQueue(const CommandQueue&) = delete;
  CommandQueue& operator=(const CommandQueue&) = delete;

  ID3D12CommandQueue* get() const { return queue_.Get(); }
  ID3D12Fence* fence() const { return fence_.Get(); }
  D3D12_COMMAND_LIST_TYPE type() const { return type_; }

  // Signals the fence with the next value and returns it.
  uint64_t signal();
  // Closes ctx's list (if still open), executes it, signals; returns the fence value to wait on.
  uint64_t execute(CommandContext& ctx);
  uint64_t execute(std::span<ID3D12CommandList* const> lists);
  uint64_t completed_value() const;
  bool is_complete(uint64_t value) const { return completed_value() >= value; }
  // CPU wait via SetEventOnCompletion. Throws GpuError on timeout or device removal.
  void wait(uint64_t value, uint32_t timeout_ms = kDefaultTimeoutMs);
  // execute + wait
  void execute_and_wait(CommandContext& ctx, uint32_t timeout_ms = kDefaultTimeoutMs);
  void flush(uint32_t timeout_ms = kDefaultTimeoutMs) { wait(signal(), timeout_ms); }
  uint64_t last_signaled() const { return next_value_ - 1; }
  // Ticks per second of this queue's timestamp counter (0 if unsupported).
  uint64_t timestamp_frequency() const;

  static constexpr uint32_t kDefaultTimeoutMs = 30000;

 private:
  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12CommandQueue> queue_;
  ComPtr<ID3D12Fence> fence_;
  HANDLE event_ = nullptr;
  uint64_t next_value_ = 1;
  D3D12_COMMAND_LIST_TYPE type_;
};

// One allocator + one command list. reset() is only legal after the GPU finished the previous
// submission recorded through this context (the caller owns that fence wait).
class CommandContext {
 public:
  CommandContext(ID3D12Device* device, D3D12_COMMAND_LIST_TYPE type, const wchar_t* name = nullptr);
  ID3D12GraphicsCommandList* list() const { return list_.Get(); }
  ID3D12GraphicsCommandList* operator->() const { return list_.Get(); }
  void reset(ID3D12PipelineState* initial = nullptr);
  void close();
  bool is_open() const { return open_; }

 private:
  ComPtr<ID3D12CommandAllocator> allocator_;
  ComPtr<ID3D12GraphicsCommandList> list_;
  bool open_ = true;
};

class Device {
 public:
  // Throws NoAdapterError if no hardware adapter can create a device, GpuError for other failures.
  static std::unique_ptr<Device> create(const DeviceOptions& options = DeviceOptions::from_env());
  ~Device();
  Device(const Device&) = delete;
  Device& operator=(const Device&) = delete;

  ID3D12Device* d3d() const { return device_.Get(); }
  IDXGIAdapter1* adapter() const { return adapter_.Get(); }
  IDXGIFactory4* factory() const { return factory_.Get(); }
  D3D_FEATURE_LEVEL feature_level() const { return feature_level_; }
  const AdapterInfo& adapter_info() const { return adapter_info_; }
  const RuntimeInfo& runtime() const { return runtime_; }
  CommandQueue& queue() { return *direct_queue_; }

  // Count of debug-layer messages at severity ERROR/CORRUPTION seen by the InfoQueue1 callback
  // (always 0 when the debug layer is off).
  uint32_t validation_error_count() const { return validation_errors_.load(); }
  uint32_t validation_warning_count() const { return validation_warnings_.load(); }
  // S_OK while healthy, else the GetDeviceRemovedReason() code.
  HRESULT removed_reason() const { return device_->GetDeviceRemovedReason(); }

 private:
  Device() = default;
  static void __stdcall on_debug_message(D3D12_MESSAGE_CATEGORY, D3D12_MESSAGE_SEVERITY, D3D12_MESSAGE_ID,
                                         LPCSTR, void*);

  ComPtr<IDXGIFactory4> factory_;
  ComPtr<IDXGIAdapter1> adapter_;
  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12InfoQueue1> info_queue_;
  DWORD callback_cookie_ = 0;
  D3D_FEATURE_LEVEL feature_level_ = D3D_FEATURE_LEVEL_12_0;
  AdapterInfo adapter_info_;
  RuntimeInfo runtime_;
  std::unique_ptr<CommandQueue> direct_queue_;
  std::atomic<uint32_t> validation_errors_{0};
  std::atomic<uint32_t> validation_warnings_{0};
};

// Reads AdapterInfo (DXGI desc + UMD version) from any DXGI adapter.
AdapterInfo query_adapter_info(IDXGIAdapter1* adapter);

// ---- resource helpers --------------------------------------------------------------------------------
D3D12_RESOURCE_DESC buffer_desc(uint64_t size, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE);
D3D12_HEAP_PROPERTIES heap_properties(D3D12_HEAP_TYPE type);
ComPtr<ID3D12Resource> create_buffer(ID3D12Device* device, uint64_t size, const D3D12_HEAP_PROPERTIES& heap,
                                     D3D12_RESOURCE_STATES initial_state,
                                     D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE,
                                     const wchar_t* name = nullptr);
void transition(ID3D12GraphicsCommandList* cl, ID3D12Resource* res, D3D12_RESOURCE_STATES before,
                D3D12_RESOURCE_STATES after, UINT subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES);
void uav_barrier(ID3D12GraphicsCommandList* cl, ID3D12Resource* res = nullptr);

// Synchronous helpers on the device's direct queue (staging resource lifetime handled internally).
// `state` is the resource's current state; it is restored afterwards. Buffers in COMMON are promoted
// implicitly to COPY_SOURCE/COPY_DEST and decay back to COMMON when the submission completes.
// The byte range is validated against the buffer width first (std::out_of_range / std::invalid_argument).
std::vector<std::byte> readback_buffer(Device& dev, ID3D12Resource* src, uint64_t offset, uint64_t size,
                                       D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON);
void upload_buffer(Device& dev, ID3D12Resource* dst, uint64_t dst_offset, std::span<const std::byte> data,
                   D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON);

}  // namespace vi::gpu
