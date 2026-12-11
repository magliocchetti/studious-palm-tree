// IStreamer "dstorage" (streaming=on): DirectStorage 1.4 file -> GPU buffer streaming at stream_mb_per_s
// (MB = 10^6 bytes; 0 = nothing is streamed).
//
// Asset pack {data_dir}/refrender/assets.bin: kPackBlocks x 4 MiB of vi_gpu_ext's position-addressable test pattern
// (dstorage_test_pattern_fill), written once on first use, so every streamed byte can be checked. A background
// orchestration thread issues one request per block (DStorageGetFactory, CreateQueue with source FILE, dstorage.h:59,
// and destination BUFFER, :80, OpenFile :993), each followed by EnqueueStatus, EnqueueSignal (:1141) and Submit
// (:1146), into a ring of DEFAULT-heap slots, paced so that block n is issued no earlier than n x 4 MiB / rate.
// When a block completes, its slot is copied to a READBACK buffer on a private copy queue and checked against the
// pattern (dstorage_test_pattern_first_mismatch) before the slot is reused: the stand-in's "consume" stage, and the
// proof that every requested byte arrived. A failed request or a mismatch stops streaming and fails the run at the
// next frame() (exit 1).
#if defined(VI_REFRENDER_HAVE_DSTORAGE)

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "vi/core/fs.h"
#include "vi/core/timer.h"
#include "vi/core/win.h"
#include "vi/gpu/device.h"
#include "vi/gpu_ext/dstorage_probe.h"
#include "vi/refrender/feature.h"
#include "vi/runtime/thread_policy.h"
#include "vi/runtime/topology.h"

// After d3d12.h (vi/refrender/feature.h).
#include <dstorage.h>

namespace vi::refrender {
namespace {

using vi::gpu::ComPtr;
using vi::json::Value;

constexpr uint32_t kBlockBytes = 4u << 20;
constexpr uint32_t kPackBlocks = 16;  // 64 MiB asset pack
constexpr uint64_t kPackBytes = uint64_t{kBlockBytes} * kPackBlocks;
constexpr uint32_t kRingSlots = 4;  // 16 MiB DEFAULT-heap ring
constexpr DWORD kDrainTimeoutMs = 10000;
constexpr uint64_t kNoMismatch = UINT64_MAX;  // dstorage_test_pattern_first_mismatch: "the range matches"

std::filesystem::path exe_dir() {
  std::wstring buf(MAX_PATH, L'\0');
  for (;;) {
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (n == 0) return {};
    if (n < buf.size()) {
      buf.resize(n);
      return std::filesystem::path(buf).parent_path();
    }
    buf.resize(buf.size() * 2);
  }
}

// Both runtime DLLs next to the executable (vi_copy_runtime_dlls deploys the pinned package's bin/x64). A file check,
// not a load, so a schema dump runs no vendor code.
FeatureAvailability dlls_present() {
  for (const wchar_t* dll : {L"dstorage.dll", L"dstoragecore.dll"}) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(exe_dir() / dll, ec))
      return {false, vi::to_utf8(dll) + " not found next to the executable"};
  }
  return {};
}

// DStorageGetFactory from dstorage.dll in the executable directory. Never freed: DirectStorage runs worker threads
// for the process lifetime (same policy as vi_gpu_ext's loader).
decltype(&DStorageGetFactory) load_get_factory() {
  const HMODULE m =
      LoadLibraryExW(L"dstorage.dll", nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
  if (!m) throw FeatureUnavailableError("cannot load dstorage.dll: " + vi::win32_error_string(GetLastError()));
  auto f = reinterpret_cast<decltype(&DStorageGetFactory)>(
      reinterpret_cast<void*>(GetProcAddress(m, "DStorageGetFactory")));
  if (!f) throw FeatureUnavailableError("dstorage.dll does not export DStorageGetFactory");
  return f;
}

// Writes the asset pack unless a file of the right size is already there (its content is checked block by block
// while streaming).
void ensure_pack(const std::filesystem::path& p) {
  std::error_code ec;
  if (std::filesystem::file_size(p, ec) == kPackBytes && !ec) return;
  std::filesystem::create_directories(p.parent_path(), ec);
  std::vector<uint8_t> bytes(kPackBytes);
  vi::gpu_ext::dstorage_test_pattern_fill(bytes.data(), 0, bytes.size());
  if (auto w = vi::fs::atomic_write(p, std::as_bytes(std::span(bytes))); !w)
    throw RefrenderError(kExitError, "cannot write the DirectStorage asset pack: " + w.error().message);
}

class DStorageStreamer final : public IStreamer {
 public:
  ~DStorageStreamer() override { stop(); }

  void start(RenderServices& rs) override {
    rate_bytes_per_s_ = rs.settings().number("stream_mb_per_s") * 1e6;
    const std::filesystem::path pack = rs.data_dir() / "assets.bin";
    ensure_pack(pack);
    const auto get_factory = load_get_factory();
    ID3D12Device* dev = rs.device().d3d();
    VI_GPU_CHECK(get_factory(IID_PPV_ARGS(&factory_)));
    VI_GPU_CHECK(factory_->OpenFile(pack.c_str(), IID_PPV_ARGS(&file_)));
    DSTORAGE_QUEUE_DESC qd{};
    qd.SourceType = DSTORAGE_REQUEST_SOURCE_FILE;
    qd.Capacity = DSTORAGE_MIN_QUEUE_CAPACITY;  // at most kRingSlots x 3 entries are ever queued
    qd.Priority = DSTORAGE_PRIORITY_NORMAL;
    qd.Name = "refrender.dstorage";
    qd.Device = dev;
    VI_GPU_CHECK(factory_->CreateQueue(&qd, IID_PPV_ARGS(&queue_)));
    VI_GPU_CHECK(factory_->CreateStatusArray(kRingSlots, "refrender.dstorage", IID_PPV_ARGS(&status_)));
    // DirectStorage writes BUFFER destinations in the COMMON state; the copy queue promotes them implicitly.
    ring_ = vi::gpu::create_buffer(dev, uint64_t{kRingSlots} * kBlockBytes,
                                   vi::gpu::heap_properties(D3D12_HEAP_TYPE_DEFAULT), D3D12_RESOURCE_STATE_COMMON,
                                   D3D12_RESOURCE_FLAG_NONE, L"refrender.dstorage_ring");
    readback_ = vi::gpu::create_buffer(dev, kBlockBytes, vi::gpu::heap_properties(D3D12_HEAP_TYPE_READBACK),
                                       D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_FLAG_NONE,
                                       L"refrender.dstorage_readback");
    VI_GPU_CHECK(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)));
    constexpr D3D12_COMMAND_LIST_TYPE kCopy = D3D12_COMMAND_LIST_TYPE_COPY;
    copy_queue_ = std::make_unique<vi::gpu::CommandQueue>(dev, kCopy, L"refrender.dstorage_copy");
    copy_ctx_ = std::make_unique<vi::gpu::CommandContext>(dev, kCopy, L"refrender.dstorage_copy");
    copy_ctx_->close();
    stop_.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    fence_event_.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    // High-resolution timer: block-by-block pacing without busy-waiting (CPU and GPU share one power budget).
    timer_.reset(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS));
    if (!stop_ || !fence_event_ || !timer_)
      throw std::runtime_error("dstorage: event/timer creation failed: " + vi::win32_error_string(GetLastError()));
    thread_ = std::thread([this] { run(); });
  }

  void frame(uint32_t) override {
    if (failed_.load()) throw std::runtime_error("dstorage streaming failed: " + error());
  }

  // Lets every issued request complete (and verifies it) before the queue, the file and the ring go away. Idempotent:
  // the core calls it, and so does the destructor.
  void stop() override {
    if (thread_.joinable()) {
      SetEvent(stop_.get());
      thread_.join();
    }
    if (queue_) std::exchange(queue_, nullptr)->Close();
    if (file_) std::exchange(file_, nullptr)->Close();
  }

  Value describe() const override {
    Value d = Value::object();
    d["pack_file"] = "assets.bin";
    d["pack_bytes"] = kPackBytes;
    d["block_bytes"] = kBlockBytes;
    d["ring_slots"] = kRingSlots;
    d["rate_mb_per_s"] = rate_bytes_per_s_ / 1e6;
    d["requested_bytes"] = requested_.load();
    d["completed_bytes"] = completed_.load();
    d["verified_bytes"] = verified_.load();
    d["thread_policy_ok"] = policy_ok_.load();
    const std::string e = error();
    d["error"] = e.empty() ? Value(nullptr) : Value(e);
    return d;
  }

 private:
  struct InFlight {
    uint32_t slot;
    uint64_t pack_offset;
    uint64_t fence_value;
  };

  void run() {
    // Decision D: LP-E cores have no L3, so the streaming/verification thread competes with neither the P-cores
    // (render + simulation) nor their L3; Eco QoS keeps it on the efficient end of the shared 17-37 W budget.
    vi::runtime::ThreadPolicy tp;
    tp.name = L"refrender.dstorage";
    tp.efficiency_class = vi::runtime::system_topology().efficiency_class().efficiency_class;
    tp.qos = vi::runtime::QosLevel::Eco;
    policy_ok_ = vi::runtime::apply_thread_policy(tp).ok;
    try {
      const bool paced = rate_bytes_per_s_ > 0;
      const double qpf = static_cast<double>(vi::qpc_frequency());
      const int64_t t0 = vi::qpc_now();
      // QPC tick at which block `n` becomes due.
      auto due = [&](uint64_t n) {
        return t0 + static_cast<int64_t>(static_cast<double>(n) * kBlockBytes / rate_bytes_per_s_ * qpf);
      };
      uint64_t issued = 0;
      for (;;) {
        retire();
        if (failed_ || WaitForSingleObject(stop_.get(), 0) == WAIT_OBJECT_0) break;
        while (paced && inflight_.size() < kRingSlots && vi::qpc_now() >= due(issued)) issue(issued++);

        std::array<HANDLE, 3> waits{stop_.get()};
        DWORD n = 1;
        if (!inflight_.empty()) {
          VI_GPU_CHECK(fence_->SetEventOnCompletion(inflight_.front().fence_value, fence_event_.get()));
          waits[n++] = fence_event_.get();
        }
        if (paced && inflight_.size() < kRingSlots) {
          const double ticks = static_cast<double>(std::max<int64_t>(0, due(issued) - vi::qpc_now()));
          LARGE_INTEGER rel;  // negative = relative, in 100 ns units
          rel.QuadPart = -std::max<int64_t>(1, static_cast<int64_t>(ticks * 1e7 / qpf));
          if (!SetWaitableTimer(timer_.get(), &rel, 0, nullptr, nullptr, FALSE))
            throw std::runtime_error("SetWaitableTimer: " + vi::win32_error_string(GetLastError()));
          waits[n++] = timer_.get();
        }
        if (WaitForMultipleObjects(n, waits.data(), FALSE, INFINITE) == WAIT_FAILED)
          throw std::runtime_error("WaitForMultipleObjects: " + vi::win32_error_string(GetLastError()));
      }
    } catch (const std::exception& e) {
      fail(e.what());
    }
    // Also after a failure: nothing may still be writing into the ring once stop() releases it.
    try {
      drain();
    } catch (const std::exception& e) {
      fail(e.what());
    }
  }

  void issue(uint64_t block) {
    const InFlight b{static_cast<uint32_t>(block % kRingSlots), (block % kPackBlocks) * kBlockBytes, ++fence_value_};
    DSTORAGE_REQUEST r{};
    r.Options.CompressionFormat = DSTORAGE_COMPRESSION_FORMAT_NONE;
    r.Options.SourceType = DSTORAGE_REQUEST_SOURCE_FILE;
    r.Options.DestinationType = DSTORAGE_REQUEST_DESTINATION_BUFFER;
    r.Source.File.Source = file_.Get();
    r.Source.File.Offset = b.pack_offset;
    r.Source.File.Size = kBlockBytes;
    r.Destination.Buffer.Resource = ring_.Get();
    r.Destination.Buffer.Offset = uint64_t{b.slot} * kBlockBytes;
    r.Destination.Buffer.Size = kBlockBytes;
    r.UncompressedSize = kBlockBytes;
    queue_->EnqueueRequest(&r);
    queue_->EnqueueStatus(status_.Get(), b.slot);
    queue_->EnqueueSignal(fence_.Get(), b.fence_value);
    queue_->Submit();
    inflight_.push_back(b);
    requested_ += kBlockBytes;
  }

  // Completed blocks in issue order: status, then verification of the slot before it can be reused.
  void retire() {
    const uint64_t done = fence_->GetCompletedValue();
    while (!inflight_.empty() && inflight_.front().fence_value <= done) {
      const InFlight b = inflight_.front();
      inflight_.pop_front();
      if (failed_) continue;
      if (const HRESULT hr = status_->GetHResult(b.slot); FAILED(hr)) {
        fail("request for pack offset " + std::to_string(b.pack_offset) + " failed: " + vi::gpu::hr_string(hr));
        continue;
      }
      completed_ += kBlockBytes;
      verify(b);
    }
  }

  void verify(const InFlight& b) {
    copy_ctx_->reset();
    copy_ctx_->list()->CopyBufferRegion(readback_.Get(), 0, ring_.Get(), uint64_t{b.slot} * kBlockBytes, kBlockBytes);
    copy_queue_->execute_and_wait(*copy_ctx_);
    // READBACK pages are cached but CacheCoherentUMA is FALSE on this machine: Map with the read range lets the driver
    // invalidate stale CPU lines.
    const D3D12_RANGE read{0, kBlockBytes};
    void* p = nullptr;
    VI_GPU_CHECK(readback_->Map(0, &read, &p));
    const uint64_t mismatch =
        vi::gpu_ext::dstorage_test_pattern_first_mismatch(static_cast<const uint8_t*>(p), b.pack_offset, kBlockBytes);
    const D3D12_RANGE none{0, 0};
    readback_->Unmap(0, &none);
    if (mismatch != kNoMismatch) {
      fail("streamed bytes differ from the asset pack at offset " + std::to_string(mismatch) +
           " (a stale assets.bin? delete it to regenerate)");
      return;
    }
    verified_ += kBlockBytes;
  }

  // Waits on the fence value, not on one signal: SetEventOnCompletion registrations the loop left on fence_event_ for
  // earlier blocks can still fire and would end a single wait before the last request completed.
  void drain() {
    if (!inflight_.empty()) {
      const uint64_t last = inflight_.back().fence_value;
      const ULONGLONG deadline = GetTickCount64() + kDrainTimeoutMs;
      while (fence_->GetCompletedValue() < last) {
        VI_GPU_CHECK(fence_->SetEventOnCompletion(last, fence_event_.get()));
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline ||
            WaitForSingleObject(fence_event_.get(), static_cast<DWORD>(deadline - now)) != WAIT_OBJECT_0) {
          queue_->CancelRequestsWithTag(0, 0);  // (tag & 0) == 0 matches every request
          fail("requests did not complete within " + std::to_string(kDrainTimeoutMs) + " ms");
          break;
        }
      }
    }
    retire();
  }

  void fail(const std::string& what) {
    std::lock_guard lock(mu_);
    if (error_.empty()) error_ = what;
    failed_ = true;
  }

  std::string error() const {
    std::lock_guard lock(mu_);
    return error_;
  }

  double rate_bytes_per_s_ = 0;
  ComPtr<IDStorageFactory> factory_;
  ComPtr<IDStorageFile> file_;
  ComPtr<IDStorageQueue> queue_;
  ComPtr<IDStorageStatusArray> status_;
  ComPtr<ID3D12Resource> ring_, readback_;
  ComPtr<ID3D12Fence> fence_;
  std::unique_ptr<vi::gpu::CommandQueue> copy_queue_;
  std::unique_ptr<vi::gpu::CommandContext> copy_ctx_;
  vi::UniqueHandle stop_, fence_event_, timer_;
  std::thread thread_;

  // Orchestration thread only.
  std::deque<InFlight> inflight_;
  uint64_t fence_value_ = 0;

  // Read by describe() / frame() on the render thread while the orchestration thread runs.
  std::atomic<uint64_t> requested_{0}, completed_{0}, verified_{0};
  std::atomic<bool> failed_{false}, policy_ok_{false};
  mutable std::mutex mu_;
  std::string error_;
};

const Registrar kRegistrar(FeatureKind::Streamer, "dstorage", [] { return std::make_unique<DStorageStreamer>(); },
                           FeatureTraits{.setting_value = "on",
                                         .probe = dlls_present,
                                         .description = "DirectStorage 1.4 file -> GPU buffer streaming of a "
                                                        "verifiable asset pack at stream_mb_per_s"});

}  // namespace
}  // namespace vi::refrender

#endif  // VI_REFRENDER_HAVE_DSTORAGE
