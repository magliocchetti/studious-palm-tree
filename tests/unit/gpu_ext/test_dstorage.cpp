// DirectStorage 1.4 tests: file -> memory and file -> GPU buffer with byte verification, compression
// support queries, codec roundtrips. No throughput assertions (shared machine; numbers are logged only).
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <vector>

#include "json_query.h"
#include "vi/core/d3d12_agility.h"
#include "vi/core/log.h"
#include "vi/core/test.h"
#include "vi/gpu_ext/d3d12_context.h"
#include "vi/gpu_ext/dstorage_probe.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::test_gpu_ext;
using vi::gpu_ext::DStorageProbeOptions;

namespace {

vi::gpu_ext::D3D12Context* device_ctx() {
  static auto ctx = vi::gpu_ext::create_d3d12_context();
  return ctx ? &*ctx : nullptr;
}

vi::json::Value run(const DStorageProbeOptions& o, const char* label) {
  auto* ctx = device_ctx();
  if (!ctx) VI_SKIP("no D3D12 device on this machine");
  vi::json::Value r = vi::gpu_ext::probe_directstorage(ctx->device.Get(), o);
  std::printf("---- probe_directstorage (%s) ----\n%s\n", label, r.dump(2).c_str());
  if (!flag(r, {"available"})) VI_SKIP("vi_gpu_ext built without DirectStorage headers");
  if (!flag(r, {"dll_present"})) VI_SKIP("dstorage.dll not found next to the test executable");
  return r;
}

}  // namespace

VI_TEST(dstorage_pattern_verifier_detects_corruption) {
  // The verifier is what makes the roundtrip tests meaningful: prove it catches a single flipped bit at
  // the exact offset, honours the absolute file offset, and accepts an intact range.
  std::vector<uint8_t> buf(1 << 16);
  const uint64_t base = 3ull << 20;
  vi::gpu_ext::dstorage_test_pattern_fill(buf.data(), base, buf.size());
  VI_CHECK_EQ(vi::gpu_ext::dstorage_test_pattern_first_mismatch(buf.data(), base, buf.size()), ~0ull);
  VI_CHECK(vi::gpu_ext::dstorage_test_pattern_first_mismatch(buf.data(), base + 8, buf.size()) != ~0ull);
  buf[12345] ^= 0x10;
  VI_CHECK_EQ(vi::gpu_ext::dstorage_test_pattern_first_mismatch(buf.data(), base, buf.size()), base + 12345);
  // Different words must differ (pattern is not degenerate).
  uint64_t w0 = 0, w1 = 0;
  std::memcpy(&w0, buf.data(), 8);
  std::memcpy(&w1, buf.data() + 8, 8);
  VI_CHECK(w0 != w1);
}

VI_TEST(dstorage_pattern_unaligned_ranges_are_exact_and_bounded) {
  // The pattern API is public: any offset/length must reproduce the same byte stream and write exactly
  // n bytes, also when n is not a multiple of 8 (a clipped tail word must not overrun the destination).
  constexpr size_t kGuard = 16;
  constexpr uint8_t kCanary = 0xA5;
  std::vector<uint8_t> ref(256);
  vi::gpu_ext::dstorage_test_pattern_fill(ref.data(), 1000, ref.size());  // 1000 % 8 == 0
  for (size_t off = 0; off < 24; ++off) {
    for (size_t n : {size_t{0}, size_t{1}, size_t{3}, size_t{7}, size_t{8}, size_t{9}, size_t{13}, size_t{64},
                     size_t{101}}) {
      std::vector<uint8_t> buf(kGuard + n + kGuard, kCanary);
      vi::gpu_ext::dstorage_test_pattern_fill(buf.data() + kGuard, 1000 + off, n);
      bool canaries_ok = true;
      for (size_t i = 0; i < kGuard; ++i) canaries_ok &= buf[i] == kCanary && buf[kGuard + n + i] == kCanary;
      VI_CHECK(canaries_ok);
      VI_CHECK(std::memcmp(buf.data() + kGuard, ref.data() + off, n) == 0);
      VI_CHECK_EQ(vi::gpu_ext::dstorage_test_pattern_first_mismatch(buf.data() + kGuard, 1000 + off, n), ~0ull);
      if (n > 0) {
        buf[kGuard + n - 1] ^= 0x01;  // corrupt the last byte (inside a clipped tail word)
        VI_CHECK_EQ(vi::gpu_ext::dstorage_test_pattern_first_mismatch(buf.data() + kGuard, 1000 + off, n),
                    1000 + off + n - 1);
      }
    }
  }
}

VI_TEST(dstorage_gpu_buffer_multi_pass_rezeroed_and_verified) {
  // Several timed passes into the same GPU buffer: the probe zero-fills the buffer between passes so the
  // final verification covers the last pass (not bytes left over from the first one).
  DStorageProbeOptions o;
  o.file_size_bytes = 16ull << 20;
  o.request_size_bytes = 4u << 20;
  o.iterations = 3;
  o.read_to_memory = false;
  o.codec_roundtrip = false;
  const vi::json::Value r = run(o, "16 MiB x 3 passes, gpu buffer");
  VI_REQUIRE(flag(r, {"factory_created"}));
  VI_CHECK(flag(r, {"gpu_buffer", "result", "ok"}));
  VI_CHECK(at(r, {"gpu_buffer", "zero_fill"}) == nullptr);
  VI_CHECK(flag(r, {"gpu_buffer", "verify", "verified"}));
  const auto* its = as_array(at(r, {"gpu_buffer", "throughput", "iterations"}));
  VI_REQUIRE(its);
  VI_CHECK_EQ(its->size(), size_t{3});
  VI_CHECK_EQ(num(r, {"gpu_buffer", "requests_per_iteration"}), 4.0);
}

VI_TEST(dstorage_file_read_roundtrip_memory_and_gpu_buffer) {
  DStorageProbeOptions o;
  o.file_size_bytes = 128ull << 20;
  o.iterations = 1;
  o.codec_roundtrip = false;
  const vi::json::Value r = run(o, "128 MiB read roundtrip");
  VI_REQUIRE(flag(r, {"factory_created"}));
  VI_REQUIRE(flag(r, {"test_file", "write", "ok"}));
  VI_REQUIRE(flag(r, {"open_file", "ok"}));
  VI_CHECK_EQ(num(r, {"test_file", "dstorage_reported_size"}), static_cast<double>(128ull << 20));
  VI_REQUIRE(flag(r, {"file_queue", "ok"}));

  VI_CHECK(flag(r, {"memory", "result", "ok"}));
  VI_CHECK(flag(r, {"memory", "verify", "verified"}));
  VI_CHECK(flag(r, {"gpu_buffer", "result", "ok"}));
  VI_CHECK(flag(r, {"gpu_buffer", "verify", "readback", "ok"}));
  VI_CHECK(flag(r, {"gpu_buffer", "verify", "verified"}));
  VI_INFO("DirectStorage 128 MiB (noisy, informational): memory %.2f GB/s, gpu buffer %.2f GB/s",
          num(r, {"memory", "throughput", "best_gb_per_s"}, 0), num(r, {"gpu_buffer", "throughput", "best_gb_per_s"}, 0));

  // The temp file is deleted once the probe returns.
  const auto path = as_str(at(r, {"test_file", "path"}));
  VI_REQUIRE(path.has_value());
  std::error_code ec;
  VI_CHECK(!std::filesystem::exists(std::filesystem::path(std::u8string(path->begin(), path->end())), ec));
  VI_CHECK_EQ(vi::gpu_ext::d3d12_debug_error_count(), 0u);  // only non-zero with VI_GPU_EXT_D3D12_DEBUG=1
}

VI_TEST(dstorage_compression_support_and_codec_roundtrip) {
  DStorageProbeOptions o;
  o.read_to_memory = false;
  o.read_to_gpu_buffer = false;
  o.codec_roundtrip = true;
  o.codec_payload_bytes = 8u << 20;
  const vi::json::Value r = run(o, "compression");
  VI_REQUIRE(flag(r, {"factory_created"}));

  // GetCompressionSupport (IDStorageQueue2) must answer for both built-in formats.
  for (const char* fmt : {"GDEFLATE", "ZSTD"}) {
    VI_CHECK(flag(r, {"compression_support", fmt, "create_queue1", "ok"}));
    const auto path = as_str(at(r, {"compression_support", fmt, "support", "path"}));
    VI_CHECK(path.has_value());
    VI_INFO("DirectStorage %s decompression path: %s", fmt, path.value_or("?").c_str());
  }

  VI_REQUIRE(flag(r, {"has_DStorageCreateCompressionCodec"}));
  const auto* codecs = as_array(at(r, {"codec"}));
  VI_REQUIRE(codecs);
  VI_CHECK_EQ(codecs->size(), size_t{2});
  for (const auto& c : *codecs) {
    const auto fmt = as_str(c.find("format")).value_or("?");
    VI_CHECK(as_bool(at(c, {"create_codec", "ok"})).value_or(false));
    VI_CHECK(as_bool(at(c, {"compress", "ok"})).value_or(false));
    VI_CHECK(as_num(c.find("ratio")).value_or(0) > 1.0);  // payload is designed to be compressible
    VI_CHECK(as_bool(at(c, {"cpu_decompress", "verified"})).value_or(false));
    VI_CHECK(as_bool(at(c, {"gpu_decompress", "request", "ok"})).value_or(false));
    VI_CHECK(as_bool(at(c, {"gpu_decompress", "verified"})).value_or(false));
    std::printf("  %-8s ratio %.2f  gpu path after use: %s\n", fmt.c_str(), as_num(c.find("ratio")).value_or(0),
                as_str(at(c, {"gpu_decompress", "support_after_use", "path"})).value_or("?").c_str());
  }
  VI_CHECK_EQ(vi::gpu_ext::d3d12_debug_error_count(), 0u);  // only non-zero with VI_GPU_EXT_D3D12_DEBUG=1
}
