// vi_gpu_xlat: RDNA2 gfx1030 code object -> HLSL -> DXIL, optionally run on the D3D12 device and checked against the
// B2 interpreter.
//
//   vi_gpu_xlat translate <obj> --kernel K --out k.hlsl [--dxil k.dxil] [--ir k.ir] [--run --seed N]
//               [--manifest m.json] [--wg X,Y,Z] [--bpermute read_lane_at|uniform_loop] [--source edited.hlsl]
//               [--dxc-opt -O3|-O2|-O1|-O0|-Od] [--no-salt]
//
// The launch (work-group size, grid) and, for --run, the inputs come from the corpus manifest (default: manifest.json
// beside <obj>; tests/gpu_corpus/out). --wg overrides the work-group size for translation. --run compares every
// buffer argument of the GPU result with the interpreter's: integers bit-exact, floats within the manifest's
// ulp_budget. --source compiles (and runs) a hand-edited HLSL file in place of the emitted one, which is still written
// to --out: the way to bisect a translation on the device. --dxc-opt replaces DXC's optimisation flag (default -O3)
// and --no-salt emits the loop-carried variables unsalted (EmitOptions::salt_loop_carried): together they reproduce the
// driver fault described in dxc_compile.cpp, e.g. `--no-salt --dxc-opt -O3` on k07_nested_loop_divergent.
// Exit codes: 0 success, 1 refusal / error / mismatch, 2 usage.
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "vi/core/fs.h"
#include "vi/core/json_read.h"
#include "vi/core/win.h"
#include "vi/gpu_xlat/code_object.h"
#include "vi/gpu_xlat/hlsl_emitter.h"
#include "vi/gpu_xlat/interp.h"
#include "vi/gpu_xlat/ir.h"

#if VI_GPU_XLAT_HAVE_GPU
#include "vi/core/d3d12_agility.h"
#include "vi/gpu_xlat/dispatch.h"

VI_D3D12_AGILITY_SDK_EXPORTS()
#endif

namespace {

using namespace vi::gpu_xlat;

struct Options {
  std::filesystem::path object, out, dxil, ir, manifest, source;
  std::string kernel;
  std::optional<std::array<uint32_t, 3>> wg;
  hlsl::BpermuteLowering bpermute = hlsl::BpermuteLowering::ReadLaneAt;
  std::string dxc_opt;  // empty: Shader::optimization
  bool salt = true;
  bool run = false;
  uint32_t seed = 1;
};

int usage(const char* why) {
  std::fprintf(stderr,
               "error: %s\nusage: vi_gpu_xlat translate <obj> --kernel K --out k.hlsl [--dxil k.dxil] [--ir k.ir]\n"
               "                   [--run --seed N] [--manifest m.json] [--wg X,Y,Z] "
               "[--bpermute read_lane_at|uniform_loop] [--source edited.hlsl]\n"
               "                   [--dxc-opt -O3|-O2|-O1|-O0|-Od] [--no-salt]\n",
               why);
  return 2;
}

std::optional<uint32_t> parse_u32(std::string_view s) {
  if (s.empty() || s.size() > 10) return std::nullopt;
  uint64_t v = 0;
  for (char c : s) {
    if (c < '0' || c > '9') return std::nullopt;
    v = v * 10 + static_cast<uint64_t>(c - '0');
  }
  return v <= 0xFFFFFFFFu ? std::optional<uint32_t>(static_cast<uint32_t>(v)) : std::nullopt;
}

std::filesystem::path to_path(const std::string& utf8) { return std::filesystem::path(vi::to_wide(utf8)); }
std::string u8(const std::filesystem::path& p) { return vi::to_utf8(p.wstring()); }

// `argv` holds the UTF-8 arguments.
std::optional<Options> parse(const std::vector<std::string>& argv, const char*& why) {
  Options o;
  const int argc = static_cast<int>(argv.size());
  if (argc < 3 || argv[1] != "translate") {
    why = "expected: translate <obj>";
    return std::nullopt;
  }
  o.object = to_path(argv[2]);
  for (int i = 3; i < argc; ++i) {
    const std::string_view a = argv[i];
    auto value = [&]() -> const char* { return i + 1 < argc ? argv[++i].c_str() : nullptr; };
    const char* v = nullptr;
    if (a == "--run") {
      o.run = true;
    } else if (a == "--no-salt") {
      o.salt = false;
    } else if (a == "--dxc-opt" && (v = value())) {
      const std::string_view opt = v;
      if (opt != "-O3" && opt != "-O2" && opt != "-O1" && opt != "-O0" && opt != "-Od") {
        why = "--dxc-opt is -O3, -O2, -O1, -O0 or -Od";
        return std::nullopt;
      }
      o.dxc_opt = v;
    } else if (a == "--kernel" && (v = value())) {
      o.kernel = v;
    } else if (a == "--out" && (v = value())) {
      o.out = to_path(v);
    } else if (a == "--dxil" && (v = value())) {
      o.dxil = to_path(v);
    } else if (a == "--ir" && (v = value())) {
      o.ir = to_path(v);
    } else if (a == "--manifest" && (v = value())) {
      o.manifest = to_path(v);
    } else if (a == "--source" && (v = value())) {
      o.source = to_path(v);
    } else if (a == "--seed" && (v = value())) {
      const auto s = parse_u32(v);
      if (!s) {
        why = "--seed needs an unsigned 32-bit integer";
        return std::nullopt;
      }
      o.seed = *s;
    } else if (a == "--wg" && (v = value())) {
      std::array<uint32_t, 3> wg{};
      std::string_view rest = v;
      for (size_t d = 0; d < 3; ++d) {
        const size_t comma = rest.find(',');
        const auto x = parse_u32(rest.substr(0, comma));
        if (!x || *x == 0 || (d < 2) == (comma == std::string_view::npos)) {
          why = "--wg needs X,Y,Z (positive integers)";
          return std::nullopt;
        }
        wg[d] = *x;
        rest = comma == std::string_view::npos ? std::string_view() : rest.substr(comma + 1);
      }
      o.wg = wg;
    } else if (a == "--bpermute" && (v = value())) {
      if (std::string_view(v) == "read_lane_at") {
        o.bpermute = hlsl::BpermuteLowering::ReadLaneAt;
      } else if (std::string_view(v) == "uniform_loop") {
        o.bpermute = hlsl::BpermuteLowering::UniformLoop;
      } else {
        why = "--bpermute is read_lane_at or uniform_loop";
        return std::nullopt;
      }
    } else {
      why = "unknown or incomplete option";
      return std::nullopt;
    }
  }
  if (o.kernel.empty() || o.out.empty()) {
    why = "--kernel and --out are required";
    return std::nullopt;
  }
  if (o.manifest.empty()) o.manifest = o.object.parent_path() / "manifest.json";
  return o;
}

bool write_file(const std::filesystem::path& p, std::string_view bytes) {
  if (auto r = vi::fs::atomic_write(p, bytes); !r) {
    std::fprintf(stderr, "error: cannot write %s: %s\n", u8(p).c_str(), r.error().message.c_str());
    return false;
  }
  return true;
}

// The manifest entry of the kernel, when the manifest exists and lists it.
std::optional<interp::CorpusKernel> corpus_entry(const Options& o) {
  auto text = vi::fs::read_file(o.manifest);
  if (!text) return std::nullopt;
  auto doc = vi::json::parse(*text);
  if (!doc) return std::nullopt;
  auto corpus = interp::load_corpus(*doc);
  if (!corpus) return std::nullopt;
  for (interp::CorpusKernel& ck : *corpus) {
    if (ck.name == o.kernel) return std::move(ck);
  }
  return std::nullopt;
}

#if VI_GPU_XLAT_HAVE_GPU
// Distance in units in the last place between two binary32 / binary16 bit patterns (sign-magnitude ordering).
uint64_t ulp_distance(uint32_t a, uint32_t b, uint32_t sign_bit) {
  auto key = [&](uint32_t x) -> int64_t { return (x & sign_bit) != 0 ? -int64_t{x & (sign_bit - 1)} : int64_t{x}; };
  const int64_t d = key(a) - key(b);
  return static_cast<uint64_t>(d < 0 ? -d : d);
}

// Compares the buffer arguments of two runs; prints the first differences.
bool same_buffers(const interp::CorpusKernel& ck, const std::vector<std::vector<uint8_t>>& want,
                  const std::vector<std::vector<uint8_t>>& got) {
  const auto& margs = *ck.args.as_array();
  size_t bad = 0;
  for (size_t i = 0; i < margs.size(); ++i) {
    const std::string* kind = margs[i].find("kind")->as_string();
    if (kind == nullptr || *kind != "buffer") continue;
    const std::string elem = *margs[i].find("elem")->as_string();
    const size_t es = elem == "u64" ? 8 : elem == "f16" ? 2 : 4;
    for (size_t off = 0; off + es <= want[i].size(); off += es) {
      uint64_t w = 0, g = 0;
      std::memcpy(&w, want[i].data() + off, es);
      std::memcpy(&g, got[i].data() + off, es);
      bool ok = w == g;
      if (!ok && elem == "f32") ok = ulp_distance(uint32_t(w), uint32_t(g), 0x80000000u) <= ck.ulp_budget;
      if (!ok && elem == "f16") ok = ulp_distance(uint32_t(w), uint32_t(g), 0x8000u) <= ck.ulp_budget;
      if (!ok && bad++ < 8) {
        std::fprintf(stderr, "  %s[%zu]: interpreter 0x%llx, GPU 0x%llx\n", margs[i].find("name")->as_string()->c_str(),
                     off / es, static_cast<unsigned long long>(w), static_cast<unsigned long long>(g));
      }
    }
  }
  return bad == 0;
}

// Runs the compiled shader and the interpreter on the manifest inputs of `seed` and compares the results.
int run_on_gpu(const Options& o, vi::gpu::Device& dev, const dispatch::Executor& ex, const hlsl::Shader& sh,
               std::span<const uint8_t> dxil, const code_object::CodeObject& co, const code_object::Kernel& k,
               const interp::CorpusKernel& ck, const interp::Dispatch& d) {
  auto prog = ex.load(sh, dxil);
  if (!prog) {
    std::fprintf(stderr, "error: %s\n", dispatch::describe(prog.error()).c_str());
    return 1;
  }
  auto kernel = ir::translate(co, k);
  auto in = interp::corpus_inputs(ck, d, o.seed);
  if (!kernel || !in) {
    std::fprintf(stderr, "error: %s\n", !kernel ? kernel.error().message.c_str() : in.error().c_str());
    return 1;
  }
  std::vector<std::vector<uint8_t>> want = *in, got = *in;
  if (auto r = interp::run_corpus(*kernel, ck, d, want); !r) {
    std::fprintf(stderr, "error: interpreter: %s (pc 0x%llx)\n", r.error().message.c_str(),
                 static_cast<unsigned long long>(r.error().pc));
    return 1;
  }
  if (auto r = dispatch::run_corpus(ex, *prog, kernel->info, ck, d, got); !r) {
    std::fprintf(stderr, "error: GPU: %s\n", dispatch::describe(r.error()).c_str());
    return 1;
  }
  const bool same = same_buffers(ck, want, got);
  std::printf("%s seed %u, grid %ux%ux%u x work-group %ux%ux%u on %s: GPU %s the interpreter (ulp budget %u)\n",
              ck.name.c_str(), o.seed, d.grid[0], d.grid[1], d.grid[2], d.workgroup_size[0], d.workgroup_size[1],
              d.workgroup_size[2], dev.adapter_info().name.c_str(), same ? "matches" : "DIFFERS FROM", ck.ulp_budget);
  return same ? 0 : 1;
}
#endif

int translate(const Options& o) {
  auto bytes = vi::fs::read_file(o.object);
  if (!bytes) {
    std::fprintf(stderr, "error: cannot read %s: %s\n", u8(o.object).c_str(), bytes.error().message.c_str());
    return 1;
  }
  const auto* data = reinterpret_cast<const uint8_t*>(bytes->data());
  auto co = code_object::parse(std::span<const uint8_t>(data, bytes->size()));
  if (!co) {
    std::fprintf(stderr, "error: %s (offset %llu)\n", co.error().message.c_str(),
                 static_cast<unsigned long long>(co.error().offset));
    return 1;
  }
  const code_object::Kernel* k = nullptr;
  for (const code_object::Kernel& c : co->kernels) {
    if (c.name == o.kernel) k = &c;
  }
  if (k == nullptr) {
    std::fprintf(stderr, "error: no kernel '%s' in %s\n", o.kernel.c_str(), u8(o.object).c_str());
    return 1;
  }
  const std::optional<interp::CorpusKernel> ck = corpus_entry(o);
  if (o.run && !ck) {
    std::fprintf(stderr, "error: --run needs the kernel's entry in %s\n", u8(o.manifest).c_str());
    return 1;
  }
  interp::Dispatch d;
  d.workgroup_size = {64, 1, 1};
  if (ck) d = ck->dispatch;
  if (o.wg) d.workgroup_size = *o.wg;

  hlsl::EmitOptions eo;
  eo.workgroup_size = d.workgroup_size;
  eo.bpermute = o.bpermute;
  eo.salt_loop_carried = o.salt;
#if VI_GPU_XLAT_HAVE_GPU
  // --run translates for the device's groupshared limit; otherwise the D3D12 default limit applies.
  std::unique_ptr<vi::gpu::Device> dev;
  std::optional<dispatch::Executor> ex;
  if (o.run) {
    try {
      dev = vi::gpu::Device::create();
    } catch (const vi::gpu::GpuError& e) {
      std::fprintf(stderr, "error: no D3D12 device: %s\n", e.what());
      return 1;
    }
    ex.emplace(*dev);
    eo.max_groupshared_bytes = ex->max_groupshared_bytes();
  }
#else
  if (o.run) {
    std::fprintf(stderr, "error: --run needs vi_gpu (VI_BUILD_GPU=ON)\n");
    return 1;
  }
#endif
  auto sh = hlsl::translate(*co, *k, eo);
  if (!sh) {
    std::fprintf(stderr, "refused: %s (pc 0x%llx)\n", sh.error().message.c_str(),
                 static_cast<unsigned long long>(sh.error().pc));
    return 1;
  }
  if (!write_file(o.out, sh->source)) return 1;
  if (!o.dxc_opt.empty()) sh->optimization = o.dxc_opt;
  std::printf("%s: %s %s, %u threads per group, %u bytes groupshared, %u s_barrier(s), %u LDS sync point(s)%s -> %s\n",
              sh->name.c_str(), sh->profile.c_str(), sh->optimization.c_str(), sh->threads, sh->groupshared_bytes,
              sh->barrier_points, sh->sync_points, o.salt ? "" : ", unsalted", u8(o.out).c_str());
  if (!o.ir.empty()) {
    auto kernel = ir::translate(*co, *k);
    if (!kernel || !write_file(o.ir, ir::print(*kernel))) return 1;
  }
  if (o.dxil.empty() && !o.run) return 0;
  if (!o.source.empty()) {
    auto text = vi::fs::read_file(o.source);
    if (!text) {
      std::fprintf(stderr, "error: cannot read %s: %s\n", u8(o.source).c_str(), text.error().message.c_str());
      return 1;
    }
    sh->source = std::move(*text);
  }
  auto dxil = hlsl::compile(*sh);
  if (!dxil) {
    std::fprintf(stderr, "error: %s\n", dxil.error().c_str());
    return 1;
  }
  if (!o.dxil.empty()) {
    if (!write_file(o.dxil, std::string_view(reinterpret_cast<const char*>(dxil->data()), dxil->size()))) return 1;
    std::printf("DXIL: %zu bytes -> %s\n", dxil->size(), u8(o.dxil).c_str());
  }
#if VI_GPU_XLAT_HAVE_GPU
  if (o.run) return run_on_gpu(o, *dev, *ex, *sh, *dxil, *co, *k, *ck, d);
#endif
  return 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  std::vector<std::string> args;
  for (int i = 0; i < argc; ++i) args.push_back(vi::to_utf8(argv[i]));
  const char* why = "";
  const std::optional<Options> o = parse(args, why);
  if (!o) return usage(why);
  return translate(*o);
}
