#pragma once
// DirectStorage 1.4 probe: file -> system memory and file -> GPU buffer reads with byte verification,
// GDeflate / Zstd compression-support queries, and (when the runtime ships the codec API) a CPU-compress
// -> GPU-decompress roundtrip. dstorage.dll is loaded dynamically from the executable directory.
//
// Throughput numbers are informational: they are only meaningful on a quiet machine. On this laptop
// "GPU buffer" is a D3D12 DEFAULT-heap buffer that physically lives in the same LPDDR5X as system memory
// (Arc 140V is UMA), so the two destinations differ mainly in the DirectStorage/D3D12 copy path, not in
// a PCIe transfer.
#include <d3d12.h>

#include <cstdint>
#include <filesystem>

#include "vi/core/json.h"

namespace vi::gpu_ext {

struct DStorageProbeOptions {
  uint64_t file_size_bytes = 256ull << 20;  // test file written in temp_dir, deleted afterwards
  uint32_t request_size_bytes = 16u << 20;  // per DSTORAGE_REQUEST; must be <= staging buffer (32 MiB)
  uint32_t iterations = 3;                  // timed passes per destination (last one is verified)
  std::filesystem::path temp_dir;           // empty: directory of the running executable (build dir)
  bool read_to_memory = true;
  bool read_to_gpu_buffer = true;
  bool codec_roundtrip = true;              // GDeflate + Zstd: codec compress on CPU, DirectStorage decompress
  uint32_t codec_payload_bytes = 8u << 20;  // uncompressed bytes per roundtrip
};

// `device` may be null: a private device is then created with create_d3d12_context().
// Output: {"available", "sdk_version_macro", "dll", "dll_present", "has_DStorageCreateCompressionCodec", "factory",
// "factory_created", "compression_support", "test_file", "open_file", "file_queue", "memory", "gpu_buffer", "codec",
// "device_error"?, "error"?}. Steps disabled in `opt` are skipped and the probe stops at the first failed step, so
// later keys can be absent; built without the DirectStorage headers: {"available": false, "reason"}.
// Each verification is reported as "verified": true/false; all but the codec's CPU round trip also give
// "first_mismatch_offset" (null when verified).
json::Value probe_directstorage(ID3D12Device* device, const DStorageProbeOptions& opt = {});

// The probe's test-file content: 64-bit little-endian word i of the file is splitmix64(seed ^ i), so any
// byte range can be regenerated and verified independently. Any `offset` / `n` is accepted (unaligned
// head and tail words are clipped); exactly n bytes are written to dst.
void dstorage_test_pattern_fill(uint8_t* dst, uint64_t offset, size_t n);
// Absolute offset of the first byte of data[0..n) that differs from the pattern at `offset`,
// or UINT64_MAX when the range matches.
uint64_t dstorage_test_pattern_first_mismatch(const uint8_t* data, uint64_t offset, size_t n);

}  // namespace vi::gpu_ext
