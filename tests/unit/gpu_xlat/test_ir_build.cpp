// test_ir_build: every gfx1030 corpus kernel translates to verified SSA IR (before and after optimize()), and its
// blocks and successors equal the CFG derived independently from the llvm-objdump-18 listing (branch targets from
// the "<kernel+0x..>" annotations, s_endpgm ends a path). The semantics table holds EXACTLY the corpus opcode set,
// every entry cites the ISA guide, and the launch facts match the descriptors. The passes are checked on hand-built
// IR (readfirstlane removal on uniform values only, constant folding, DCE).
#include <cstdio>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "gpu_xlat_test_util.h"
#include "vi/gpu_xlat/code_object.h"
#include "vi/gpu_xlat/ir.h"
#include "vi/gpu_xlat/semantics.h"

using namespace vi::gpu_xlat;
using namespace vi::gpu_xlat::test;

namespace {

struct CorpusKernel {
  std::string name;
  code_object::CodeObject co;
  std::string listing;
};

std::vector<CorpusKernel> load() {
  std::vector<CorpusKernel> out;
  const vi::json::Value manifest = corpus_manifest();
  for (const auto& mk : *manifest.find("kernels")->as_array()) {
    CorpusKernel c;
    c.name = *mk.find("name")->as_string();
    auto co = code_object::parse(read_bytes(corpus_dir() / *mk.find("object")->find("path")->as_string()));
    VI_REQUIRE(co.has_value() && co->kernels.size() == 1);
    c.co = std::move(*co);
    c.listing = read_text(corpus_dir() / *mk.find("disasm")->find("path")->as_string());
    out.push_back(std::move(c));
  }
  VI_REQUIRE(out.size() >= 12);
  return out;
}

struct ListingBlock {
  std::set<uint64_t> succs;
};

// Blocks reachable from the entry, keyed by start address, from the listing alone.
std::map<uint64_t, ListingBlock> listing_cfg(const std::string& listing, uint64_t code_size) {
  struct Line {
    uint64_t addr, size;
    std::string mnemonic;
    std::optional<uint64_t> target;
  };
  std::vector<Line> lines;
  std::vector<std::string> raw;
  for (size_t pos = 0; pos <= listing.size();) {
    const size_t nl = listing.find('\n', pos);
    raw.push_back(listing.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos));
    pos = nl == std::string::npos ? listing.size() + 1 : nl + 1;
  }
  for (const ListingLine& l : parse_listing(listing)) {
    if (l.addr >= code_size) continue;  // s_code_end padding after the kernel
    Line x{l.addr, l.words.size() * 4, l.mnemonic, std::nullopt};
    const std::string& r = raw[l.line_no - 1];
    if (const size_t lt = r.find('<'); lt != std::string::npos) {
      const size_t plus = r.find("+0x", lt);
      VI_REQUIRE(plus != std::string::npos);
      x.target = std::stoull(r.substr(plus + 3), nullptr, 16);
    }
    lines.push_back(std::move(x));
  }
  auto is_branch = [](const Line& l) { return l.mnemonic == "s_branch" || l.mnemonic.rfind("s_cbranch_", 0) == 0; };
  std::set<uint64_t> leaders{0};
  for (size_t i = 0; i < lines.size(); ++i) {
    if (is_branch(lines[i])) {
      VI_REQUIRE(lines[i].target.has_value());
      leaders.insert(*lines[i].target);
    }
    if ((is_branch(lines[i]) || lines[i].mnemonic == "s_endpgm") && i + 1 < lines.size()) {
      leaders.insert(lines[i + 1].addr);
    }
  }
  std::map<uint64_t, ListingBlock> all;
  for (size_t i = 0; i < lines.size(); ++i) {
    const bool last = i + 1 == lines.size() || leaders.contains(lines[i + 1].addr);
    if (!last) continue;
    uint64_t start = lines[i].addr;
    for (size_t j = i; j > 0 && !leaders.contains(lines[j].addr); --j) start = lines[j - 1].addr;
    ListingBlock& b = all[start];
    const Line& l = lines[i];
    if (l.mnemonic == "s_endpgm") continue;
    if (is_branch(l)) b.succs.insert(*l.target);
    if (!is_branch(l) || l.mnemonic != "s_branch") {
      VI_REQUIRE(i + 1 < lines.size());
      b.succs.insert(lines[i + 1].addr);
    }
  }
  std::map<uint64_t, ListingBlock> reachable;
  std::vector<uint64_t> work{0};
  while (!work.empty()) {
    const uint64_t a = work.back();
    work.pop_back();
    if (reachable.contains(a)) continue;
    VI_REQUIRE(all.contains(a));
    reachable[a] = all[a];
    for (uint64_t s : all[a].succs) work.push_back(s);
  }
  return reachable;
}

}  // namespace

VI_TEST(ir_build_corpus_cfg_matches_listing) {
  require_tables();
  size_t blocks = 0;
  for (const CorpusKernel& c : load()) {
    const code_object::Kernel& k = c.co.kernels[0];
    for (bool opt : {false, true}) {
      auto ir = ir::translate(c.co, k, {.optimize = opt});
      if (!ir) std::fprintf(stderr, "    %s: %s at 0x%llx\n", c.name.c_str(), ir.error().message.c_str(),
                            static_cast<unsigned long long>(ir.error().pc));
      VI_REQUIRE(ir.has_value());
      const auto v = ir::verify(*ir);
      if (!v) std::fprintf(stderr, "    %s: verify: %s\n", c.name.c_str(), v.error().c_str());
      VI_CHECK(v.has_value());

      const auto expected = listing_cfg(c.listing, k.code_size);
      VI_CHECK_EQ(ir->blocks.size(), expected.size());
      for (const ir::Block& b : ir->blocks) {
        const auto it = expected.find(b.pc);
        if (it == expected.end()) {
          std::fprintf(stderr, "    %s: IR block at 0x%llx is not a listing block\n", c.name.c_str(),
                       static_cast<unsigned long long>(b.pc));
          VI_CHECK(false);
          continue;
        }
        std::set<uint64_t> succs;
        for (uint32_t s : b.succs) succs.insert(ir->blocks[s].pc);
        if (succs != it->second.succs) {
          std::fprintf(stderr, "    %s: successors of block 0x%llx differ from the listing\n", c.name.c_str(),
                       static_cast<unsigned long long>(b.pc));
        }
        VI_CHECK(succs == it->second.succs);
        // Terminator shape mirrors the successor count; every instruction keeps a pc inside the kernel.
        const ir::Op term = ir->insts[b.body.back()].op;
        VI_CHECK(b.succs.size() == (term == ir::Op::End ? 0u : term == ir::Op::Br ? 1u : 2u));
        for (ir::ValueId id : b.body) VI_CHECK(ir->insts[id].pc < k.code_size);
      }
      if (opt) blocks += ir->blocks.size();
      // Deterministic: a second translation prints the same IR.
      auto again = ir::translate(c.co, k, {.optimize = opt});
      VI_REQUIRE(again.has_value());
      VI_CHECK(ir::print(*again) == ir::print(*ir));
    }
  }
  std::printf("    %zu blocks across the corpus match the listings\n", blocks);
}

VI_TEST(ir_build_semantics_cover_exactly_the_corpus_opcodes) {
  require_tables();
  std::set<std::string> corpus;
  for (const CorpusKernel& c : load()) {
    auto d = decode_stream(c.co.kernels[0].code, c.co.kernels[0].code_vaddr);
    VI_REQUIRE(d.has_value());
    for (const Instruction& in : *d) corpus.insert(in.name);
  }
  std::set<std::string> table;
  for (const ir::Semantics& s : ir::semantics_table()) {
    VI_CHECK(table.insert(s.name).second);  // no duplicate entries
    const std::string cite = s.citation;
    VI_CHECK(cite.find("\xC2\xA7") != std::string::npos && cite.find("p.") != std::string::npos);
    VI_CHECK(ir::find_semantics(s.name) == &s);
  }
  for (const std::string& n : corpus) {
    if (!table.contains(n)) std::fprintf(stderr, "    corpus opcode without semantics: %s\n", n.c_str());
  }
  for (const std::string& n : table) {
    if (!corpus.contains(n)) std::fprintf(stderr, "    semantics for an opcode outside the corpus: %s\n", n.c_str());
  }
  VI_CHECK(corpus == table);
  std::printf("    %zu opcodes: corpus set == semantics table\n", corpus.size());
}

VI_TEST(ir_build_launch_facts) {
  require_tables();  // in every case: without the AMD XML the whole executable skips (exit 77) instead of passing
  for (const CorpusKernel& c : load()) {
    auto info = ir::kernel_info(c.co, c.co.kernels[0]);
    VI_REQUIRE(info.has_value());
    const bool two_d = c.name == "k13_multi_dim";
    // AMDGPUUsage initial state as decoded from COMPUTE_PGM_RSRC2 and the descriptor (docs/PHASE1_DESIGN.md wave-0
    // notes: 0x409 properties, wave32, IEEE, denormals kept): s[0:3] private segment buffer, s[4:5] kernarg pointer,
    // then the work-group ids.
    VI_CHECK_EQ(info->user_sgpr_count, 6u);
    VI_CHECK(info->private_segment_buffer && info->kernarg_segment_ptr);
    VI_CHECK(info->workgroup_id[0] && info->workgroup_id[1] == two_d && !info->workgroup_id[2]);
    VI_CHECK_EQ(info->workitem_id_dims, two_d ? 2u : 1u);
    VI_CHECK_EQ(info->denorm_mode_32, uint8_t{3});
    VI_CHECK(info->ieee_mode);
    VI_CHECK_EQ(info->wave_size, 32u);
    VI_CHECK_EQ(info->max_flat_workgroup_size, 256u);
    VI_CHECK_EQ(info->kernarg_size, c.co.kernels[0].kd.kernarg_size);
  }
}

namespace {

// Hand-built single-block IR.
struct Builder {
  ir::Kernel k;
  Builder() {
    k.blocks.resize(1);
    k.info.name = "synthetic";
  }
  ir::ValueId add(ir::Op op, ir::Type t, std::vector<ir::ValueId> args, uint64_t imm = 0, uint32_t aux = 0) {
    ir::Inst in;
    in.op = op;
    in.type = t;
    in.args = std::move(args);
    in.imm = imm;
    in.aux = aux;
    k.insts.push_back(std::move(in));
    const auto id = static_cast<ir::ValueId>(k.insts.size() - 1);
    k.blocks[0].body.push_back(id);
    return id;
  }
};

bool live(const ir::Kernel& k, ir::ValueId id) {
  for (const auto& b : k.blocks) {
    for (ir::ValueId x : b.body) {
      if (x == id) return true;
    }
  }
  return false;
}

}  // namespace

VI_TEST(ir_build_passes_on_handmade_ir) {
  require_tables();
  using ir::Op;
  using ir::Type;
  Builder b;
  const auto exec = b.add(Op::Input, Type::LaneMask32, {}, 0, static_cast<uint32_t>(ir::InputKind::LaunchExec));
  const auto group = b.add(Op::Input, Type::I32, {}, 0, static_cast<uint32_t>(ir::InputKind::WorkgroupId));
  const auto item = b.add(Op::Input, Type::I32, {}, 0, static_cast<uint32_t>(ir::InputKind::WorkitemId));
  const auto rfl_uniform = b.add(Op::ReadFirstLane, Type::I32, {group, exec});
  const auto rfl_divergent = b.add(Op::ReadFirstLane, Type::I32, {item, exec});
  const auto two = b.add(Op::Const, Type::I32, {}, 2);
  const auto three = b.add(Op::Const, Type::I32, {}, 3);
  const auto five = b.add(Op::Add, Type::I32, {two, three});
  const auto unused = b.add(Op::Mul, Type::I32, {item, item});
  const auto sum = b.add(Op::Add, Type::I32, {rfl_uniform, rfl_divergent});
  const auto addr = b.add(Op::Pack64, Type::I64, {sum, five});
  b.add(Op::StoreGlobal, Type::None, {addr, sum, exec}, 0, 4);
  b.add(Op::End, Type::None, {});
  ir::Kernel& k = b.k;
  VI_REQUIRE(ir::verify(k).has_value());
  ir::optimize(k);
  const auto v = ir::verify(k);
  if (!v) std::fprintf(stderr, "    %s\n", v.error().c_str());
  VI_REQUIRE(v.has_value());
  VI_CHECK(!live(k, rfl_uniform));  // uniform operand: the readfirstlane is gone
  VI_CHECK(live(k, rfl_divergent));
  VI_CHECK(!live(k, unused));
  VI_CHECK(k.insts[five].op == Op::Const && k.insts[five].imm == 5);
  VI_CHECK(k.insts[sum].args[0] == group);
  VI_CHECK(k.insts[rfl_divergent].uniformity == ir::Uniformity::Uniform);
  VI_CHECK(k.insts[item].uniformity == ir::Uniformity::Divergent);
  VI_CHECK(k.insts[sum].uniformity == ir::Uniformity::Uniform);
}

VI_TEST(ir_build_verify_rejects_malformed_ir) {
  require_tables();
  using ir::Op;
  using ir::Type;
  // An operand id outside the arena is reported, not read.
  Builder b;
  const auto one = b.add(Op::Const, Type::I32, {}, 1);
  b.add(Op::Add, Type::I32, {one, 999});
  b.add(Op::End, Type::None, {});
  const auto bad = ir::verify(b.k);
  VI_CHECK(!bad.has_value() && bad.error().find("not a live value") != std::string::npos);

  // A phi whose operand type differs from its own (bb0 -> bb1, phi:i32 of an i1).
  Builder p;
  const auto flag = p.add(Op::Const, Type::I1, {}, 1);
  p.add(Op::Br, Type::None, {});
  p.k.blocks.resize(2);
  p.k.blocks[0].succs = {1};
  p.k.blocks[1].preds = {0};
  ir::Inst phi;
  phi.op = Op::Phi;
  phi.type = Type::I32;
  phi.block = 1;
  phi.args = {flag};
  p.k.insts.push_back(phi);
  p.k.blocks[1].phis.push_back(static_cast<ir::ValueId>(p.k.insts.size() - 1));
  ir::Inst end;
  end.op = Op::End;
  end.block = 1;
  p.k.insts.push_back(end);
  p.k.blocks[1].body.push_back(static_cast<ir::ValueId>(p.k.insts.size() - 1));
  const auto mistyped = ir::verify(p.k);
  VI_CHECK(!mistyped.has_value() && mistyped.error().find("phi operand type") != std::string::npos);
  p.k.insts[flag].type = Type::I32;  // control: the well-typed phi verifies
  const auto fixed = ir::verify(p.k);
  if (!fixed) std::fprintf(stderr, "    %s\n", fixed.error().c_str());
  VI_CHECK(fixed.has_value());
}
