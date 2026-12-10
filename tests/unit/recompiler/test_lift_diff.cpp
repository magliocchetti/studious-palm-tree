// End-to-end static recompilation differential test.
// Build step: `vi_recomp lift guest_dll.dll --functions ...` -> lifted_guest.cpp (compiled into this exe).
// Here: LoadLibrary(guest_dll) for the native reference, rebase the lifted code onto the loaded module
// (guest and host share one address space), then compare native vs lifted on 10k pseudo-random inputs
// per function. Every lifted function must match bit-exactly, return with rsp += 8 and preserve the
// Win64 callee-saved registers; rejected functions must carry a diagnostic. Nothing may mismatch.
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "vi/core/json_read.h"
#include "vi/core/test.h"
#include "vi/recomp/image.h"
#include "vi/recomp/lifted_rt.h"

using namespace vi::lrt;

namespace {

uint64_t splitmix(uint64_t& s) {
  uint64_t z = (s += 0x9E3779B97F4A7C15ull);
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return z ^ (z >> 31);
}

struct Spec {
  const char* name;
  unsigned ret_bits;
  std::function<void(uint64_t& seed, uint64_t* args)> gen;
  std::function<uint64_t(FARPROC native, const uint64_t* args)> call;
};

std::vector<uint8_t>& host_buffer() {
  static std::vector<uint8_t> b = [] {
    std::vector<uint8_t> v(1024);
    uint64_t s = 99;
    for (auto& x : v) x = static_cast<uint8_t>(splitmix(s));
    return v;
  }();
  return b;
}

template <class F>
F as(FARPROC p) {
  return reinterpret_cast<F>(reinterpret_cast<void*>(p));
}

std::vector<Spec> specs() {
  using u64 = uint64_t;
  return {
      {"guest_gcd", 64,
       [](u64& s, u64* a) {
         a[0] = splitmix(s) >> (splitmix(s) % 64);
         a[1] = splitmix(s) >> (splitmix(s) % 64);
         if (splitmix(s) % 50 == 0) a[1] = 0;
       },
       [](FARPROC f, const u64* a) { return as<u64 (*)(u64, u64)>(f)(a[0], a[1]); }},
      {"guest_fib_iter", 64, [](u64& s, u64* a) { a[0] = splitmix(s) % 300; },
       [](FARPROC f, const u64* a) { return as<u64 (*)(uint32_t)>(f)(static_cast<uint32_t>(a[0])); }},
      {"guest_popcount_loop", 32, [](u64& s, u64* a) { a[0] = splitmix(s) & splitmix(s) >> (splitmix(s) % 8); },
       [](FARPROC f, const u64* a) { return static_cast<u64>(as<uint32_t (*)(u64)>(f)(a[0])); }},
      {"guest_collatz_steps", 32, [](u64& s, u64* a) { a[0] = splitmix(s) % 1000000; },
       [](FARPROC f, const u64* a) { return static_cast<u64>(as<uint32_t (*)(u64)>(f)(a[0])); }},
      {"guest_dense_switch", 32,
       [](u64& s, u64* a) {
         a[0] = splitmix(s) % 16;  // 0..11 = cases, 12..15 = default
         a[1] = static_cast<uint32_t>(splitmix(s));
       },
       [](FARPROC f, const u64* a) {
         return static_cast<u64>(static_cast<uint32_t>(
             as<int32_t (*)(uint32_t, int32_t)>(f)(static_cast<uint32_t>(a[0]), static_cast<int32_t>(a[1]))));
       }},
      {"guest_checksum", 32,
       [](u64& s, u64* a) {
         a[0] = reinterpret_cast<u64>(host_buffer().data() + splitmix(s) % 64);
         a[1] = splitmix(s) % 512;
       },
       [](FARPROC f, const u64* a) {
         return static_cast<u64>(as<uint32_t (*)(const uint8_t*, size_t)>(f)(reinterpret_cast<const uint8_t*>(a[0]), a[1]));
       }},
      {"guest_factorial", 64, [](u64& s, u64* a) { a[0] = splitmix(s) % 30; },
       [](FARPROC f, const u64* a) { return as<u64 (*)(uint32_t)>(f)(static_cast<uint32_t>(a[0])); }},
      {"guest_bubble_sort", 32, [](u64& s, u64* a) { a[0] = splitmix(s); },
       [](FARPROC f, const u64* a) { return static_cast<u64>(as<uint32_t (*)(u64)>(f)(a[0])); }},
      {"guest_gcd3", 64,
       [](u64& s, u64* a) {
         const u64 g = 1 + splitmix(s) % 1000;
         for (int i = 0; i < 3; ++i) a[i] = g * (splitmix(s) >> (20 + splitmix(s) % 40));
       },
       [](FARPROC f, const u64* a) { return as<u64 (*)(u64, u64, u64)>(f)(a[0], a[1], a[2]); }},
      {"guest_mix6", 64,
       [](u64& s, u64* a) {
         for (int i = 0; i < 6; ++i) a[i] = splitmix(s) >> (splitmix(s) % 64);
       },
       [](FARPROC f, const u64* a) {
         using I = int64_t;
         return static_cast<u64>(as<I (*)(I, I, I, I, I, I)>(f)(static_cast<I>(a[0]), static_cast<I>(a[1]),
                                                                 static_cast<I>(a[2]), static_cast<I>(a[3]),
                                                                 static_cast<I>(a[4]), static_cast<I>(a[5])));
       }},
  };
}

// Calls a lifted function with the Win64 calling convention on a private guest stack.
struct GuestCall {
  std::vector<uint64_t> stack = std::vector<uint64_t>(1 << 16);  // 512 KiB
  uint64_t rsp_after = 0, rsp_before = 0;
  bool callee_saved_ok = true;

  uint64_t operator()(LiftedFn fn, const uint64_t* args, uint64_t& seed) {
    GuestCpu c;
    for (auto& r : c.gpr) r = splitmix(seed);  // garbage everywhere: lifted code must not depend on it
    uint64_t rsp = (reinterpret_cast<uint64_t>(stack.data() + stack.size()) - 0x200) & ~0xFull;
    rsp -= 8;  // return-address slot: at entry rsp % 16 == 8, as after a real `call`
    std::memcpy(reinterpret_cast<void*>(rsp), &kSentinel, 8);
    for (int i = 4; i < 6; ++i) std::memcpy(reinterpret_cast<void*>(rsp + 0x28 + 8 * (i - 4)), &args[i], 8);
    c.gpr[RSP] = rsp;
    c.gpr[RCX] = args[0];
    c.gpr[RDX] = args[1];
    c.gpr[R8] = args[2];
    c.gpr[R9] = args[3];
    const int saved[] = {RBX, RBP, RSI, RDI, R12, R13, R14, R15};
    uint64_t before[8];
    for (int i = 0; i < 8; ++i) before[i] = c.gpr[saved[i]];
    rsp_before = rsp;
    fn(c);
    rsp_after = c.gpr[RSP];
    callee_saved_ok = true;
    for (int i = 0; i < 8; ++i) callee_saved_ok = callee_saved_ok && before[i] == c.gpr[saved[i]];
    return c.gpr[RAX];
  }
  static constexpr uint64_t kSentinel = 0x5E1715E1715E1715ull;
};

const LiftedFunction* lifted_entry(const char* name) {
  for (size_t i = 0; i < vi_lifted_function_count; ++i)
    if (std::strcmp(vi_lifted_functions[i].name, name) == 0) return &vi_lifted_functions[i];
  return nullptr;
}

}  // namespace

VI_TEST(lift_diff_native_vs_lifted) {
  HMODULE h = LoadLibraryA(VI_GUEST_DLL_PATH);
  VI_REQUIRE(h != nullptr);
  vi_lifted_set_runtime_base(reinterpret_cast<uint64_t>(h));
  std::printf("    guest_dll loaded at %p (preferred base 0x%llx); %zu functions in the lifted table\n",
              static_cast<void*>(h), static_cast<unsigned long long>(vi_lifted_preferred_base), vi_lifted_function_count);
  GuestCall call;
  constexpr int kIters = 10000;
  int lifted_ok = 0, rejected = 0;
  uint64_t total_mismatch = 0, total_abi = 0, total_faults = 0;
  for (const Spec& sp : specs()) {
    const LiftedFunction* e = lifted_entry(sp.name);
    FARPROC native = GetProcAddress(h, sp.name);
    VI_REQUIRE(native != nullptr);
    if (!e) {
      std::printf("    %-22s MISSING from the lifted table\n", sp.name);
      VI_CHECK(e != nullptr);
      continue;
    }
    // The lifted function must correspond to the very same export.
    VI_CHECK_EQ(e->guest_va - vi_lifted_preferred_base + reinterpret_cast<uint64_t>(h),
                reinterpret_cast<uint64_t>(native));
    if (!e->fn) {
      ++rejected;
      std::printf("    %-22s REJECTED: %s\n", sp.name, e->diagnostic ? e->diagnostic : "(no diagnostic)");
      VI_CHECK(e->diagnostic && std::strlen(e->diagnostic) > 0);
      continue;
    }
    uint64_t seed = 0xD1FF0000 + std::hash<std::string>{}(sp.name);
    uint64_t mismatch = 0, abi = 0, faults = 0;
    const uint64_t mask = sp.ret_bits == 64 ? ~0ull : ((1ull << sp.ret_bits) - 1);
    for (int it = 0; it < kIters; ++it) {
      uint64_t args[6] = {};
      sp.gen(seed, args);
      const uint64_t want = sp.call(native, args) & mask;
      uint64_t got = 0;
      try {
        got = call(e->fn, args, seed) & mask;
      } catch (const GuestFault& f) {
        if (++faults <= 3) std::printf("      fault: %s\n", f.what());
        continue;
      }
      if (got != want && ++mismatch <= 3)
        std::printf("      MISMATCH %s(%llx, %llx, %llx, ...): native=%llx lifted=%llx\n", sp.name,
                    (unsigned long long)args[0], (unsigned long long)args[1], (unsigned long long)args[2],
                    (unsigned long long)want, (unsigned long long)got);
      if (call.rsp_after != call.rsp_before + 8 || !call.callee_saved_ok) ++abi;
    }
    std::printf("    %-22s lifted: %d/%d match, %llu mismatches, %llu ABI violations, %llu faults\n", sp.name,
                kIters - static_cast<int>(mismatch + faults), kIters, (unsigned long long)mismatch,
                (unsigned long long)abi, (unsigned long long)faults);
    total_mismatch += mismatch;
    total_abi += abi;
    total_faults += faults;
    if (!mismatch && !abi && !faults) ++lifted_ok;
  }
  // Floating point is outside the supported subset: it must be rejected, never approximated.
  const LiftedFunction* fp = lifted_entry("guest_float_mix");
  VI_REQUIRE(fp);
  VI_CHECK(fp->fn == nullptr);
  if (fp->diagnostic) std::printf("    %-22s REJECTED (expected): %s\n", "guest_float_mix", fp->diagnostic);
  std::printf("    summary: %d lifted+matched, %d rejected, %llu mismatches, %llu ABI violations, %llu faults\n",
              lifted_ok, rejected, (unsigned long long)total_mismatch, (unsigned long long)total_abi,
              (unsigned long long)total_faults);
  VI_CHECK_EQ(total_mismatch, uint64_t{0});
  VI_CHECK_EQ(total_abi, uint64_t{0});
  VI_CHECK_EQ(total_faults, uint64_t{0});
  // Every integer guest function is accounted for (lifted+matched or rejected with a diagnostic). The
  // guest code was written for the supported subset; with this toolchain all 10 lift (see report), and
  // the floor below guards against regressions without demanding coverage of future compiler output.
  VI_CHECK_EQ(lifted_ok + rejected, 10);
  VI_CHECK(lifted_ok >= 8);
  FreeLibrary(h);
}

VI_TEST(lift_diff_report_consistent) {
  auto bytes = vi::recomp::read_file_bytes(VI_LIFT_REPORT_PATH);
  VI_REQUIRE(bytes.has_value());
  auto doc = vi::json::parse(std::string_view(reinterpret_cast<const char*>(bytes->data()), bytes->size()));
  VI_REQUIRE(doc.has_value());
  const vi::json::Value* fns = doc->find("functions");
  VI_REQUIRE(fns && fns->as_array() && fns->as_array()->size() == vi_lifted_function_count);
  // Typed field access: a missing key or a wrong type fails the test instead of dereferencing null.
  auto str = [](const vi::json::Value& o, const char* k) -> std::string {
    const vi::json::Value* v = o.find(k);
    VI_REQUIRE(v && v->as_string());
    return *v->as_string();
  };
  auto flag = [](const vi::json::Value& o, const char* k) -> bool {
    const vi::json::Value* v = o.find(k);
    VI_REQUIRE(v && v->as_bool());
    return *v->as_bool();
  };
  size_t lifted = 0;
  for (size_t i = 0; i < vi_lifted_function_count; ++i) {
    const vi::json::Value& o = (*fns->as_array())[i];
    VI_CHECK_EQ(str(o, "name"), std::string(vi_lifted_functions[i].name));
    const bool l = flag(o, "lifted");
    VI_CHECK_EQ(l, vi_lifted_functions[i].fn != nullptr);
    lifted += l;
    if (!l) VI_CHECK(!str(o, "diagnostic").empty());
  }
  const vi::json::Value* nl = doc->find("functions_lifted");
  VI_REQUIRE(nl && nl->as_uint64());
  VI_CHECK_EQ(static_cast<uint64_t>(lifted), *nl->as_uint64());
  // When the dense switch lifts, it must have gone through jump-table -> switch lowering.
  for (const auto& o : *fns->as_array())
    if (str(o, "name") == "guest_dense_switch" && flag(o, "lifted")) {
      const vi::json::Value* jt = o.find("jump_tables");
      VI_CHECK(jt && jt->as_uint64().value_or(0) >= 1);
    }
}
