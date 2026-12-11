// vi_isa_bridge CLI: load a guest DLL through the B1 bridge and report, or call one of its exports.
//   vi_isa_bridge load <dll> [--report r.json] [--policy p.json] [--allow dll!name]... [--require-preferred-base]
//   vi_isa_bridge call <dll> <export> [u64 args (up to 4)]... [--policy p.json] [--allow dll!name]...
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "vi/core/fs.h"
#include "vi/isa_bridge/guest_module.h"

namespace {

using vi::isa_bridge::GuestModule;
using vi::isa_bridge::LoadOptions;

int usage() {
  std::fprintf(stderr,
               "usage:\n"
               "  vi_isa_bridge load <dll> [--report r.json] [--policy p.json] [--allow dll!name]... "
               "[--require-preferred-base]\n"
               "  vi_isa_bridge call <dll> <export> [u64 args, up to 4]... [--policy p.json] [--allow dll!name]...\n"
               "Imports resolve to --allow'ed exports of DLLs already loaded in this process; anything else gets a\n"
               "stub that raises 0x%08X (unresolved import).\n",
               vi::isa_bridge::kUnresolvedImportException);
  return 2;
}

struct Args {
  std::string cmd, dll, fn, report, policy;
  std::vector<uint64_t> values;
  LoadOptions opt;
};

bool parse(int argc, char** argv, Args& a) {
  if (argc < 3) return false;
  a.cmd = argv[1];
  a.dll = argv[2];
  int i = 3;
  if (a.cmd == "call") {
    if (argc < 4) return false;
    a.fn = argv[i++];
  } else if (a.cmd != "load") {
    return false;
  }
  for (; i < argc; ++i) {
    const std::string s = argv[i];
    auto next = [&](std::string& dst) {
      if (i + 1 >= argc) return false;
      dst = argv[++i];
      return true;
    };
    if (s == "--report" && a.cmd == "load") {
      if (!next(a.report)) return false;
    } else if (s == "--policy") {
      if (!next(a.policy)) return false;
    } else if (s == "--allow") {
      std::string v;
      if (!next(v)) return false;
      const size_t bang = v.find('!');
      if (bang == std::string::npos || bang == 0 || bang + 1 == v.size()) return false;
      a.opt.host_exports.push_back({v.substr(0, bang), v.substr(bang + 1)});
    } else if (s == "--require-preferred-base" && a.cmd == "load") {
      a.opt.require_preferred_base = true;
    } else if (a.cmd == "call" && a.values.size() < 4) {
      auto v = vi::recomp::parse_u64(s);
      if (!v) return false;
      a.values.push_back(*v);
    } else {
      return false;
    }
  }
  return true;
}

using Fn4 = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t);

// Win64 passes the first four integer arguments in RCX/RDX/R8/R9, so a 4-argument call serves 0..4 parameters.
DWORD call_guarded(Fn4 fn, const uint64_t (&v)[4], uint64_t& result) {
  __try {
    result = fn(v[0], v[1], v[2], v[3]);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return GetExceptionCode();
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  Args a;
  if (!parse(argc, argv, a)) return usage();
  if (!a.policy.empty()) {
    auto bytes = vi::recomp::read_file_bytes(a.policy, 16u << 20);
    if (!bytes) {
      std::fprintf(stderr, "ERROR policy: %s\n", bytes.error().message.c_str());
      return 1;
    }
    auto p = vi::recomp::policy_from_json_text(std::string_view(reinterpret_cast<const char*>(bytes->data()), bytes->size()));
    if (!p) {
      std::fprintf(stderr, "ERROR policy: %s\n", p.error().message.c_str());
      return 1;
    }
    a.opt.policy = std::move(*p);
  }
  auto m = GuestModule::load(a.dll, a.opt);
  if (!m) {
    std::fprintf(stderr, "ERROR load: %s (at %s)\n", m.error().message.c_str(), vi::recomp::hex_addr(m.error().offset).c_str());
    return 1;
  }
  if (a.cmd == "load") {
    const vi::json::Value r = m->report();
    std::printf("base %s (%s preferred %s)\n", vi::recomp::hex_addr(m->base()).c_str(),
                m->at_preferred_base() ? "at" : "NOT at", vi::recomp::hex_addr(m->preferred_base()).c_str());
    for (const auto& im : m->imports())
      std::printf("import %s!%s -> %s\n", im.dll.c_str(), im.name.c_str(), std::string(to_string(im.binding)).c_str());
    for (const auto& [k, n] : m->plan().counts().by_kind)
      std::printf("patch %s: %llu\n", k.c_str(), static_cast<unsigned long long>(n));
    std::printf("unwind: %u function-table entries registered (%zu trampoline ranges, %zu MXCSR windows)\n",
                m->function_table_entries(), m->unwind_ranges().size(), m->mxcsr_windows().size());
    if (!a.report.empty()) {
      auto w = vi::fs::atomic_write(a.report, r.dump());
      if (!w) {
        std::fprintf(stderr, "ERROR report: %s\n", w.error().message.c_str());
        return 1;
      }
    }
    return 0;
  }
  const auto fn = m->export_fn<Fn4>(a.fn);
  if (!fn) {
    std::fprintf(stderr, "ERROR call: no export '%s'\n", a.fn.c_str());
    return 1;
  }
  uint64_t v[4] = {};
  for (size_t i = 0; i < a.values.size(); ++i) v[i] = a.values[i];
  uint64_t result = 0;
  if (const DWORD code = call_guarded(fn, v, result)) {
    std::fprintf(stderr, "ERROR call: exception 0x%08lX\n", code);
    return 1;
  }
  std::printf("%s -> %llu (0x%llx)\n", a.fn.c_str(), static_cast<unsigned long long>(result),
              static_cast<unsigned long long>(result));
  return 0;
}
