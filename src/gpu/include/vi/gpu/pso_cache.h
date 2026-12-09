#pragma once
// ID3D12PipelineLibrary-backed PSO cache persisted to disk.
//
// Key: 64-bit FNV-1a hash of (shader bytecode + every field of the pipeline desc, hashed field-by-field so
// struct padding never leaks in + the root signature's serialized-blob hash). The key, rendered as 16 hex
// digits, is the pipeline's name inside the library.
//
// File: <dir>/<name>.vipl = FileHeader (64 bytes) + serialized library blob. The header carries an
// adapter-LUID-independent identity (PCI vendor/device/subsys/revision + UMD driver version + loaded
// D3D12Core.dll file version + SDK version). Any mismatch, a corrupt/short file, or a library the driver
// refuses (D3D12_ERROR_DRIVER_VERSION_MISMATCH / D3D12_ERROR_ADAPTER_NOT_FOUND / E_INVALIDARG) just
// invalidates the cache: an empty library is created and pipelines are rebuilt and re-stored.
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <type_traits>
#include <string>
#include <vector>

#include "vi/core/json.h"
#include "vi/gpu/d3d12_common.h"
#include "vi/gpu/kernels.h"

namespace vi::gpu {

class Device;

// 64-bit FNV-1a (deterministic across runs/builds; not cryptographic).
class Hasher {
 public:
  void bytes(const void* data, size_t n);
  template <class T>
  void value(const T& v) {
    static_assert(std::is_integral_v<T> || std::is_enum_v<T> || std::is_floating_point_v<T>,
                  "hash scalars only; aggregate structs may contain padding");
    bytes(&v, sizeof v);
  }
  void str(const char* s);  // includes a terminator so ("ab","c") != ("a","bc")
  uint64_t digest() const { return h_; }

 private:
  uint64_t h_ = 0xcbf29ce484222325ull;
};
uint64_t fnv1a64(const void* data, size_t n);

uint64_t pso_key(const D3D12_COMPUTE_PIPELINE_STATE_DESC& d, uint64_t root_signature_hash);
uint64_t pso_key(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d, uint64_t root_signature_hash);

struct PsoCacheIdentity {
  uint32_t vendor_id = 0, device_id = 0, subsys_id = 0, revision = 0;
  uint64_t umd_version = 0;
  uint64_t runtime_version = 0;  // D3D12Core.dll file version actually loaded
  uint32_t sdk_version = 0;
};
PsoCacheIdentity make_pso_cache_identity(const Device& dev);

class PsoCache {
 public:
  enum class OpenResult { Fresh, Loaded, InvalidatedIdentity, InvalidatedCorrupt, InvalidatedDriver, Unsupported };

  // Opens (or initializes) the cache file <dir>/<name>.vipl. Never throws for cache-content problems.
  PsoCache(ID3D12Device* device, const PsoCacheIdentity& identity, std::filesystem::path dir,
           std::string name = "pso_cache");
  ~PsoCache();
  PsoCache(const PsoCache&) = delete;
  PsoCache& operator=(const PsoCache&) = delete;

  // Look up by key in the library; on miss, create the PSO, store it in the library (marks dirty).
  // Throws GpuError only if PSO creation itself fails.
  ComPtr<ID3D12PipelineState> get_compute(const D3D12_COMPUTE_PIPELINE_STATE_DESC& desc, uint64_t rs_hash);
  ComPtr<ID3D12PipelineState> get_graphics(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc, uint64_t rs_hash);

  // Serializes the library and atomically replaces the file (tmp + rename) if anything new was stored.
  // Returns true on success or if there was nothing to write.
  bool save();

  OpenResult open_result() const { return open_result_; }
  static const char* to_string(OpenResult r);
  bool library_supported() const { return library_ != nullptr; }
  uint64_t hits() const { return hits_; }
  uint64_t misses() const { return misses_; }
  uint64_t stores() const { return stores_; }
  bool dirty() const { return dirty_; }
  std::filesystem::path file_path() const { return dir_ / (name_ + ".vipl"); }
  HRESULT last_library_hr() const { return library_hr_; }

  vi::json::Value stats() const;

  // On-disk header (exposed for tests that corrupt/forge it).
  struct FileHeader {
    uint32_t magic;           // kMagic
    uint32_t format_version;  // kFormatVersion
    uint32_t header_size;     // sizeof(FileHeader)
    uint32_t vendor_id;
    uint32_t device_id;
    uint32_t subsys_id;
    uint32_t revision;
    uint32_t sdk_version;
    uint64_t umd_version;
    uint64_t runtime_version;
    uint64_t blob_size;
    uint64_t blob_hash;       // fnv1a64 of the blob
  };
  static_assert(sizeof(FileHeader) == 64);
  static constexpr uint32_t kMagic = 0x4C504956u;  // "VIPL"
  static constexpr uint32_t kFormatVersion = 1;
  static constexpr uint64_t kMaxBlobBytes = 1ull << 30;

 private:
  void create_empty_library();
  ComPtr<ID3D12PipelineState> lookup_or_store(uint64_t key, const void* desc, bool compute);

  ComPtr<ID3D12Device1> device1_;
  ComPtr<ID3D12Device> device_;
  // CreatePipelineLibrary does not copy the blob: it must outlive library_. Members are destroyed in
  // reverse declaration order, so blob_ MUST be declared before library_ (library released first).
  // (Measured on the target: PSOs returned by Load*Pipeline do not AddRef the library, so the library's
  // lifetime - and hence the blob's required lifetime - ends with this object.)
  std::vector<uint8_t> blob_;
  ComPtr<ID3D12PipelineLibrary> library_;
  PsoCacheIdentity identity_;
  std::filesystem::path dir_;
  std::string name_;
  OpenResult open_result_ = OpenResult::Fresh;
  HRESULT library_hr_ = S_OK;
  uint64_t hits_ = 0, misses_ = 0, stores_ = 0;
  bool dirty_ = false;
  std::mutex mutex_;
};

// Self-test used by probe_gpu: store a compute PSO, save, reload the library from disk into a fresh
// cache, re-create the PSO -> must be a hit. Uses (and removes) a private file under `dir`.
vi::json::Value pso_cache_selftest(Device& dev, const std::filesystem::path& dir);

}  // namespace vi::gpu
