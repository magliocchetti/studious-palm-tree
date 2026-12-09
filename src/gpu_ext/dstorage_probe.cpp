#include "vi/gpu_ext/dstorage_probe.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "vi/core/log.h"
#include "vi/core/timer.h"
#include "vi/gpu_ext/d3d12_context.h"
#include "win_util.h"

#if defined(VI_GPU_EXT_HAVE_DSTORAGE)
#include <dstorage.h>
#endif

namespace vi::gpu_ext {

namespace {

constexpr uint64_t kNoMismatch = ~0ull;
constexpr uint64_t kPatternSeed = 0x56494E4154495645ull;  // "VINATIVE"

// ------------------------------------------------------------------------------------------------
// Deterministic, position-addressable test pattern: 64-bit word i of the file is splitmix64(seed ^ i),
// so any byte range can be regenerated and verified independently and the data is incompressible.
// ------------------------------------------------------------------------------------------------
inline uint64_t splitmix64(uint64_t x) {
  x += 0x9E3779B97F4A7C15ull;
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
  return x ^ (x >> 31);
}

// Byte b of the stream is byte (b % 8) of little-endian word b / 8. Any offset / length is accepted:
// partial head and tail words are clipped, so the function never writes outside dst[0..n).
void fill_pattern(uint8_t* dst, uint64_t offset, size_t n) {
  size_t i = 0;
  while (i < n) {
    const uint64_t abs = offset + i;
    const size_t in_word = static_cast<size_t>(abs & 7u);
    const uint64_t v = splitmix64(kPatternSeed ^ (abs >> 3));
    if (in_word == 0 && n - i >= 8) {  // fast path: whole aligned word
      std::memcpy(dst + i, &v, 8);
      i += 8;
    } else {
      const size_t take = std::min<size_t>(8 - in_word, n - i);
      std::memcpy(dst + i, reinterpret_cast<const uint8_t*>(&v) + in_word, take);
      i += take;
    }
  }
}

// Returns the absolute offset of the first differing byte, or kNoMismatch.
uint64_t verify_pattern(const uint8_t* data, uint64_t offset, size_t n) {
  std::vector<uint8_t> ref(std::min<size_t>(n, 1u << 20));
  for (size_t pos = 0; pos < n; pos += ref.size()) {
    const size_t len = std::min(ref.size(), n - pos);
    fill_pattern(ref.data(), offset + pos, len);
    if (std::memcmp(data + pos, ref.data(), len) != 0) {
      for (size_t k = 0; k < len; ++k)
        if (data[pos + k] != ref[k]) return offset + pos + k;
    }
  }
  return kNoMismatch;
}

}  // namespace

void dstorage_test_pattern_fill(uint8_t* dst, uint64_t offset, size_t n) { fill_pattern(dst, offset, n); }

uint64_t dstorage_test_pattern_first_mismatch(const uint8_t* data, uint64_t offset, size_t n) {
  return verify_pattern(data, offset, n);
}

#if defined(VI_GPU_EXT_HAVE_DSTORAGE)
namespace {

using Microsoft::WRL::ComPtr;
using detail::hr_string;
using detail::UniqueHandle;

constexpr DWORD kBatchTimeoutMs = 120'000;  // generous: the machine is shared with concurrent builds

#define VI_CASE(x) \
  case x:          \
    return #x;
const char* dstorage_error_name(HRESULT hr) {
  switch (hr) {
    VI_CASE(E_DSTORAGE_ALREADY_RUNNING)
    VI_CASE(E_DSTORAGE_NOT_RUNNING)
    VI_CASE(E_DSTORAGE_INVALID_QUEUE_CAPACITY)
    VI_CASE(E_DSTORAGE_XVD_DEVICE_NOT_SUPPORTED)
    VI_CASE(E_DSTORAGE_UNSUPPORTED_VOLUME)
    VI_CASE(E_DSTORAGE_END_OF_FILE)
    VI_CASE(E_DSTORAGE_REQUEST_TOO_LARGE)
    VI_CASE(E_DSTORAGE_ACCESS_VIOLATION)
    VI_CASE(E_DSTORAGE_UNSUPPORTED_FILE)
    VI_CASE(E_DSTORAGE_FILE_NOT_OPEN)
    VI_CASE(E_DSTORAGE_RESERVED_FIELDS)
    VI_CASE(E_DSTORAGE_INVALID_BCPACK_MODE)
    VI_CASE(E_DSTORAGE_INVALID_SWIZZLE_MODE)
    VI_CASE(E_DSTORAGE_INVALID_DESTINATION_SIZE)
    VI_CASE(E_DSTORAGE_QUEUE_CLOSED)
    VI_CASE(E_DSTORAGE_INVALID_CLUSTER_SIZE)
    VI_CASE(E_DSTORAGE_TOO_MANY_QUEUES)
    VI_CASE(E_DSTORAGE_INVALID_QUEUE_PRIORITY)
    VI_CASE(E_DSTORAGE_TOO_MANY_FILES)
    VI_CASE(E_DSTORAGE_INDEX_BOUND)
    VI_CASE(E_DSTORAGE_IO_TIMEOUT)
    VI_CASE(E_DSTORAGE_INVALID_FILE_HANDLE)
    VI_CASE(E_DSTORAGE_DEPRECATED_PREVIEW_GDK)
    VI_CASE(E_DSTORAGE_XVD_NOT_REGISTERED)
    VI_CASE(E_DSTORAGE_INVALID_FILE_OFFSET)
    VI_CASE(E_DSTORAGE_INVALID_SOURCE_TYPE)
    VI_CASE(E_DSTORAGE_INVALID_INTERMEDIATE_SIZE)
    VI_CASE(E_DSTORAGE_SYSTEM_NOT_SUPPORTED)
    VI_CASE(E_DSTORAGE_STAGING_BUFFER_LOCKED)
    VI_CASE(E_DSTORAGE_INVALID_STAGING_BUFFER_SIZE)
    VI_CASE(E_DSTORAGE_STAGING_BUFFER_TOO_SMALL)
    VI_CASE(E_DSTORAGE_INVALID_FENCE)
    VI_CASE(E_DSTORAGE_INVALID_STATUS_ARRAY)
    VI_CASE(E_DSTORAGE_INVALID_MEMORY_QUEUE_PRIORITY)
    VI_CASE(E_DSTORAGE_DECOMPRESSION_ERROR)
    VI_CASE(E_DSTORAGE_ZLIB_BAD_HEADER)
    VI_CASE(E_DSTORAGE_ZLIB_BAD_DATA)
    VI_CASE(E_DSTORAGE_ZLIB_PARITY_FAIL)
    VI_CASE(E_DSTORAGE_BCPACK_BAD_HEADER)
    VI_CASE(E_DSTORAGE_BCPACK_BAD_DATA)
    VI_CASE(E_DSTORAGE_DECRYPTION_ERROR)
    VI_CASE(E_DSTORAGE_PASSTHROUGH_ERROR)
    VI_CASE(E_DSTORAGE_FILE_TOO_FRAGMENTED)
    VI_CASE(E_DSTORAGE_COMPRESSED_DATA_TOO_LARGE)
    VI_CASE(E_DSTORAGE_INVALID_DESTINATION_TYPE)
    VI_CASE(E_DSTORAGE_FILEBUFFERING_REQUIRES_DISABLED_BYPASSIO)
    VI_CASE(E_DSTORAGE_SCRATCH_BUFFER_TOO_SMALL)
    default:
      return nullptr;
  }
}
#undef VI_CASE

std::string ds_hr(HRESULT hr) {
  if (const char* n = dstorage_error_name(hr)) return detail::hr_hex(hr) + " " + n;
  return hr_string(hr);
}

json::Value hr_json(HRESULT hr) {
  json::Value v;
  v["hresult"] = detail::hr_hex(hr);
  v["ok"] = SUCCEEDED(hr);
  if (FAILED(hr)) v["message"] = ds_hr(hr);
  return v;
}

// Compressible payload for the codec roundtrip: slowly varying ramps with 2 bits of noise per 16 bytes,
// roughly what texture/mesh data looks like to an entropy coder.
std::vector<uint8_t> make_compressible(size_t n) {
  std::vector<uint8_t> v(n);
  for (size_t b = 0; b < n; ++b)
    v[b] = static_cast<uint8_t>((b >> 9) * 31u + (splitmix64(b >> 4) & 0x3u) + (b & 0xF));
  return v;
}

json::Value mismatch_json(uint64_t first_mismatch) {
  json::Value v;
  v["verified"] = (first_mismatch == kNoMismatch);
  v["first_mismatch_offset"] = first_mismatch == kNoMismatch ? json::Value(nullptr) : json::Value(first_mismatch);
  return v;
}

struct VirtualFreeDeleter {
  void operator()(uint8_t* p) const { VirtualFree(p, 0, MEM_RELEASE); }
};
using HostBuffer = std::unique_ptr<uint8_t, VirtualFreeDeleter>;

HostBuffer alloc_host(size_t n) {
  return HostBuffer(static_cast<uint8_t*>(VirtualAlloc(nullptr, n, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE)));
}

// Deletes the test file on scope exit (after every DirectStorage handle to it has been closed).
class TempFile {
 public:
  explicit TempFile(std::filesystem::path p) : path_(std::move(p)) {}
  ~TempFile() {
    if (!path_.empty() && !DeleteFileW(path_.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND)
      VI_WARN("gpu_ext: could not delete %s", detail::narrow(path_.native()).c_str());
  }
  TempFile(const TempFile&) = delete;
  TempFile& operator=(const TempFile&) = delete;
  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

HRESULT write_test_file(const std::filesystem::path& p, uint64_t size) {
  UniqueHandle h(CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h.valid()) return HRESULT_FROM_WIN32(GetLastError());
  std::vector<uint8_t> chunk(8u << 20);
  for (uint64_t off = 0; off < size;) {
    const DWORD len = static_cast<DWORD>(std::min<uint64_t>(chunk.size(), size - off));
    fill_pattern(chunk.data(), off, len);
    DWORD written = 0;
    if (!WriteFile(h.get(), chunk.data(), len, &written, nullptr) || written != len)
      return HRESULT_FROM_WIN32(GetLastError());
    off += len;
  }
  // DirectStorage opens files unbuffered (BypassIO path), so make sure the bytes are on the device and
  // the timed reads measure storage, not dirty cache pages being flushed.
  if (!FlushFileBuffers(h.get())) return HRESULT_FROM_WIN32(GetLastError());
  return S_OK;
}

// ------------------------------------------------------------------------------------------------
// Small D3D12 helper: buffers + a copy-to-readback path used to verify GPU-side destinations.
// ------------------------------------------------------------------------------------------------
D3D12_RESOURCE_DESC buffer_desc(uint64_t size) {
  D3D12_RESOURCE_DESC d{};
  d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  d.Alignment = 0;
  d.Width = size;
  d.Height = 1;
  d.DepthOrArraySize = 1;
  d.MipLevels = 1;
  d.Format = DXGI_FORMAT_UNKNOWN;
  d.SampleDesc = {1, 0};
  d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  d.Flags = D3D12_RESOURCE_FLAG_NONE;
  return d;
}

HRESULT create_buffer(ID3D12Device* dev, uint64_t size, D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state,
                      ComPtr<ID3D12Resource>& out) {
  D3D12_HEAP_PROPERTIES hp{};
  hp.Type = type;
  hp.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
  hp.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
  hp.CreationNodeMask = 1;
  hp.VisibleNodeMask = 1;
  const D3D12_RESOURCE_DESC rd = buffer_desc(size);
  return dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, state, nullptr, IID_PPV_ARGS(&out));
}

class GpuCopier {
 public:
  HRESULT init(ID3D12Device* dev) {
    dev_ = dev;
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_COPY;
    HRESULT hr = dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue_));
    if (SUCCEEDED(hr)) hr = dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COPY, IID_PPV_ARGS(&alloc_));
    if (SUCCEEDED(hr))
      hr = dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COPY, alloc_.Get(), nullptr, IID_PPV_ARGS(&list_));
    if (SUCCEEDED(hr)) hr = list_->Close();
    if (SUCCEEDED(hr)) hr = dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_));
    if (SUCCEEDED(hr)) {
      event_.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
      if (!event_.valid()) hr = HRESULT_FROM_WIN32(GetLastError());
    }
    return hr;
  }

  // Copies `size` bytes of `src` (a buffer in COMMON state, implicitly promoted to COPY_SOURCE) into a
  // new READBACK buffer, waits, and returns the first mismatching offset against the expected bytes.
  HRESULT verify(ID3D12Resource* src, uint64_t size, const std::function<uint64_t(const uint8_t*)>& check,
                 uint64_t& first_mismatch) {
    ComPtr<ID3D12Resource> rb;
    HRESULT hr = create_buffer(dev_, size, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST, rb);
    if (FAILED(hr)) return hr;
    if (FAILED(hr = alloc_->Reset())) return hr;
    if (FAILED(hr = list_->Reset(alloc_.Get(), nullptr))) return hr;
    list_->CopyBufferRegion(rb.Get(), 0, src, 0, size);
    if (FAILED(hr = execute_and_wait())) return hr;
    void* p = nullptr;
    const D3D12_RANGE read{0, static_cast<SIZE_T>(size)};
    if (FAILED(hr = rb->Map(0, &read, &p))) return hr;
    first_mismatch = check(static_cast<const uint8_t*>(p));
    const D3D12_RANGE written{0, 0};
    rb->Unmap(0, &written);
    return S_OK;
  }

  // Overwrites dst[0..size) (a buffer in COMMON state) with zeros by copying from a zeroed UPLOAD buffer,
  // so a following DirectStorage pass must deliver every byte again for the verification to pass.
  HRESULT zero(ID3D12Resource* dst, uint64_t size) {
    const uint64_t chunk = std::min<uint64_t>(size, 32ull << 20);
    HRESULT hr = S_OK;
    if (!zeros_ || zeros_size_ < chunk) {
      zeros_.Reset();
      zeros_size_ = 0;
      if (FAILED(hr = create_buffer(dev_, chunk, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, zeros_)))
        return hr;
      void* p = nullptr;
      const D3D12_RANGE none{0, 0};
      if (FAILED(hr = zeros_->Map(0, &none, &p))) return hr;
      std::memset(p, 0, static_cast<size_t>(chunk));
      zeros_->Unmap(0, nullptr);
      zeros_size_ = chunk;
    }
    if (FAILED(hr = alloc_->Reset())) return hr;
    if (FAILED(hr = list_->Reset(alloc_.Get(), nullptr))) return hr;
    for (uint64_t off = 0; off < size; off += chunk)
      list_->CopyBufferRegion(dst, off, zeros_.Get(), 0, std::min(chunk, size - off));
    return execute_and_wait();
  }

 private:
  // Closes + submits list_ on the copy queue and blocks until it has executed.
  HRESULT execute_and_wait() {
    HRESULT hr = list_->Close();
    if (FAILED(hr)) return hr;
    ID3D12CommandList* lists[] = {list_.Get()};
    queue_->ExecuteCommandLists(1, lists);
    if (FAILED(hr = queue_->Signal(fence_.Get(), ++value_))) return hr;
    if (FAILED(hr = fence_->SetEventOnCompletion(value_, event_.get()))) return hr;
    if (WaitForSingleObject(event_.get(), kBatchTimeoutMs) != WAIT_OBJECT_0) return HRESULT_FROM_WIN32(WAIT_TIMEOUT);
    return S_OK;
  }

  ID3D12Device* dev_ = nullptr;
  ComPtr<ID3D12Resource> zeros_;  // zero-filled UPLOAD source for zero()
  uint64_t zeros_size_ = 0;
  ComPtr<ID3D12CommandQueue> queue_;
  ComPtr<ID3D12CommandAllocator> alloc_;
  ComPtr<ID3D12GraphicsCommandList> list_;
  ComPtr<ID3D12Fence> fence_;
  UniqueHandle event_;
  uint64_t value_ = 0;
};

// ------------------------------------------------------------------------------------------------
// DirectStorage batch: enqueue requests + status + fence signal, submit, wait.
// ------------------------------------------------------------------------------------------------
struct Completion {
  ComPtr<IDStorageStatusArray> status;
  ComPtr<ID3D12Fence> fence;
  UniqueHandle event;
  uint64_t value = 0;
};

struct BatchResult {
  bool completed = false;
  HRESULT hr = E_PENDING;
  double seconds = 0;
  json::Value error_record;
};

template <class EnqueueFn>
BatchResult run_batch(IDStorageQueue* q, Completion& c, EnqueueFn&& enqueue) {
  BatchResult r;
  vi::Stopwatch sw;  // enqueue -> completion: the batch is far below capacity/2, so nothing auto-submits
  enqueue();
  q->EnqueueStatus(c.status.Get(), 0);
  q->EnqueueSignal(c.fence.Get(), ++c.value);
  if (FAILED(r.hr = c.fence->SetEventOnCompletion(c.value, c.event.get()))) return r;
  q->Submit();
  const DWORD w = WaitForSingleObject(c.event.get(), kBatchTimeoutMs);
  r.seconds = sw.elapsed_ms() / 1000.0;
  if (w != WAIT_OBJECT_0) {
    // Never let DirectStorage keep writing into buffers we are about to free.
    q->CancelRequestsWithTag(0, 0);
    q->Close();
    r.hr = HRESULT_FROM_WIN32(WAIT_TIMEOUT);
    return r;
  }
  r.completed = true;
  r.hr = c.status->GetHResult(0);
  if (FAILED(r.hr)) {
    HANDLE err = q->GetErrorEvent();
    if (err && WaitForSingleObject(err, 0) == WAIT_OBJECT_0) {
      DSTORAGE_ERROR_RECORD rec{};
      q->RetrieveErrorRecord(&rec);
      r.error_record["failure_count"] = rec.FailureCount;
      r.error_record["first_failure_hresult"] = ds_hr(rec.FirstFailure.HResult);
      r.error_record["first_failure_command_type"] = static_cast<int>(rec.FirstFailure.CommandType);
    }
  }
  return r;
}

HRESULT make_completion(IDStorageFactory* f, ID3D12Device* dev, Completion& c) {
  HRESULT hr = f->CreateStatusArray(1, "vi_gpu_ext.status", IID_PPV_ARGS(&c.status));
  if (SUCCEEDED(hr)) hr = dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&c.fence));
  if (SUCCEEDED(hr)) {
    c.event.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    if (!c.event.valid()) hr = HRESULT_FROM_WIN32(GetLastError());
  }
  return hr;
}

json::Value support_json(DSTORAGE_COMPRESSION_SUPPORT s) {
  json::Value v;
  const auto raw = static_cast<uint32_t>(s);
  v["raw"] = raw;
  json::Value flags = json::Value::array();
  if (raw & DSTORAGE_COMPRESSION_SUPPORT_GPU_OPTIMIZED) flags.push("GPU_OPTIMIZED");
  if (raw & DSTORAGE_COMPRESSION_SUPPORT_GPU_FALLBACK) flags.push("GPU_FALLBACK");
  if (raw & DSTORAGE_COMPRESSION_SUPPORT_CPU_FALLBACK) flags.push("CPU_FALLBACK");
  if (raw & DSTORAGE_COMPRESSION_SUPPORT_USES_COMPUTE_QUEUE) flags.push("USES_COMPUTE_QUEUE");
  if (raw & DSTORAGE_COMPRESSION_SUPPORT_USES_COPY_QUEUE) flags.push("USES_COPY_QUEUE");
  v["flags"] = std::move(flags);
  v["path"] = (raw & DSTORAGE_COMPRESSION_SUPPORT_GPU_OPTIMIZED)  ? "gpu_optimized_driver"
              : (raw & DSTORAGE_COMPRESSION_SUPPORT_GPU_FALLBACK) ? "gpu_builtin_fallback_shader"
              : (raw & DSTORAGE_COMPRESSION_SUPPORT_CPU_FALLBACK) ? "cpu_fallback"
                                                                  : "none";
  return v;
}

const char* format_name(DSTORAGE_COMPRESSION_FORMAT f) {
  switch (f) {
    case DSTORAGE_COMPRESSION_FORMAT_GDEFLATE: return "GDEFLATE";
    case DSTORAGE_COMPRESSION_FORMAT_ZSTD: return "ZSTD";
    case DSTORAGE_COMPRESSION_FORMAT_NONE: return "NONE";
    default: return "OTHER";
  }
}

// IDStorageFactory1::CreateQueue1 with a declared compression format (required for Zstd requests).
HRESULT create_format_queue(IDStorageFactory* f, ID3D12Device* dev, DSTORAGE_REQUEST_SOURCE_TYPE src,
                            DSTORAGE_COMPRESSION_FORMAT fmt, const char* name, ComPtr<IDStorageQueue>& out) {
  ComPtr<IDStorageFactory1> f1;
  HRESULT hr = f->QueryInterface(IID_PPV_ARGS(&f1));
  if (FAILED(hr)) return hr;
  DSTORAGE_QUEUE_DESC1 d{};
  d.SourceType = src;
  d.Capacity = DSTORAGE_MAX_QUEUE_CAPACITY;
  d.Priority = DSTORAGE_PRIORITY_NORMAL;
  d.Name = name;
  d.Device = dev;
  d.CompressionFormat = fmt;
  d.UsesGaclShuffleTransform = FALSE;
  return f1->CreateQueue1(&d, IID_PPV_ARGS(&out));
}

std::optional<DSTORAGE_COMPRESSION_SUPPORT> query_support(IDStorageQueue* q, DSTORAGE_COMPRESSION_FORMAT fmt) {
  ComPtr<IDStorageQueue2> q2;
  if (FAILED(q->QueryInterface(IID_PPV_ARGS(&q2)))) return std::nullopt;
  return q2->GetCompressionSupport(fmt);
}

json::Value throughput_json(const std::vector<double>& secs, uint64_t bytes) {
  json::Value v;
  json::Value its = json::Value::array();
  double best = 0, sum = 0;
  for (double s : secs) {
    const double gbps = s > 0 ? static_cast<double>(bytes) / s / 1e9 : 0.0;
    json::Value e;
    e["seconds"] = s;
    e["gb_per_s"] = gbps;
    its.push(std::move(e));
    best = std::max(best, gbps);
    sum += gbps;
  }
  v["iterations"] = std::move(its);
  v["best_gb_per_s"] = best;
  v["mean_gb_per_s"] = secs.empty() ? 0.0 : sum / static_cast<double>(secs.size());
  v["note"] = "informational; GB = 1e9 bytes; measured enqueue->fence completion";
  return v;
}

// ------------------------------------------------------------------------------------------------
// Codec roundtrip: CPU compress (IDStorageCompressionCodec) -> DirectStorage decompress from a memory
// source into a GPU buffer -> readback -> byte compare. Also checks the codec's own CPU decompressor.
// ------------------------------------------------------------------------------------------------
json::Value codec_roundtrip(decltype(&DStorageCreateCompressionCodec) create_codec, IDStorageFactory* factory,
                            ID3D12Device* dev, GpuCopier& copier, DSTORAGE_COMPRESSION_FORMAT fmt,
                            uint32_t payload) {
  json::Value r;
  r["format"] = format_name(fmt);
  ComPtr<IDStorageCompressionCodec> codec;
  HRESULT hr = create_codec(fmt, 0, IID_PPV_ARGS(&codec));
  r["create_codec"] = hr_json(hr);
  if (FAILED(hr)) return r;

  const std::vector<uint8_t> src = make_compressible(payload);
  const size_t bound = codec->CompressBufferBound(src.size());
  std::vector<uint8_t> comp(bound);
  size_t comp_size = 0;
  hr = codec->CompressBuffer(src.data(), src.size(), DSTORAGE_COMPRESSION_DEFAULT, comp.data(), comp.size(), &comp_size);
  r["compress"] = hr_json(hr);
  if (FAILED(hr) || comp_size == 0 || comp_size > comp.size()) return r;
  r["uncompressed_bytes"] = static_cast<uint64_t>(src.size());
  r["compressed_bytes"] = static_cast<uint64_t>(comp_size);
  r["ratio"] = static_cast<double>(src.size()) / static_cast<double>(comp_size);

  {  // CPU decompress with the same codec
    std::vector<uint8_t> back(src.size());
    size_t back_size = 0;
    hr = codec->DecompressBuffer(comp.data(), comp_size, back.data(), back.size(), &back_size);
    json::Value c = hr_json(hr);
    c["verified"] = SUCCEEDED(hr) && back_size == src.size() && back == src;
    r["cpu_decompress"] = std::move(c);
  }

  // GPU path: memory-source queue declaring the format (mandatory for Zstd, harmless for GDeflate).
  json::Value g;
  ComPtr<IDStorageQueue> q;
  hr = create_format_queue(factory, dev, DSTORAGE_REQUEST_SOURCE_MEMORY, fmt, "vi_gpu_ext.codec", q);
  g["create_queue1"] = hr_json(hr);
  if (FAILED(hr)) {
    r["gpu_decompress"] = std::move(g);
    return r;
  }
  if (auto s = query_support(q.Get(), fmt)) g["support"] = support_json(*s);
  ComPtr<ID3D12Resource> dst;
  Completion c;
  hr = create_buffer(dev, src.size(), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, dst);
  if (SUCCEEDED(hr)) hr = make_completion(factory, dev, c);
  if (FAILED(hr)) {
    g["setup"] = hr_json(hr);
    r["gpu_decompress"] = std::move(g);
    return r;
  }
  const BatchResult b = run_batch(q.Get(), c, [&] {
    DSTORAGE_REQUEST req{};
    req.Options.CompressionFormat = fmt;
    req.Options.SourceType = DSTORAGE_REQUEST_SOURCE_MEMORY;
    req.Options.DestinationType = DSTORAGE_REQUEST_DESTINATION_BUFFER;
    req.Source.Memory.Source = comp.data();
    req.Source.Memory.Size = static_cast<UINT32>(comp_size);
    req.Destination.Buffer.Resource = dst.Get();
    req.Destination.Buffer.Offset = 0;
    req.Destination.Buffer.Size = static_cast<UINT32>(src.size());
    req.UncompressedSize = static_cast<UINT32>(src.size());
    req.Name = "vi_gpu_ext.codec_roundtrip";
    q->EnqueueRequest(&req);
  });
  g["request"] = hr_json(b.hr);
  g["completed"] = b.completed;
  if (b.error_record.is_object()) g["error_record"] = b.error_record;
  bool verified = false;
  if (b.completed && SUCCEEDED(b.hr)) {
    uint64_t mm = kNoMismatch;
    hr = copier.verify(dst.Get(), src.size(), [&](const uint8_t* p) -> uint64_t {
      for (size_t i = 0; i < src.size(); ++i)
        if (p[i] != src[i]) return i;
      return kNoMismatch;
    }, mm);
    g["readback"] = hr_json(hr);
    g["first_mismatch_offset"] = mm == kNoMismatch ? json::Value(nullptr) : json::Value(mm);
    verified = SUCCEEDED(hr) && mm == kNoMismatch;
  }
  g["verified"] = verified;
  // Re-query after use: the runtime reports the decompression path it actually selected.
  if (auto s = query_support(q.Get(), fmt)) g["support_after_use"] = support_json(*s);
  r["gpu_decompress"] = std::move(g);
  return r;
}

}  // namespace
#endif  // VI_GPU_EXT_HAVE_DSTORAGE

json::Value probe_directstorage(ID3D12Device* device, const DStorageProbeOptions& opt_in) {
  json::Value out;
#if !defined(VI_GPU_EXT_HAVE_DSTORAGE)
  (void)device;
  (void)opt_in;
  out["available"] = false;
  out["reason"] = "built without DirectStorage headers (vi::directstorage target missing)";
  return out;
#else
  out["available"] = true;
  out["sdk_version_macro"] = DSTORAGE_SDK_VERSION;
  DStorageProbeOptions opt = opt_in;
  // Sizes: 4 KiB granularity keeps every offset sector- and 8-byte aligned (pattern words).
  opt.file_size_bytes = std::max<uint64_t>(4096, (opt.file_size_bytes + 4095) & ~4095ull);
  opt.request_size_bytes = std::clamp<uint32_t>(opt.request_size_bytes & ~4095u, 64u << 10, 32u << 20);
  opt.codec_payload_bytes = std::clamp<uint32_t>(opt.codec_payload_bytes & ~4095u, 64u << 10, 32u << 20);
  opt.iterations = std::max<uint32_t>(1, opt.iterations);

  const detail::LoadedModule& m = detail::load_pinned_module(L"dstorage.dll");
  {
    json::Value d;
    d["loaded"] = m.loaded();
    if (m.loaded()) {
      d["loaded_from"] = detail::narrow(m.path.native());
      const detail::FileVersion fv = detail::file_version(m.path);
      if (fv.ok) d["file_version"] = fv.file_string();
      const std::filesystem::path core = m.path.parent_path() / L"dstoragecore.dll";
      d["dstoragecore"] = detail::file_info_json(core);
    } else {
      d["load_error"] = hr_string(HRESULT_FROM_WIN32(m.error));
    }
    out["dll"] = std::move(d);
  }
  out["dll_present"] = m.loaded();
  if (!m.loaded()) return out;

  auto get_factory = m.proc<decltype(&DStorageGetFactory)>("DStorageGetFactory");
  auto create_codec = m.proc<decltype(&DStorageCreateCompressionCodec)>("DStorageCreateCompressionCodec");
  out["has_DStorageCreateCompressionCodec"] = create_codec != nullptr;
  if (!get_factory) {
    out["error"] = "DStorageGetFactory export missing";
    return out;
  }

  std::optional<D3D12Context> own;
  if (!device) {
    auto c = create_d3d12_context();
    if (!c) {
      out["device_error"] = c.error();
    } else {
      own = std::move(*c);
      device = own->device.Get();
    }
  }

  ComPtr<IDStorageFactory> factory;
  HRESULT hr = get_factory(IID_PPV_ARGS(&factory));
  out["factory"] = hr_json(hr);
  out["factory_created"] = SUCCEEDED(hr);
  if (FAILED(hr)) return out;
  if (!device) {
    out["error"] = "no D3D12 device: GPU destinations and decompression skipped";
    return out;
  }

  GpuCopier copier;
  if (FAILED(hr = copier.init(device))) {
    out["error"] = "copy queue setup failed: " + hr_string(hr);
    return out;
  }

  // ---- compression support (GetCompressionSupport, IDStorageQueue2) ----
  {
    json::Value cs;
    for (DSTORAGE_COMPRESSION_FORMAT fmt : {DSTORAGE_COMPRESSION_FORMAT_GDEFLATE, DSTORAGE_COMPRESSION_FORMAT_ZSTD}) {
      json::Value e;
      ComPtr<IDStorageQueue> q;
      const HRESULT qhr =
          create_format_queue(factory.Get(), device, DSTORAGE_REQUEST_SOURCE_FILE, fmt, "vi_gpu_ext.support", q);
      e["create_queue1"] = hr_json(qhr);
      if (SUCCEEDED(qhr)) {
        if (auto s = query_support(q.Get(), fmt))
          e["support"] = support_json(*s);
        else
          e["support"] = "IDStorageQueue2 not available";
      }
      cs[format_name(fmt)] = std::move(e);
    }
    out["compression_support"] = std::move(cs);
  }

  // ---- file reads ----
  if (opt.read_to_memory || opt.read_to_gpu_buffer) {
    std::filesystem::path dir = opt.temp_dir.empty() ? detail::exe_dir() : opt.temp_dir;
    wchar_t name[96];
    swprintf_s(name, L"vi_dstorage_probe_%lu_%llx.bin", GetCurrentProcessId(),
               static_cast<unsigned long long>(vi::qpc_now()));
    TempFile tmp(dir / name);  // declared before every DirectStorage object: deleted after they close
    json::Value tf;
    tf["path"] = detail::narrow(tmp.path().native());
    tf["bytes"] = opt.file_size_bytes;
    vi::Stopwatch wsw;
    hr = write_test_file(tmp.path(), opt.file_size_bytes);
    tf["write"] = hr_json(hr);
    tf["write_seconds"] = wsw.elapsed_ms() / 1000.0;
    out["test_file"] = tf;
    if (FAILED(hr)) return out;

    ComPtr<IDStorageFile> file;
    hr = factory->OpenFile(tmp.path().c_str(), IID_PPV_ARGS(&file));
    out["open_file"] = hr_json(hr);
    if (FAILED(hr)) return out;
    struct FileCloser {  // IDStorageFile::Close before the temp file is deleted
      IDStorageFile* f;
      ~FileCloser() { f->Close(); }
    } closer{file.Get()};
    BY_HANDLE_FILE_INFORMATION info{};
    if (SUCCEEDED(file->GetFileInformation(&info))) {
      const uint64_t sz = (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
      out["test_file"]["dstorage_reported_size"] = sz;
    }

    DSTORAGE_QUEUE_DESC qd{};
    qd.SourceType = DSTORAGE_REQUEST_SOURCE_FILE;
    qd.Capacity = DSTORAGE_MAX_QUEUE_CAPACITY;
    qd.Priority = DSTORAGE_PRIORITY_NORMAL;
    qd.Name = "vi_gpu_ext.file";
    qd.Device = device;  // allows both MEMORY and BUFFER destinations on this queue
    ComPtr<IDStorageQueue> queue;
    hr = factory->CreateQueue(&qd, IID_PPV_ARGS(&queue));
    out["file_queue"] = hr_json(hr);
    if (FAILED(hr)) return out;
    if (auto s = query_support(queue.Get(), DSTORAGE_COMPRESSION_FORMAT_GDEFLATE))
      out["compression_support"]["GDEFLATE_on_legacy_CreateQueue"] = support_json(*s);

    Completion comp;
    if (FAILED(hr = make_completion(factory.Get(), device, comp))) {
      out["error"] = "status/fence setup failed: " + hr_string(hr);
      return out;
    }
    const uint64_t size = opt.file_size_bytes;
    const uint32_t chunk = opt.request_size_bytes;
    const uint64_t nreq = (size + chunk - 1) / chunk;

    auto enqueue_reads = [&](DSTORAGE_REQUEST_DESTINATION_TYPE dt, uint8_t* host, ID3D12Resource* res) {
      for (uint64_t i = 0; i < nreq; ++i) {
        const uint64_t off = i * chunk;
        const UINT32 len = static_cast<UINT32>(std::min<uint64_t>(chunk, size - off));
        DSTORAGE_REQUEST req{};
        req.Options.CompressionFormat = DSTORAGE_COMPRESSION_FORMAT_NONE;
        req.Options.SourceType = DSTORAGE_REQUEST_SOURCE_FILE;
        req.Options.DestinationType = dt;
        req.Source.File.Source = file.Get();
        req.Source.File.Offset = off;
        req.Source.File.Size = len;
        if (dt == DSTORAGE_REQUEST_DESTINATION_MEMORY) {
          req.Destination.Memory.Buffer = host + off;
          req.Destination.Memory.Size = len;
        } else {
          req.Destination.Buffer.Resource = res;
          req.Destination.Buffer.Offset = off;
          req.Destination.Buffer.Size = len;
        }
        req.UncompressedSize = len;
        queue->EnqueueRequest(&req);
      }
    };
    auto common = [&](json::Value& j) {
      j["bytes"] = size;
      j["request_size"] = chunk;
      j["requests_per_iteration"] = nreq;
    };

    if (opt.read_to_memory) {
      json::Value mj;
      common(mj);
      HostBuffer host = alloc_host(static_cast<size_t>(size));
      if (!host) {
        mj["error"] = "VirtualAlloc failed";
      } else {
        std::vector<double> secs;
        BatchResult last;
        for (uint32_t it = 0; it < opt.iterations; ++it) {
          // Zero (and pre-fault) the destination outside the timed region, so every pass must deliver.
          std::memset(host.get(), 0, static_cast<size_t>(size));
          last = run_batch(queue.Get(), comp, [&] { enqueue_reads(DSTORAGE_REQUEST_DESTINATION_MEMORY, host.get(), nullptr); });
          if (!last.completed || FAILED(last.hr)) break;
          secs.push_back(last.seconds);
        }
        mj["result"] = hr_json(last.hr);
        mj["completed"] = last.completed;
        if (last.error_record.is_object()) mj["error_record"] = last.error_record;
        if (!last.completed) {  // timed out: queue was closed, nothing else can run on it
          out["memory"] = std::move(mj);
          return out;
        }
        if (SUCCEEDED(last.hr)) {
          const uint64_t mm = verify_pattern(host.get(), 0, static_cast<size_t>(size));
          mj["verify"] = mismatch_json(mm);
          mj["throughput"] = throughput_json(secs, size);
        }
      }
      out["memory"] = std::move(mj);
    }

    if (opt.read_to_gpu_buffer) {
      json::Value gj;
      common(gj);
      ComPtr<ID3D12Resource> buf;
      // DEFAULT heap: GPU-local placement. DirectStorage requires destination resources in COMMON.
      hr = create_buffer(device, size, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, buf);
      gj["create_buffer"] = hr_json(hr);
      if (SUCCEEDED(hr)) {
        std::vector<double> secs;
        BatchResult last;
        HRESULT zhr = S_OK;
        for (uint32_t it = 0; it < opt.iterations; ++it) {
          // Committed DEFAULT buffers start zeroed; later passes re-zero it first (outside the timed region),
          // so the final verification proves the final pass delivered every byte, as for host memory.
          if (it > 0 && FAILED(zhr = copier.zero(buf.Get(), size))) break;
          last = run_batch(queue.Get(), comp, [&] { enqueue_reads(DSTORAGE_REQUEST_DESTINATION_BUFFER, nullptr, buf.Get()); });
          if (!last.completed || FAILED(last.hr)) break;
          secs.push_back(last.seconds);
        }
        gj["result"] = hr_json(last.hr);
        gj["completed"] = last.completed;
        if (FAILED(zhr)) gj["zero_fill"] = hr_json(zhr);
        if (last.error_record.is_object()) gj["error_record"] = last.error_record;
        if (last.completed && SUCCEEDED(last.hr) && SUCCEEDED(zhr)) {
          uint64_t mm = kNoMismatch;
          const HRESULT vhr = copier.verify(buf.Get(), size, [&](const uint8_t* p) { return verify_pattern(p, 0, static_cast<size_t>(size)); }, mm);
          json::Value v = mismatch_json(mm);
          v["readback"] = hr_json(vhr);
          if (FAILED(vhr)) v["verified"] = false;
          gj["verify"] = std::move(v);
          gj["throughput"] = throughput_json(secs, size);
        }
      }
      out["gpu_buffer"] = std::move(gj);
    }
  }

  // ---- codec roundtrips ----
  if (opt.codec_roundtrip) {
    json::Value cj = json::Value::array();
    if (!create_codec) {
      out["codec"] = "DStorageCreateCompressionCodec not exported";
    } else {
      for (DSTORAGE_COMPRESSION_FORMAT fmt : {DSTORAGE_COMPRESSION_FORMAT_GDEFLATE, DSTORAGE_COMPRESSION_FORMAT_ZSTD})
        cj.push(codec_roundtrip(create_codec, factory.Get(), device, copier, fmt, opt.codec_payload_bytes));
      out["codec"] = std::move(cj);
    }
  }
  return out;
#endif
}

}  // namespace vi::gpu_ext
