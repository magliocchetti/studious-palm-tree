// vi_recomp CLI: info | disasm | cfg | scan | lift | patch-plan. Machine-readable output is JSON (vi::json).
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "vi/core/log.h"
#include "vi/recomp/cfg.h"
#include "vi/recomp/compat.h"
#include "vi/recomp/decoder.h"
#include "vi/recomp/image.h"
#include "vi/recomp/lifter_c.h"
#include "vi/recomp/patcher.h"

using namespace vi::recomp;

namespace {

int usage() {
  std::fprintf(stderr,
               "usage:\n"
               "  vi_recomp info   <file> [--out info.json]\n"
               "  vi_recomp disasm <file> [--start addr|export] [--count n] [--json] [--out file]\n"
               "  vi_recomp cfg    <file> [--out cfg.json] [--insns] [--no-follow-calls] [--root addr|export]...\n"
               "  vi_recomp scan   <file> [--host-features features.json] [--linear] [--out scan.json]\n"
               "  vi_recomp lift   <file> --functions name[,name...] --out lifted.cpp [--report report.json]\n"
               "                   [--no-comments]\n"
               "  vi_recomp patch-plan <file> [--policy policy.json] [--host-features features.json] --out plan.json\n"
               "Addresses are guest VAs at the preferred image base (decimal or 0x-hex).\n"
               "Without --host-features, `scan` and `patch-plan` use the running machine's CPUID features.\n");
  return 2;
}

struct Args {
  std::string cmd, file, out, start, host_features, report, policy;
  std::vector<std::string> roots, functions;
  size_t count = 32;
  bool json = false, insns = false, follow_calls = true, linear = false, comments = true;
};

bool parse_args(int argc, char** argv, Args& a) {
  if (argc < 3) return false;
  a.cmd = argv[1];
  a.file = argv[2];
  for (int i = 3; i < argc; ++i) {
    const std::string_view s = argv[i];
    auto next = [&](std::string& dst) {
      if (i + 1 >= argc) return false;
      dst = argv[++i];
      return true;
    };
    std::string tmp;
    if (s == "--out") {
      if (!next(a.out)) return false;
    } else if (s == "--start") {
      if (!next(a.start)) return false;
    } else if (s == "--count") {
      if (!next(tmp)) return false;
      auto v = parse_u64(tmp);
      if (!v) return false;
      a.count = static_cast<size_t>(*v);
    } else if (s == "--json") {
      a.json = true;
    } else if (s == "--insns") {
      a.insns = true;
    } else if (s == "--no-follow-calls") {
      a.follow_calls = false;
    } else if (s == "--root") {
      if (!next(tmp)) return false;
      a.roots.push_back(tmp);
    } else if (s == "--host-features") {
      if (!next(a.host_features)) return false;
    } else if (s == "--policy") {
      if (!next(a.policy)) return false;
    } else if (s == "--linear") {
      a.linear = true;
    } else if (s == "--functions") {
      if (!next(tmp)) return false;
      size_t p = 0;
      while (p <= tmp.size()) {
        size_t q = tmp.find(',', p);
        if (q == std::string::npos) q = tmp.size();
        if (q > p) a.functions.push_back(tmp.substr(p, q - p));
        p = q + 1;
      }
    } else if (s == "--report") {
      if (!next(a.report)) return false;
    } else if (s == "--no-comments") {
      a.comments = false;
    } else {
      std::fprintf(stderr, "unknown option: %s\n", argv[i]);
      return false;
    }
  }
  return true;
}

bool write_text(const std::string& path, const std::string& text) {
  if (path.empty()) {
    std::fwrite(text.data(), 1, text.size(), stdout);
    std::fputc('\n', stdout);
    return true;
  }
  std::ofstream f(path, std::ios::binary);
  if (!f) {
    VI_ERROR("cannot write %s", path.c_str());
    return false;
  }
  f.write(text.data(), static_cast<std::streamsize>(text.size()));
  return static_cast<bool>(f);
}

std::optional<uint64_t> resolve_addr(const Image& img, const std::string& s) {
  if (auto v = parse_u64(s)) return v;
  return img.address_of(s);
}

int cmd_info(const Args& a, const Image& img) {
  return write_text(a.out, image_to_json(img).dump()) ? 0 : 1;
}

int cmd_disasm(const Args& a, const Image& img) {
  uint64_t start = img.has_entry ? img.entry : 0;
  if (!a.start.empty()) {
    auto v = resolve_addr(img, a.start);
    if (!v) {
      VI_ERROR("cannot resolve start '%s'", a.start.c_str());
      return 1;
    }
    start = *v;
  } else if (!img.has_entry) {
    for (const auto& s : img.sections)
      if (s.mapped && (s.perms & kPermX)) {
        start = s.vaddr;
        break;
      }
  }
  auto insns = disassemble(img, start, a.count);
  if (insns.empty()) {
    VI_ERROR("nothing decodable at %s", hex_addr(start).c_str());
    return 1;
  }
  if (a.json) {
    vi::json::Value arr = vi::json::Value::array();
    for (const auto& i : insns) arr.push(insn_to_json(i));
    return write_text(a.out, arr.dump()) ? 0 : 1;
  }
  std::string text;
  for (const auto& i : insns) {
    char line[512];
    std::snprintf(line, sizeof line, "%016llx  %-45s %s\n", static_cast<unsigned long long>(i.address),
                  bytes_hex(i.byte_span()).c_str(), i.text.c_str());
    text += line;
  }
  if (!text.empty()) text.pop_back();
  return write_text(a.out, text) ? 0 : 1;
}

int cmd_cfg(const Args& a, const Image& img) {
  CfgOptions opt;
  opt.follow_calls = a.follow_calls;
  for (const auto& r : a.roots) {
    auto v = resolve_addr(img, r);
    if (!v) {
      VI_ERROR("cannot resolve root '%s'", r.c_str());
      return 1;
    }
    opt.extra_roots.push_back(*v);
  }
  Program p = recover_cfg(img, opt);
  VI_INFO("cfg: %llu functions, %llu blocks, %llu insns, %llu jump tables, %llu unresolved jumps",
          static_cast<unsigned long long>(p.stats.functions), static_cast<unsigned long long>(p.stats.blocks),
          static_cast<unsigned long long>(p.stats.instructions), static_cast<unsigned long long>(p.stats.jump_tables),
          static_cast<unsigned long long>(p.stats.unresolved_indirect_jumps));
  return write_text(a.out, cfg_to_json(p, img, a.insns).dump()) ? 0 : 1;
}

bool load_host(const Args& a, HostFeatures& host) {
  if (a.host_features.empty()) {
    host = HostFeatures::detect();
    return true;
  }
  auto h = HostFeatures::from_json_file(a.host_features);
  if (!h) {
    VI_ERROR("host features: %s", h.error().message.c_str());
    return false;
  }
  host = std::move(*h);
  return true;
}

int cmd_scan(const Args& a, const Image& img) {
  HostFeatures host;
  if (!load_host(a, host)) return 1;
  ScanReport r;
  if (a.linear) {
    r = scan_image_linear(img, host);
  } else {
    Program p = recover_cfg(img);
    r = scan_program(img, p, host);
  }
  VI_INFO("scan (%s): %llu instructions, %zu findings", r.mode.c_str(),
          static_cast<unsigned long long>(r.instructions_scanned), r.findings.size());
  return write_text(a.out, scan_to_json(r).dump()) ? 0 : 1;
}

int cmd_lift(const Args& a, const Image& img) {
  if (a.functions.empty() || a.out.empty()) return usage();
  std::vector<LiftRoot> roots;
  CfgOptions opt;
  opt.only_extra_roots = true;
  for (const auto& n : a.functions) {
    auto v = resolve_addr(img, n);
    if (!v) {
      VI_ERROR("lift: unknown function '%s'", n.c_str());
      return 1;
    }
    roots.push_back({n, *v});
    opt.extra_roots.push_back(*v);
  }
  Program p = recover_cfg(img, opt);
  LiftOptions lo;
  lo.comments = a.comments;
  const std::string& f = a.file;
  const size_t slash = f.find_last_of("/\\");
  lo.source_label = slash == std::string::npos ? f : f.substr(slash + 1);
  auto res = lift_functions(img, p, roots, lo);
  if (!res) {
    VI_ERROR("lift: %s", res.error().message.c_str());
    return 1;
  }
  size_t ok = 0;
  for (const auto& fr : res->functions) {
    if (fr.lifted) ++ok;
    else if (fr.root) VI_WARN("lift: %s rejected: %s", fr.name.c_str(), fr.diagnostic.c_str());
  }
  VI_INFO("lift: %zu/%zu functions lifted", ok, res->functions.size());
  if (!write_text(a.out, res->source)) return 1;
  if (!a.report.empty() && !write_text(a.report, lift_report_to_json(*res).dump())) return 1;
  return 0;
}

// patch-plan: CFG scan -> PatchPlan JSON, plus a dry-run emission (emit_check) at a hypothetical region placed
// right after the image, so every planned trampoline is also encoded once.
int cmd_patch_plan(const Args& a, const Image& img) {
  if (a.out.empty()) return usage();
  PatchPolicy policy;
  if (!a.policy.empty()) {
    auto bytes = read_file_bytes(a.policy, 16u << 20);
    if (!bytes) {
      VI_ERROR("policy: %s", bytes.error().message.c_str());
      return 1;
    }
    auto p = policy_from_json_text(std::string_view(reinterpret_cast<const char*>(bytes->data()), bytes->size()));
    if (!p) {
      VI_ERROR("policy: %s (at byte %llu)", p.error().message.c_str(), static_cast<unsigned long long>(p.error().offset));
      return 1;
    }
    policy = std::move(*p);
  }
  HostFeatures host;
  if (!load_host(a, host)) return 1;
  Program prog = recover_cfg(img);
  ScanReport scan = scan_program(img, prog, host);
  PatchPlan plan = plan_patches(img, prog, scan, policy);
  const PatchCounts c = plan.counts();
  VI_INFO("patch-plan: %llu sites: %llu trampoline, %llu inline, %llu veh, %llu refused; region %llu bytes",
          static_cast<unsigned long long>(c.sites), static_cast<unsigned long long>(c.trampoline),
          static_cast<unsigned long long>(c.inline_rewrite), static_cast<unsigned long long>(c.veh_trap),
          static_cast<unsigned long long>(c.refused), static_cast<unsigned long long>(plan.region_bytes()));

  vi::json::Value j = vi::json::Value::object();
  j["image"] = std::string(to_string(img.format));
  j["image_base"] = hex_addr(img.image_base);
  j["host_features"] = host.to_json();
  j["policy"] = policy_to_json(policy);
  j["instructions_scanned"] = scan.instructions_scanned;
  j["findings"] = static_cast<uint64_t>(scan.findings.size());
  j["plan"] = plan.to_json();
  // Dry run: region at the first 64 KiB boundary after the highest mapped byte (where a loader would put the cave).
  uint64_t end = img.image_base;
  for (const auto& sg : img.segments)
    if (sg.loadable) end = std::max(end, sg.vaddr + sg.vsize);
  const uint64_t region = (end + 0xFFFF) & ~uint64_t{0xFFFF};
  vi::json::Value chk = vi::json::Value::object();
  auto em = emit_patches(img, plan, policy, region, plan.region_bytes());
  chk["ok"] = em.has_value();
  if (em) {
    chk["result"] = emitted_to_json(*em);
  } else {
    chk["error"] = em.error().message;
    chk["at"] = hex_addr(em.error().offset);
    VI_WARN("patch-plan: dry-run emission failed: %s", em.error().message.c_str());
  }
  j["emit_check"] = std::move(chk);
  if (!write_text(a.out, j.dump())) return 1;
  return em ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  Args a;
  if (!parse_args(argc, argv, a)) return usage();
  auto img = load_image_file(a.file);
  if (!img) {
    VI_ERROR("%s: %s (at 0x%llx)", a.file.c_str(), img.error().message.c_str(),
             static_cast<unsigned long long>(img.error().offset));
    return 1;
  }
  for (const auto& w : img->warnings) VI_WARN("%s: %s", a.file.c_str(), w.c_str());
  if (a.cmd == "info") return cmd_info(a, *img);
  if (a.cmd == "disasm") return cmd_disasm(a, *img);
  if (a.cmd == "cfg") return cmd_cfg(a, *img);
  if (a.cmd == "scan") return cmd_scan(a, *img);
  if (a.cmd == "lift") return cmd_lift(a, *img);
  if (a.cmd == "patch-plan") return cmd_patch_plan(a, *img);
  return usage();
}
