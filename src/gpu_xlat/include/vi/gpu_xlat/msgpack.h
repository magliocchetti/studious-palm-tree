#pragma once
// Minimal, bounds-checked MessagePack reader (written for this project) for the AMDGPU code-object metadata note
// (NT_AMDGPU_METADATA). Decodes into the vi::json document model so callers query it like any JSON value.
//
// Format: MessagePack specification, "Formats" section (https://github.com/msgpack/msgpack/blob/master/spec.md):
// fixint/fixmap/fixarray/fixstr, nil/false/true, bin 8/16/32, float 32/64, uint 8..64, int 8..64, str 8/16/32,
// array 16/32, map 16/32; multi-byte values are big-endian. ext / fixext (0xc7-0xc9, 0xd4-0xd8) and the never-used
// byte 0xc1 are rejected (AMDGPU metadata uses neither).
//
// Mapping: map -> object (keys must use a str format; duplicates are rejected in O(1) per key through a hash set),
// array -> array, str -> string, bin -> lowercase hex string, uint -> uint64 (int64 when it fits), int -> int64,
// float -> double.
// Limits: nesting deeper than max_depth (default 32, the design's depth limit), inputs larger than max_bytes and
// documents with more than max_values values are rejected (each value costs a few dozen bytes of vi::json, so
// max_values bounds the memory a small input can demand); container counts are checked against the remaining bytes
// before any element is read. Exactly one object must fill the input. Every error carries the byte offset where
// decoding stopped; nothing throws (std::bad_alloc under real memory pressure is reported as an error).
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>

#include "vi/core/json.h"

namespace vi::gpu_xlat::msgpack {

struct Error {
  std::string message;
  size_t offset = 0;
};

struct Options {
  size_t max_depth = 32;
  size_t max_bytes = size_t{16} << 20;
  size_t max_values = size_t{1} << 22;  // map keys count as values too
};

std::expected<vi::json::Value, Error> parse(std::span<const uint8_t> data, const Options& options = {});

}  // namespace vi::gpu_xlat::msgpack
