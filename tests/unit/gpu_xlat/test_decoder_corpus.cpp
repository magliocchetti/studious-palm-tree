// test_decoder_corpus: the RDNA2 decoder against llvm-objdump-18 listings of the committed gfx1030 corpus.
//
// PRIMARY (structural): for every corpus kernel the whole .text section is decoded and each instruction's pc,
// size and raw dwords equal the address and encoding bytes of the corresponding listing line; the encoding the
// decoder picked accepts those bytes (identifier + OP field re-extracted from the listing words) and agrees with
// the encoding LLVM's mnemonic suffix implies (_e32 / _e64 / _sdwa / _dpp, via llvm_mnemonic_aliases.json).
// SECONDARY (text): the LLVM mnemonic mapped through the alias table equals ours, and the operand / modifier text
// equals ours after whitespace normalisation. Any difference fails.
#include <algorithm>
#include <cstdio>
#include <map>
#include <set>
#include <string>

#include "gpu_xlat_test_util.h"
#include "vi/gpu_xlat/code_object.h"
#include "vi/gpu_xlat/decoder.h"
#include "vi/gpu_xlat/isa.h"

using namespace vi::gpu_xlat;
using namespace vi::gpu_xlat::test;

namespace {

struct KernelCase {
  std::string name;
  std::vector<uint8_t> text;
  std::vector<ListingLine> listing;
  code_object::CodeObject co;
};

std::vector<KernelCase> load_corpus() {
  std::vector<KernelCase> out;
  const vi::json::Value manifest = corpus_manifest();
  const vi::json::Value* kernels = manifest.find("kernels");
  VI_REQUIRE(kernels != nullptr && kernels->as_array() != nullptr);
  for (const auto& k : *kernels->as_array()) {
    KernelCase c;
    c.name = *k.find("name")->as_string();
    const std::string obj = *k.find("object")->find("path")->as_string();
    const std::string lst = *k.find("disasm")->find("path")->as_string();
    const auto bytes = read_bytes(corpus_dir() / obj);
    auto co = code_object::parse(bytes);
    if (!co) std::fprintf(stderr, "    %s: %s at 0x%llx\n", c.name.c_str(), co.error().message.c_str(),
                          static_cast<unsigned long long>(co.error().offset));
    VI_REQUIRE(co.has_value());
    c.co = std::move(*co);
    c.text = c.co.text;
    c.listing = parse_listing(read_text(corpus_dir() / lst));
    out.push_back(std::move(c));
  }
  VI_REQUIRE(out.size() >= 12);  // b2_corpus guarantees at least 12 kernels
  return out;
}

}  // namespace

VI_TEST(decoder_corpus_structural) {
  require_tables();
  const isa::Tables& t = *isa::rdna2_tables();
  const Aliases aliases = load_aliases();
  size_t total = 0;
  for (const KernelCase& c : load_corpus()) {
    auto decoded = decode_stream(c.text, 0);
    if (!decoded) {
      std::fprintf(stderr, "    %s: decode error at pc 0x%llx: %s\n", c.name.c_str(),
                   static_cast<unsigned long long>(decoded.error().pc), decoded.error().message.c_str());
    }
    VI_REQUIRE(decoded.has_value());
    VI_CHECK_EQ(decoded->size(), c.listing.size());
    const size_t n = std::min(decoded->size(), c.listing.size());
    for (size_t i = 0; i < n; ++i) {
      const Instruction& in = (*decoded)[i];
      const ListingLine& l = c.listing[i];
      const bool same_place = in.pc == l.addr && in.size == l.words.size() * 4;
      if (!same_place) {
        std::fprintf(stderr, "    %s line %zu: listing 0x%llx (%zu dwords) vs decoded 0x%llx (%u bytes)\n",
                     c.name.c_str(), l.line_no, static_cast<unsigned long long>(l.addr), l.words.size(),
                     static_cast<unsigned long long>(in.pc), unsigned(in.size));
      }
      VI_REQUIRE(same_place);  // boundaries are the primary check: after a slip nothing else is comparable
      for (size_t w = 0; w < l.words.size(); ++w) VI_CHECK_EQ(in.words[w], l.words[w]);

      // The chosen encoding accepts the listing's bytes: identifier match + opcode re-extracted from them.
      const isa::Encoding& e = t.encodings[in.encoding];
      const auto ids = t.identifiers.subspan(e.first_identifier, e.nidentifiers);
      VI_CHECK(std::binary_search(ids.begin(), ids.end(), l.words[0] & e.match_mask));
      if (const isa::Field* opf = isa::find_field(t, e, isa::FieldId::OP); opf != nullptr) {
        VI_CHECK_EQ(isa::extract(*opf, std::span<const uint32_t>(l.words)), uint64_t{in.opcode});
      }
      VI_CHECK_EQ(e.bits, static_cast<uint8_t>(l.words.size() * 32));

      // The encoding agrees with the one LLVM's suffix names.
      const MappedMnemonic m = map_mnemonic(aliases, l.mnemonic);
      if (m.rule != nullptr) {
        const bool fam_ok = m.rule->families.empty() || contains(m.rule->families, isa::family_name(in.family));
        const bool var_ok = m.rule->variants.empty() || contains(m.rule->variants, variant_name(in.variant));
        if (!fam_ok || !var_ok) {
          std::fprintf(stderr, "    %s line %zu: '%s' decoded as %s/%s (%s)\n", c.name.c_str(), l.line_no,
                       l.mnemonic.c_str(), isa::family_name(in.family), variant_name(in.variant), e.name);
        }
        VI_CHECK(fam_ok && var_ok);
      } else {
        // LLVM always suffixes SDWA and DPP forms.
        VI_CHECK(in.variant != isa::Variant::Sdwa && in.variant != isa::Variant::Dpp8 &&
                 in.variant != isa::Variant::Dpp16);
      }
      ++total;
    }
    // The kernel's own code (STT_FUNC symbol) ends with s_endpgm, the XML's program terminator.
    VI_REQUIRE(c.co.kernels.size() == 1);
    const auto& k = c.co.kernels[0];
    auto body = decode_stream(k.code, k.code_vaddr);
    VI_REQUIRE(body.has_value() && !body->empty());
    VI_CHECK((body->back().flags & isa::inst_flag::ProgramTerminator) != 0);
    VI_CHECK_EQ(lower(body->back().name), std::string("s_endpgm"));
  }
  std::printf("    structural: %zu instructions in the corpus\n", total);
  VI_CHECK(total > 0);
}

VI_TEST(decoder_corpus_text) {
  require_tables();
  const Aliases aliases = load_aliases();
  std::set<std::string> used_names;
  std::map<std::string, size_t> mnemonics;
  size_t total = 0, mismatches = 0;
  for (const KernelCase& c : load_corpus()) {
    auto decoded = decode_stream(c.text, 0);
    VI_REQUIRE(decoded.has_value());
    VI_REQUIRE(decoded->size() == c.listing.size());
    for (size_t i = 0; i < decoded->size(); ++i) {
      const ListingLine& l = c.listing[i];
      const MappedMnemonic m = map_mnemonic(aliases, l.mnemonic);
      if (m.alias != nullptr) used_names.insert(m.alias->llvm);
      const std::string llvm_text = m.amd + l.text.substr(l.mnemonic.size());
      const std::string ours = normalize(format((*decoded)[i]));
      ++mnemonics[l.mnemonic];
      ++total;
      if (ours != llvm_text) {
        ++mismatches;
        std::fprintf(stderr, "    %s line %zu:\n      llvm: %s\n      ours: %s\n", c.name.c_str(), l.line_no,
                     llvm_text.c_str(), ours.c_str());
      }
    }
  }
  VI_CHECK_EQ(mismatches, size_t{0});
  std::printf("    text: %zu instructions, %zu distinct LLVM mnemonics, %zu mismatches\n", total, mnemonics.size(),
              mismatches);
  for (const auto& n : aliases.names) {
    if (!used_names.count(n.llvm)) std::fprintf(stderr, "    alias '%s' is not used by the corpus\n", n.llvm.c_str());
    VI_CHECK(used_names.count(n.llvm) == 1);
  }
}

VI_TEST(decoder_corpus_aliases_reviewed) {
  const Aliases a = load_aliases();
  VI_CHECK(!a.suffixes.empty());
  for (const auto& r : a.suffixes) {
    VI_CHECK(!r.suffix.empty() && r.suffix[0] == '_');
    VI_CHECK(r.reason.size() >= 20);  // every entry is reviewed and says why
  }
  for (const auto& n : a.names) {
    VI_CHECK(!n.llvm.empty() && !n.amd.empty() && n.llvm != n.amd);
    VI_CHECK(n.reason.size() >= 20);
  }
}

// SMEM OFFSET is "a 21-bit SIGNED BYTE offset" (AMD XML, ENC_SMEM OFFSET <Description>). The corpus only has
// positive offsets (e.g. k06 "s_load_dwordx2 s[0:1], s[4:5], 0x18" = F4040002 FA000018), so the negative case is
// built from the same layout: OFFSET = 0x1FFFFC (-4), SOFFSET = 0x7D (NULL).
VI_TEST(decoder_smem_offset_is_signed) {
  require_tables();
  const uint8_t pos[] = {0x02, 0x00, 0x04, 0xF4, 0x18, 0x00, 0x00, 0xFA};  // corpus k06 line 6
  auto p = decode_one(pos);
  VI_REQUIRE(p.has_value());
  VI_CHECK_EQ(format(*p), std::string("s_load_dwordx2 s[0:1], s[4:5], 0x18"));
  const uint8_t neg[] = {0x00, 0x00, 0x00, 0xF4, 0xFC, 0xFF, 0x1F, 0xFA};  // s_load_dword s0, s[0:1], -4
  auto n = decode_one(neg);
  VI_REQUIRE(n.has_value());
  VI_CHECK_EQ(lower(n->name), std::string("s_load_dword"));
  VI_CHECK_EQ(format(*n), std::string("s_load_dword s0, s[0:1], -0x4"));  // not 0x1ffffc
}

// Branch labels resolve to instruction boundaries inside the kernel (s_cbranch_* / s_branch targets).
VI_TEST(decoder_corpus_branch_targets) {
  require_tables();
  size_t branches = 0;
  for (const KernelCase& c : load_corpus()) {
    auto decoded = decode_stream(c.text, 0);
    VI_REQUIRE(decoded.has_value());
    std::set<uint64_t> starts;
    for (const auto& in : *decoded) starts.insert(in.pc);
    for (const auto& in : *decoded) {
      for (size_t i = 0; i < in.nops; ++i) {
        if (in.ops[i].kind != OperandKind::Label) continue;
        VI_CHECK((in.flags & isa::inst_flag::Branch) != 0);
        VI_CHECK(starts.count(branch_target(in, in.ops[i])) == 1);
        ++branches;
      }
    }
  }
  VI_CHECK(branches > 0);
}
