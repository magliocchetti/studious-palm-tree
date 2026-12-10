#pragma once
// Shared infrastructure of the patch tests (test_patch_*.cpp): a synthetic guest image built in an executable buffer,
// planned + emitted + applied exactly as a loader would, plus random CPU states, state diffs and the IEEE model.
//
// Layout of the ExecBuffer (one allocation keeps every trampoline within rel32 reach of every site):
//   [0, code)                     guest code (sites rewritten by EmittedPatches::image_writes), RX
//   [region, region + data_off)   trampolines, RX
//   [region + data_off, ...)      PatchData + CPUID table, RW (the RDTSC replacements store their raw TSC there)
#include <windows.h>

#include <Zydis/Zydis.h>
#include <immintrin.h>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "vi/core/test.h"
#include "vi/recomp/cfg.h"
#include "vi/recomp/compat.h"
#include "vi/recomp/cpu_state.h"
#include "vi/recomp/exec_buffer.h"
#include "vi/recomp/patcher.h"

namespace pt {

using namespace vi::recomp;

// ---- random numbers ----------------------------------------------------------------------------------------
struct Rng {
  uint64_t s;
  explicit Rng(uint64_t seed) : s(seed) {}
  uint64_t next() {
    uint64_t z = (s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
  }
  uint32_t u32() { return static_cast<uint32_t>(next()); }
  unsigned below(unsigned n) { return static_cast<unsigned>(next() % n); }
  bool chance(unsigned pct) { return below(100) < pct; }
};

// Single-precision bit patterns that exercise every special case of RCP/RSQRT: signed zeros, denormals, infinities,
// quiet and signalling NaNs, negatives, the extremes and ordinary values.
inline uint32_t interesting_float(Rng& r) {
  static const uint32_t k[] = {0x00000000, 0x80000000, 0x00000001, 0x80000001, 0x007FFFFF, 0x807FFFFF, 0x00400000,
                               0x00800000, 0x80800000, 0x7F7FFFFF, 0xFF7FFFFF, 0x7F000000, 0x7E800000, 0x7F800000,
                               0xFF800000, 0x7FC00000, 0xFFC00000, 0x7FC12345, 0x7F812345, 0xFF812345, 0x3F800000,
                               0xBF800000, 0x40800000, 0xC0800000, 0x3E99999A, 0x01000000, 0x81000000};
  if (r.chance(35)) return k[r.below(static_cast<unsigned>(std::size(k)))];
  if (r.chance(15)) return r.u32() & 0x807FFFFF;  // random denormal or zero
  return r.u32();
}

inline CpuState random_state(Rng& r, bool float_lanes) {
  CpuState s;
  for (auto& g : s.gpr) g = r.next();
  s.rflags = r.next();
  s.mxcsr = r.u32();
  for (auto& y : s.ymm)
    for (size_t i = 0; i < 32; i += 4) {
      const uint32_t v = float_lanes ? interesting_float(r) : r.u32();
      std::memcpy(y + i, &v, 4);
    }
  sanitize_for_harness(s);
  return s;
}

// Empty when equal: GPRs (RSP relative), RFLAGS under kArithFlags | kDf, MXCSR (all 32 bits), all YMM bytes.
inline std::string diff_state(const CpuState& got, const CpuState& want) {
  static const char* names[16] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
                                  "r8",  "r9",  "r10", "r11", "r12", "r13", "r14", "r15"};
  char b[200];
  for (int i = 0; i < 16; ++i)
    if (got.gpr[i] != want.gpr[i]) {
      std::snprintf(b, sizeof b, "%s got %016llx want %016llx", names[i], (unsigned long long)got.gpr[i],
                    (unsigned long long)want.gpr[i]);
      return b;
    }
  const uint64_t fm = kArithFlags | kDf;
  if ((got.rflags & fm) != (want.rflags & fm)) {
    std::snprintf(b, sizeof b, "rflags got %llx want %llx", (unsigned long long)(got.rflags & fm),
                  (unsigned long long)(want.rflags & fm));
    return b;
  }
  if (got.mxcsr != want.mxcsr) {
    std::snprintf(b, sizeof b, "mxcsr got %08x want %08x", got.mxcsr, want.mxcsr);
    return b;
  }
  for (int i = 0; i < 16; ++i)
    for (int k = 0; k < 32; k += 4) {
      uint32_t g = 0, w = 0;
      std::memcpy(&g, got.ymm[i] + k, 4);
      std::memcpy(&w, want.ymm[i] + k, 4);
      if (g != w) {
        std::snprintf(b, sizeof b, "ymm%d dword %d got %08x want %08x", i, k / 4, g, w);
        return b;
      }
    }
  return {};
}

// What the harness reports for a balanced function when nothing but `in` is involved.
inline CpuState expected_base(const CpuState& in) {
  CpuState e = in;
  e.gpr[kRsp] = 0;  // relative to the harness stack top
  return e;
}

// ---- IEEE-deterministic model (the definition in vi/recomp/patcher.h) ---------------------------------------
// Computed in C++ under _mm_setcsr(kTempMxcsr) with the floating-point environment marked as accessed, so the
// compiler keeps the divisions between the two _mm_setcsr calls. Pure intrinsics (no CRT sqrtf/errno path).
#pragma float_control(precise, on, push)
#pragma fenv_access(on)
__declspec(noinline) inline uint32_t model_rcp_bits(uint32_t x, bool rsqrt) {
  const unsigned old = _mm_getcsr();
  _mm_setcsr(kTempMxcsr);
  volatile uint32_t vin = x;
  __m128 v = _mm_castsi128_ps(_mm_cvtsi32_si128(static_cast<int>(vin)));
  if (rsqrt) v = _mm_sqrt_ss(v);
  const __m128 r = _mm_div_ss(_mm_set_ss(1.0f), v);
  volatile uint32_t out = static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_castps_si128(r)));
  _mm_setcsr(old);
  return out;
}
#pragma fenv_access(off)
#pragma float_control(pop)

// ---- guest code builder ----------------------------------------------------------------------------------------
struct Op {
  ZydisEncoderOperand o{};
};
inline Op R(ZydisRegister r) {
  Op x;
  x.o.type = ZYDIS_OPERAND_TYPE_REGISTER;
  x.o.reg.value = r;
  return x;
}
inline Op I(uint64_t v) {
  Op x;
  x.o.type = ZYDIS_OPERAND_TYPE_IMMEDIATE;
  x.o.imm.u = v;
  return x;
}
inline Op M(ZydisRegister base, int64_t disp, uint16_t size, ZydisRegister index = ZYDIS_REGISTER_NONE,
            uint8_t scale = 0) {
  Op x;
  x.o.type = ZYDIS_OPERAND_TYPE_MEMORY;
  x.o.mem.base = base;
  x.o.mem.index = index;
  x.o.mem.scale = index == ZYDIS_REGISTER_NONE ? 0 : scale;
  x.o.mem.displacement = disp;
  x.o.mem.size = size;
  return x;
}
inline Op RIP(uint64_t abs, uint16_t size) { return M(ZYDIS_REGISTER_RIP, static_cast<int64_t>(abs), size); }
inline ZydisRegister X(unsigned i) { return static_cast<ZydisRegister>(ZYDIS_REGISTER_XMM0 + i); }
inline ZydisRegister Y(unsigned i) { return static_cast<ZydisRegister>(ZYDIS_REGISTER_YMM0 + i); }

class Guest {
 public:
  explicit Guest(uint64_t base) : base_(base) {}
  uint64_t pc() const { return base_ + code.size(); }
  uint64_t fn() {
    while (code.size() % 16) code.push_back(0xCC);
    fns.push_back(pc());
    return pc();
  }
  void bytes(std::initializer_list<uint8_t> b) { code.insert(code.end(), b.begin(), b.end()); }
  void bytes(const std::vector<uint8_t>& b) { code.insert(code.end(), b.begin(), b.end()); }
  // Encodes with the Zydis encoder at the current address (RIP operands are absolute addresses).
  void ins(ZydisMnemonic m, std::initializer_list<Op> ops) {
    ZydisEncoderRequest req;
    std::memset(&req, 0, sizeof req);
    req.machine_mode = ZYDIS_MACHINE_MODE_LONG_64;
    req.mnemonic = m;
    req.operand_count = static_cast<ZyanU8>(ops.size());
    ZyanU8 i = 0;
    for (const auto& o : ops) req.operands[i++] = o.o;
    uint8_t buf[ZYDIS_MAX_INSTRUCTION_LENGTH];
    ZyanUSize len = sizeof buf;
    const ZyanStatus st = ZydisEncoderEncodeInstructionAbsolute(&req, buf, &len, pc());
    if (!ZYAN_SUCCESS(st)) {
      std::fprintf(stderr, "    test encoder failed for %s: %08x\n", ZydisMnemonicGetString(m), (unsigned)st);
      VI_REQUIRE(!"test instruction encodes");
    }
    code.insert(code.end(), buf, buf + len);
  }
  void nop5() { bytes({0x0F, 0x1F, 0x44, 0x00, 0x00}); }  // Intel SDM Vol. 2B NOP: 5-byte form
  void ret() { bytes({0xC3}); }
  uint64_t data(const void* p, size_t n, size_t align) {
    while (code.size() % align) code.push_back(0xCC);
    const uint64_t at = pc();
    const auto* b = static_cast<const uint8_t*>(p);
    code.insert(code.end(), b, b + n);
    return at;
  }
  // Declares a load-time relocation at `va` (finish() adds it to Image::relocations; PE IMAGE_REL_BASED_* type).
  void reloc(uint64_t va, uint32_t type = IMAGE_REL_BASED_DIR64) { relocs.push_back({va, type}); }
  std::vector<uint8_t> code;
  std::vector<uint64_t> fns;
  std::vector<std::pair<uint64_t, uint32_t>> relocs;

 private:
  uint64_t base_;
};

// Explicit host list modelled on the target (Lion Cove / Skymont): no SSE4a, MONITORX, CLZERO, XOP, FMA4, TBM,
// AVX-512 (same list as test_compat.cpp).
inline HostFeatures lunar_lake_like() {
  return HostFeatures({"x87", "mmx", "cmov", "cx16", "lahf_lm", "fxsr", "sse", "sse2", "sse3", "ssse3", "sse4.1",
                       "sse4.2", "popcnt", "lzcnt", "movbe", "aes", "pclmulqdq", "avx", "avx2", "fma", "f16c", "bmi1",
                       "bmi2", "adx", "sha", "rdrand", "rdseed", "rdpid", "rdtscp", "fsgsbase", "xsave", "xsavec",
                       "xsaveopt", "xsaves", "clflushopt", "clwb", "movdiri", "movdir64b", "waitpkg", "serialize",
                       "gfni", "vaes", "vpclmulqdq", "avx_vnni", "monitor"});
}

struct Patched {
  ExecBuffer buf;
  uint64_t base = 0;
  uint64_t region = 0;
  Image img;
  Program prog;
  ScanReport scan;
  PatchPlan plan;
  EmittedPatches em;
  PatchData* data = nullptr;
  std::vector<uint8_t> original;  // guest code before the image writes
  const void* code_at(uint64_t va) const { return reinterpret_cast<const void*>(va); }
  const PatchSite* site_at(uint64_t va) const {
    for (const auto& s : plan.sites)
      if (s.address == va) return &s;
    return nullptr;
  }
};

constexpr size_t kBufferBytes = size_t{8} << 20;

inline std::unique_ptr<Patched> make_patched() {
  auto p = std::make_unique<Patched>();
  p->buf = ExecBuffer(kBufferBytes);
  VI_REQUIRE(p->buf.valid());
  p->base = reinterpret_cast<uint64_t>(p->buf.data());
  return p;
}

// Builds the Image for `g`, recovers the CFG from g.fns, scans (for `host`), plans, emits and applies the patches,
// seals.
inline void finish(Patched& p, const Guest& g, const PatchPolicy& policy, bool require_emit_ok = true,
                   const HostFeatures& host = lunar_lake_like()) {
  p.original = g.code;
  Image& img = p.img;
  img.format = ImageFormat::Pe64;
  img.machine = "x86-64";
  img.type = "dll";
  img.image_base = p.base;
  img.data = g.code;
  Section s;
  s.name = ".text";
  s.vaddr = p.base;
  s.vsize = g.code.size();
  s.file_size = g.code.size();
  s.perms = kPermR | kPermX;
  s.mapped = true;
  img.sections.push_back(s);
  Segment sg;
  sg.type = 1;
  sg.vaddr = p.base;
  sg.vsize = g.code.size();
  sg.file_size = g.code.size();
  sg.perms = kPermR | kPermX;
  sg.loadable = true;
  img.segments.push_back(sg);
  for (size_t i = 0; i < g.fns.size(); ++i)
    img.function_hints.push_back({g.fns[i], 0, HintSource::Export, "fn" + std::to_string(i)});
  for (const auto& [va, type] : g.relocs) img.relocations.push_back({va, type, 0, {}});
  CfgOptions o;
  o.extra_roots = g.fns;
  o.only_extra_roots = true;
  p.prog = recover_cfg(img, o);
  p.scan = scan_program(img, p.prog, host);
  p.plan = plan_patches(img, p.prog, p.scan, policy);
  p.region = p.base + (g.code.size() + 0xFFFF) / 0x10000 * 0x10000;
  auto em = emit_patches(img, p.plan, policy, p.region, kBufferBytes - (p.region - p.base));
  if (!em) std::fprintf(stderr, "    emit_patches: %s at 0x%llx\n", em.error().message.c_str(),
                        (unsigned long long)em.error().offset);
  if (!require_emit_ok && !em) return;
  VI_REQUIRE(em.has_value());
  p.em = std::move(*em);
  std::vector<uint8_t> code = g.code;
  for (const auto& w : p.em.image_writes) {
    VI_REQUIRE(w.address >= p.base && w.address + w.bytes.size() <= p.base + code.size());
    std::copy(w.bytes.begin(), w.bytes.end(), code.begin() + static_cast<ptrdiff_t>(w.address - p.base));
  }
  VI_REQUIRE(p.buf.append(code, 16) == 0);
  VI_REQUIRE(p.buf.append(p.em.region, 0x10000) == p.region - p.base);
  VI_REQUIRE(p.buf.seal_code(static_cast<size_t>(p.region - p.base + p.em.data_offset)));
  p.data = reinterpret_cast<PatchData*>(p.buf.writable(static_cast<size_t>(p.region - p.base + p.em.data_offset),
                                                       sizeof(PatchData)));
  VI_REQUIRE(p.data != nullptr);
  VI_REQUIRE(p.data->temp_mxcsr == kTempMxcsr);
}

inline uint32_t lane32(const uint8_t* y, unsigned lane) {
  uint32_t v = 0;
  std::memcpy(&v, y + 4 * lane, 4);
  return v;
}
inline void set_lane32(uint8_t* y, unsigned lane, uint32_t v) { std::memcpy(y + 4 * lane, &v, 4); }

}  // namespace pt
