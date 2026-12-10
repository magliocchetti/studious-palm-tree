#pragma once
// AMDGPU HSA code-object reader (ELF64, e_machine EM_AMDGPU = 224), bounds-checked, for gfx10.3 kernels.
//
// Sources (docs/research/2026-12-09_phase1_research.json, AMDGPUUsage.rst@llvmorg-23.1.7):
//   * code object layout :2953-2971,3045-3051,3286-3311 - ELF64, EM_AMDGPU 224, ET_DYN for the HSA loader,
//     kernels as STT_FUNC in .text plus "<name>.kd" STT_OBJECT descriptors in .rodata, NT_AMDGPU_METADATA
//     (note type 32, owner "AMDGPU", MessagePack) in a SHT_NOTE section;
//   * kernel_descriptor_t :6010-6206 - 64 bytes: 0 GROUP_SEGMENT_FIXED_SIZE, 4 PRIVATE_SEGMENT_FIXED_SIZE,
//     8 KERNARG_SIZE, 16 KERNEL_CODE_ENTRY_BYTE_OFFSET (i64, relative to the descriptor), 44 COMPUTE_PGM_RSRC3,
//     48 COMPUTE_PGM_RSRC1, 52 COMPUTE_PGM_RSRC2, bits 448-454 ENABLE_SGPR_*, bit 458 ENABLE_WAVEFRONT_SIZE32,
//     bit 459 USES_DYNAMIC_STACK; RSRC1 bits 17:16 FLOAT_DENORM_MODE_32 (0 flush src+dst .. 3 none).
//
// ET_REL objects (the gfx1030 corpus: WSL has no ld.lld-18, OA-8) carry KERNEL_CODE_ENTRY_BYTE_OFFSET = 0; the
// real entry comes from the .rela.rodata record at descriptor+16 against the kernel's STT_FUNC symbol. Every corpus
// object has exactly one such record: type 5, addend 16 - consistent with a 64-bit PC-relative S + A - P (P =
// descriptor + 16, so the field becomes "kernel - descriptor"). The type number is taken from the corpus objects;
// its LLVM name R_AMDGPU_REL64 is (unverified: the AMDGPUUsage.rst relocation table is not in the research JSON).
// For ET_DYN the descriptor's entry offset is cross-checked against the STT_FUNC symbol.
//
// Every malformed input (truncated headers, bad e_machine, section-table / string / symbol / note / relocation
// overflow, MessagePack depth bombs, ...) is rejected with the file offset where it was detected; nothing throws
// and nothing is read outside the image. Work and memory stay linear in the image size: string tables are indexed
// once, relocations are looked up through a hash index, and the bytes copied out of the image (section names, .text,
// kernel names and code) may not exceed 4x the image size + 64 KiB, so aliased descriptors, overlapping functions
// or tail-shared names in a crafted file are rejected instead of expanding into GiB of copies.
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

#include "vi/core/json.h"

namespace vi::gpu_xlat::code_object {

inline constexpr uint16_t kEmAmdgpu = 224;
inline constexpr uint32_t kNtAmdgpuMetadata = 32;
inline constexpr size_t kKernelDescriptorSize = 64;
inline constexpr uint32_t kRelocAmdgpuRel64 = 5;

struct Error {
  std::string message;
  uint64_t offset = 0;  // file offset the error refers to
};

struct KernelDescriptor {
  uint32_t group_segment_fixed_size = 0;
  uint32_t private_segment_fixed_size = 0;
  uint32_t kernarg_size = 0;
  int64_t kernel_code_entry_byte_offset = 0;  // raw field (0 in ET_REL objects)
  uint32_t compute_pgm_rsrc3 = 0;
  uint32_t compute_pgm_rsrc1 = 0;
  uint32_t compute_pgm_rsrc2 = 0;
  uint16_t kernel_code_properties = 0;  // bits 448..463
  // Decoded from kernel_code_properties (bit n of the property word = descriptor bit 448 + n).
  bool enable_sgpr_private_segment_buffer = false;
  bool enable_sgpr_dispatch_ptr = false;
  bool enable_sgpr_queue_ptr = false;
  bool enable_sgpr_kernarg_segment_ptr = false;
  bool enable_sgpr_dispatch_id = false;
  bool enable_sgpr_flat_scratch_init = false;
  bool enable_sgpr_private_segment_size = false;
  bool enable_wavefront_size32 = false;
  bool uses_dynamic_stack = false;
  uint8_t float_denorm_mode_32 = 0;  // RSRC1 bits 17:16
};

struct Section {
  std::string name;
  uint32_t type = 0;
  uint64_t flags = 0;
  uint64_t addr = 0;
  uint64_t offset = 0;
  uint64_t size = 0;
  uint32_t link = 0;
  uint32_t info = 0;
};

struct Kernel {
  std::string name;         // STT_FUNC symbol
  std::string kd_symbol;    // "<name>.kd"
  uint64_t kd_offset = 0;   // file offset of the descriptor
  uint64_t code_offset = 0; // file offset of the first instruction
  uint64_t code_vaddr = 0;  // section-relative (.text offset) for ET_REL, virtual address for ET_DYN
  uint64_t code_size = 0;   // STT_FUNC st_size
  KernelDescriptor kd;
  std::vector<uint8_t> code;  // copy of the function bytes [code_offset, code_offset + code_size)
};

struct CodeObject {
  uint16_t e_type = 0;
  uint32_t e_flags = 0;
  uint8_t os_abi = 0;
  uint8_t abi_version = 0;
  std::vector<Section> sections;
  std::vector<Kernel> kernels;      // in symbol-table order
  std::vector<uint8_t> text;        // copy of the whole .text section (kernels plus s_code_end padding)
  uint64_t text_offset = 0;         // file offset of .text
  vi::json::Value metadata;         // NT_AMDGPU_METADATA, decoded (null when the object has no such note)
};

struct Options {
  size_t max_metadata_depth = 32;
  size_t max_sections = 4096;
  size_t max_symbols = 1u << 20;
};

std::expected<CodeObject, Error> parse(std::span<const uint8_t> image, const Options& options = {});

// Typed view of one entry of metadata["amdhsa.kernels"].
struct KernelArg {
  std::string name;          // ".name" (empty when absent)
  std::string value_kind;    // ".value_kind"
  std::string address_space; // ".address_space" (empty when absent)
  uint64_t offset = 0;
  uint64_t size = 0;
};

struct KernelMetadata {
  std::string name;
  std::string symbol;
  uint64_t kernarg_segment_size = 0;
  uint64_t kernarg_segment_align = 0;
  uint64_t group_segment_fixed_size = 0;
  uint64_t private_segment_fixed_size = 0;
  uint64_t wavefront_size = 0;
  uint64_t sgpr_count = 0;
  uint64_t vgpr_count = 0;
  uint64_t max_flat_workgroup_size = 0;
  std::vector<KernelArg> args;
};

std::expected<std::vector<KernelMetadata>, Error> kernel_metadata(const CodeObject& co);

}  // namespace vi::gpu_xlat::code_object
