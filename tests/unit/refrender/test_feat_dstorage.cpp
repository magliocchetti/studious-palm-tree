// streaming=on (DirectStorage 1.4): the streamer moves 64 MiB of the asset pack into its GPU ring, every completed
// block matches the pack's test pattern (dstorage_test_pattern_first_mismatch inside the streamer, and the pack file on
// disk is re-checked here), and completed bytes equal requested bytes once stop() has drained the queue, also when it
// is called with several blocks in flight. A headless renderer run with streaming=on drains and verifies the same way.
// Exits 77 only when dstorage.dll / dstoragecore.dll or a D3D12 device is missing.
#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

#include "refrender_test_util.h"
#include "vi/core/d3d12_agility.h"
#include "vi/core/fs.h"
#include "vi/core/json_read.h"
#include "vi/core/timer.h"
#include "vi/gpu/device.h"
#include "vi/gpu/kernels.h"
#include "vi/gpu_ext/dstorage_probe.h"
#include "vi/refrender/feature.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::refrender;
using namespace vi::refrender::test;
using vi::json::Value;

namespace {

constexpr uint64_t kTarget = 64ull << 20;

// What a streamer may use (device, settings, data directory); everything else is the renderer's business.
class StreamerServices final : public RenderServices {
 public:
  StreamerServices(vi::gpu::Device& dev, const Settings& s, std::filesystem::path dir)
      : dev_(dev), s_(s), dir_(std::move(dir)) {}
  vi::gpu::Device& device() override { return dev_; }
  ID3D12CommandQueue* queue() override { return dev_.queue().get(); }
  const vi::gpu::RootSignature& root_signature() override { throw std::logic_error("not for streamers"); }
  vi::gpu::ComPtr<ID3D12PipelineState> compute_pso(D3D12_SHADER_BYTECODE) override {
    throw std::logic_error("not for streamers");
  }
  D3D12_SHADER_BYTECODE core_shader(CoreShader) override { throw std::logic_error("not for streamers"); }
  DescriptorSlot allocate_descriptors(uint32_t) override { throw std::logic_error("not for streamers"); }
  uint32_t descriptor_increment() const override { return 0; }
  const Settings& settings() const override { return s_; }
  std::filesystem::path data_dir() const override { return dir_; }
  ILatencyHook& latency_hook() override { throw std::logic_error("not for streamers"); }

 private:
  vi::gpu::Device& dev_;
  Settings s_;
  std::filesystem::path dir_;
};

const FeatureRegistration& require_dstorage() {
  const FeatureRegistration* r = find_feature(FeatureKind::Streamer, "on");
  if (!r) VI_SKIP("streaming=on is not registered (built without the DirectStorage SDK headers)");
  if (const FeatureAvailability a = r->availability(); !a.available) VI_SKIP(a.reason);
  return *r;
}

uint64_t field(const Value& v, const char* name) { return v.find(name)->as_uint64().value_or(0); }

void check_drained(const Value& state) {
  const Value* err = state.find("error");
  if (err && err->as_string()) std::printf("  streamer error: %s\n", err->as_string()->c_str());
  VI_CHECK(err && err->is_null());
  VI_CHECK(field(state, "requested_bytes") > 0);
  VI_CHECK_EQ(field(state, "completed_bytes"), field(state, "requested_bytes"));
  VI_CHECK_EQ(field(state, "verified_bytes"), field(state, "completed_bytes"));
}

}  // namespace

VI_TEST(streams_64_mib_and_every_byte_matches) {
  const FeatureRegistration& reg = require_dstorage();
  VI_CHECK_EQ(reg.name, std::string("dstorage"));
  const std::filesystem::path dir = ensure_test_data_dir() / "refrender";
  std::unique_ptr<vi::gpu::Device> dev;
  try {
    dev = vi::gpu::Device::create();
  } catch (const vi::gpu::NoAdapterError& e) {
    VI_SKIP(e.what());
  }
  Settings s;
  s.set("streaming", "on");
  s.set("stream_mb_per_s", 2000);
  StreamerServices rs(*dev, s, dir);
  std::unique_ptr<IFeature> f = reg.factory();
  auto* streamer = dynamic_cast<IStreamer*>(f.get());
  VI_REQUIRE(streamer != nullptr);

  streamer->start(rs);
  // Safety net only: the pass condition is the byte count, never the time it took.
  const int64_t give_up = vi::qpc_now() + 60 * vi::qpc_frequency();
  for (uint32_t frame = 0; field(streamer->describe(), "completed_bytes") < kTarget; ++frame) {
    streamer->frame(frame);  // throws once the streamer has failed
    if (vi::qpc_now() > give_up) break;
    Sleep(5);
  }
  streamer->stop();
  const Value state = streamer->describe();
  std::printf("  requested %llu, completed %llu, verified %llu bytes\n",
              static_cast<unsigned long long>(field(state, "requested_bytes")),
              static_cast<unsigned long long>(field(state, "completed_bytes")),
              static_cast<unsigned long long>(field(state, "verified_bytes")));
  check_drained(state);
  VI_CHECK(field(state, "completed_bytes") >= kTarget);

  // The pack on disk is the pattern the streamed blocks were checked against.
  auto pack = vi::fs::read_file(dir / "assets.bin", field(state, "pack_bytes"));
  VI_REQUIRE(pack.has_value());
  VI_CHECK_EQ(uint64_t{pack->size()}, field(state, "pack_bytes"));
  VI_CHECK_EQ(vi::gpu_ext::dstorage_test_pattern_first_mismatch(reinterpret_cast<const uint8_t*>(pack->data()), 0,
                                                                pack->size()),
              UINT64_MAX);
}

// stop() while two or more blocks are issued but not yet retired: the drain must still wait for the last one, so
// completed bytes equal requested bytes in every cycle.
VI_TEST(stop_with_blocks_in_flight_drains_them_all) {
  const FeatureRegistration& reg = require_dstorage();
  const std::filesystem::path dir = ensure_test_data_dir() / "refrender";
  std::unique_ptr<vi::gpu::Device> dev;
  try {
    dev = vi::gpu::Device::create();
  } catch (const vi::gpu::NoAdapterError& e) {
    VI_SKIP(e.what());
  }
  Settings s;
  s.set("streaming", "on");
  s.set("stream_mb_per_s", 2000);
  StreamerServices rs(*dev, s, dir);
  constexpr uint64_t kTwoBlocks = 8ull << 20;
  uint32_t stopped_in_flight = 0;
  for (int cycle = 0; cycle < 12; ++cycle) {
    std::unique_ptr<IFeature> f = reg.factory();
    auto* streamer = dynamic_cast<IStreamer*>(f.get());
    VI_REQUIRE(streamer != nullptr);
    streamer->start(rs);
    const int64_t give_up = vi::qpc_now() + 2 * vi::qpc_frequency();  // safety net only
    for (;;) {
      const Value d = streamer->describe();
      if (field(d, "requested_bytes") >= field(d, "completed_bytes") + kTwoBlocks) {
        ++stopped_in_flight;
        break;
      }
      if (vi::qpc_now() > give_up) break;
      SwitchToThread();
    }
    streamer->stop();
    check_drained(streamer->describe());
  }
  std::printf("  %u of 12 cycles stopped with two or more blocks in flight\n", stopped_in_flight);
}

VI_TEST(headless_run_drains_and_verifies) {
  require_dstorage();
  ensure_test_data_dir();
  Settings s = light_settings();
  s.set("streaming", "on");
  s.set("stream_mb_per_s", 2000);
  const RunResult r = run_or_skip(headless_options(s, 30));
  VI_REQUIRE(r.exit_code == kExitOk);
  const Value& st = *r.summary.find("features")->find("streamer");
  VI_CHECK_EQ(*st.find("name")->as_string(), std::string("dstorage"));
  check_drained(*st.find("state"));  // block 0 is due at once, so at least one block was streamed
}
