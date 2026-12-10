// test_decoder_oracle: AMD's own decoder (GPUOpen-Tools/isa_spec_manager IsaDecoder, MIT, test-only static
// library built from the PROMOTED third_party tree, tests/unit/gpu_xlat/isa_oracle) must name every instruction of
// every corpus .text stream exactly as vi_gpu_xlat does. A second case sweeps every (encoding, opcode, condition)
// row of our generated tables with a synthesized instruction and compares the names the same way.
// Exits 77 only when the promoted isa_spec_manager tree is absent (VI_HAVE_ISA_ORACLE=0).
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "gpu_xlat_test_util.h"
#include "vi/core/sha256.h"
#include "vi/gpu_xlat/code_object.h"
#include "vi/gpu_xlat/decoder.h"
#include "vi/gpu_xlat/isa.h"

#if VI_HAVE_ISA_ORACLE
#include "amdisa/isa_decoder.h"
#endif

using namespace vi::gpu_xlat;
using namespace vi::gpu_xlat::test;

#if VI_HAVE_ISA_ORACLE
namespace {

// The oracle reads the very XML our tables were generated from (same file name, same pinned sha256).
amdisa::IsaDecoder& oracle() {
  static amdisa::IsaDecoder dec;
  static bool ready = false;
  if (!ready) {
    const isa::Tables* t = isa::rdna2_tables();
    VI_REQUIRE(t != nullptr);
    const std::filesystem::path xml = std::filesystem::path(VI_AMD_ISA_XML_DIR) / t->source_file;
    auto digest = vi::sha256_file(xml);
    VI_REQUIRE(digest.has_value());
    VI_CHECK_EQ(*digest, std::string(t->source_sha256));
    std::string err;
    const bool ok = dec.Initialize(xml.string(), err);
    if (!ok) std::fprintf(stderr, "    IsaDecoder::Initialize failed: %s\n", err.c_str());
    VI_REQUIRE(ok);
    VI_REQUIRE(dec.GetArchitecture() == amdisa::GpuArchitecture::kRdna2);
    ready = true;
  }
  return dec;
}

// Writes `value` into a field's bit layout (inverse of isa::extract; padding bits are dropped).
void put_field(const isa::Field& f, uint64_t value, std::vector<uint32_t>& words) {
  uint64_t raw = value >> f.pad_bits;
  for (unsigned r = 0; r < f.nranges; ++r) {
    for (unsigned i = 0; i < f.ranges[r].count; ++i) {
      const unsigned bit = f.ranges[r].offset + i;
      uint32_t& w = words[bit / 32];
      w = (w & ~(1u << (bit % 32))) | (static_cast<uint32_t>((raw >> i) & 1u) << (bit % 32));
    }
    raw >>= f.ranges[r].count;
  }
}

std::vector<uint32_t> dwords(const std::vector<uint8_t>& bytes) {
  std::vector<uint32_t> w(bytes.size() / 4);
  for (size_t i = 0; i < w.size(); ++i) {
    w[i] = static_cast<uint32_t>(bytes[i * 4]) | static_cast<uint32_t>(bytes[i * 4 + 1]) << 8 |
           static_cast<uint32_t>(bytes[i * 4 + 2]) << 16 | static_cast<uint32_t>(bytes[i * 4 + 3]) << 24;
  }
  return w;
}

}  // namespace
#endif

VI_TEST(decoder_oracle_corpus_streams) {
#if !VI_HAVE_ISA_ORACLE
  VI_SKIP("isa_spec_manager is not promoted: third_party/GPUOpen-Tools__isa_spec_manager is absent");
#else
  require_tables();
  amdisa::IsaDecoder& dec = oracle();
  const vi::json::Value manifest = corpus_manifest();
  size_t total = 0;
  for (const auto& k : *manifest.find("kernels")->as_array()) {
    const std::string name = *k.find("name")->as_string();
    const auto bytes = read_bytes(corpus_dir() / *k.find("object")->find("path")->as_string());
    auto co = code_object::parse(bytes);
    VI_REQUIRE(co.has_value());
    auto ours = decode_stream(co->text, 0);
    VI_REQUIRE(ours.has_value());
    std::vector<amdisa::InstructionInfoBundle> theirs;
    std::string err;
    const bool ok = dec.DecodeInstructionStream(dwords(co->text), theirs, err);
    if (!ok) std::fprintf(stderr, "    %s: IsaDecoder failed: %s\n", name.c_str(), err.c_str());
    VI_REQUIRE(ok);
    VI_CHECK_EQ(theirs.size(), ours->size());
    const size_t n = std::min(theirs.size(), ours->size());
    for (size_t i = 0; i < n; ++i) {
      VI_REQUIRE(!theirs[i].bundle.empty());
      const std::string a = lower(theirs[i].bundle[0].instruction_name);
      const std::string b = lower((*ours)[i].name);
      if (a != b) {
        std::fprintf(stderr, "    %s pc 0x%llx: IsaDecoder '%s' vs ours '%s'\n", name.c_str(),
                     static_cast<unsigned long long>((*ours)[i].pc), a.c_str(), b.c_str());
      }
      VI_CHECK_EQ(a, b);
      ++total;
    }
  }
  std::printf("    oracle agreed on %zu corpus instructions\n", total);
  VI_CHECK(total > 0);
#endif
}

// Every row of our tables, synthesized as identifier + opcode + operand bits that satisfy its condition, must be
// named identically by the oracle. Rows the oracle cannot represent from its 64-bit DecodeInstruction input are
// not compared: wider encodings go through DecodeInstructionStream instead.
VI_TEST(decoder_oracle_table_sweep) {
#if !VI_HAVE_ISA_ORACLE
  VI_SKIP("isa_spec_manager is not promoted: third_party/GPUOpen-Tools__isa_spec_manager is absent");
#else
  require_tables();
  amdisa::IsaDecoder& dec = oracle();
  const isa::Tables& t = *isa::rdna2_tables();
  size_t compared = 0, ours_failed = 0, theirs_failed = 0, mismatched = 0, unrealizable = 0, beyond_dword0 = 0;
  std::map<std::string, size_t> mismatch_by_encoding;
  for (size_t ei = 0; ei < t.encodings.size(); ++ei) {
    const isa::Encoding& e = t.encodings[ei];
    const isa::Field* opf = isa::find_field(t, e, isa::FieldId::OP);
    for (size_t r = 0; r < e.ninst_encodings; ++r) {
      const isa::InstEncoding& ie = t.inst_encodings[e.first_inst_encoding + r];
      // ENCODING (and FLAT SEG) bits are shared by all identifiers of the encoding; then place the opcode.
      std::vector<uint32_t> words(e.bits / 32, 0);
      words[0] = t.identifiers[e.first_identifier];
      if (opf != nullptr) put_field(*opf, ie.opcode, words);
      // Every encoded operand gets the first value its type defines (e.g. VDST of VOP3 v_cmpx must be EXEC).
      for (size_t k = 0; k < ie.noperands; ++k) {
        const isa::OperandSpec& s = t.operands[ie.first_operand + k];
        if (s.field == isa::FieldId::None || s.field == isa::FieldId::LITERAL ||
            (s.flags & isa::operand_flag::Encoded) == 0) {
          continue;
        }
        const isa::OperandTypeInfo& ti = t.operand_types[static_cast<size_t>(s.type)];
        const uint32_t v = ti.nruns != 0 ? t.predefined[ti.first_run].value : 0u;
        if (const isa::Field* f = isa::find_field(t, e, s.field); f != nullptr) put_field(*f, v, words);
      }
      // Satisfy the condition: Eq / In clauses take their first value; the zero / first-defined values above
      // already satisfy every Ne / NotIn clause of the RDNA2 XML ('default' excludes 233, 234, 249, 250, 255).
      if (ie.condition != isa::kConditionAlways) {
        const isa::Condition& c = t.conditions[ie.condition];
        for (size_t q = 0; q < c.nclauses; ++q) {
          const isa::CondClause& cl = t.clauses[c.first_clause + q];
          const isa::Field* f = isa::find_field(t, e, cl.field);
          VI_REQUIRE(f != nullptr);
          if (cl.op == isa::CondOp::Eq || cl.op == isa::CondOp::In) put_field(*f, cl.values[0], words);
        }
        VI_REQUIRE(isa::condition_holds(t, e, ie.condition, words));
      }
      // Rows whose condition forces a value (255 = literal) into a field that one of the row's own operands types
      // as something that cannot hold it are unrealizable XML artifacts (e.g. VOP3_INST_LITERAL V_INTERP_P1_F32:
      // has_lit_0 needs SRC0 == 255 but SRC0 is its OPR_ATTR operand). Our decoder must reject them.
      bool realizable = true;
      if (ie.condition != isa::kConditionAlways) {
        const isa::Condition& c = t.conditions[ie.condition];
        for (size_t q = 0; q < c.nclauses && realizable; ++q) {
          const isa::CondClause& cl = t.clauses[c.first_clause + q];
          if (cl.op != isa::CondOp::Eq && cl.op != isa::CondOp::In) continue;
          for (size_t k = 0; k < ie.noperands && realizable; ++k) {
            const isa::OperandSpec& s = t.operands[ie.first_operand + k];
            if (s.field != cl.field || (s.flags & isa::operand_flag::Encoded) == 0) continue;
            const isa::OperandTypeInfo& ti = t.operand_types[static_cast<size_t>(s.type)];
            if (ti.nruns == 0) continue;
            const isa::PredefRun* pv = isa::find_value(t, s.type, cl.values[0]);
            realizable = pv != nullptr && pv->kind != isa::ValueKind::LiteralMarker;
          }
        }
      }
      if (!realizable) {
        std::vector<uint8_t> b(words.size() * 4);
        for (size_t i = 0; i < words.size(); ++i) {
          for (int q = 0; q < 4; ++q) b[i * 4 + q] = static_cast<uint8_t>(words[i] >> (8 * q));
        }
        auto rej = decode_one(b);
        if (rej.has_value() && rej->op_id == ie.instruction) {
          std::fprintf(stderr, "    unrealizable row decoded: %s/%s opcode %u -> %s\n", e.name,
                       t.instructions[ie.instruction].name, unsigned(ie.opcode), format(*rej).c_str());
        }
        VI_CHECK(!rej.has_value() || rej->op_id != ie.instruction);
        ++unrealizable;
        continue;
      }
      std::vector<uint8_t> bytes(words.size() * 4);
      for (size_t i = 0; i < words.size(); ++i) {
        for (int b = 0; b < 4; ++b) bytes[i * 4 + b] = static_cast<uint8_t>(words[i] >> (8 * b));
      }
      auto ours = decode_one(bytes);
      if (!ours || ours->op_id != ie.instruction) {
        ++ours_failed;
        std::fprintf(stderr, "    ours: %s/%s opcode %u: %s\n", e.name, t.instructions[ie.instruction].name,
                     unsigned(ie.opcode), ours ? ours->name : ours.error().message.c_str());
        continue;
      }
      // IsaDecoder looks instructions up by the FIRST dword only (isa_decoder_v1_1_1.cpp:1272,
      // "masked_machine_code = first_dword & (encoding.mask | opcode_mask | encoding.seg_mask)"), so opcode bits that
      // live in a later dword are invisible to it: MTBUF OP[3] is bit 53, and the RDNA2 ISA guide's MTBUF opcode
      // table (docs/vendor/amd_rdna2_isa.pdf §13) lists 8 = TBUFFER_LOAD_FORMAT_D16_X etc. - the XML rows we decode.
      // Those rows are checked against our own tables above (op_id round trip), not against the oracle.
      if (opf != nullptr && opf->nranges == 2 && opf->ranges[1].offset >= 32 && (ie.opcode >> opf->ranges[0].count) != 0) {
        ++beyond_dword0;
        continue;
      }
      std::vector<amdisa::InstructionInfoBundle> theirs;
      std::string err;
      if (!dec.DecodeInstructionStream(words, theirs, err) || theirs.empty() || theirs[0].bundle.empty()) {
        ++theirs_failed;
        ++mismatch_by_encoding[std::string(e.name) + " (oracle failed)"];
        continue;
      }
      ++compared;
      const std::string a = lower(theirs[0].bundle[0].instruction_name);
      const std::string b = lower(ours->name);
      if (a != b) {
        ++mismatched;
        ++mismatch_by_encoding[e.name];
        if (mismatch_by_encoding[e.name] <= 3) {
          std::fprintf(stderr, "    %s opcode %u: IsaDecoder '%s' vs ours '%s'\n", e.name, unsigned(ie.opcode),
                       a.c_str(), b.c_str());
        }
      }
    }
  }
  std::printf("    table sweep: %zu rows compared, %zu mismatched, %zu oracle failures, %zu ours failed; not compared:"
              " %zu unrealizable XML rows (rejected by us), %zu with opcode bits beyond dword 0\n",
              compared, mismatched, theirs_failed, ours_failed, unrealizable, beyond_dword0);
  for (const auto& [enc, n] : mismatch_by_encoding) std::printf("      %s: %zu\n", enc.c_str(), n);
  VI_CHECK_EQ(ours_failed, size_t{0});
  VI_CHECK_EQ(mismatched, size_t{0});
  VI_CHECK_EQ(theirs_failed, size_t{0});
  VI_CHECK_EQ(compared + unrealizable + beyond_dword0, t.inst_encodings.size());
  VI_CHECK(compared > t.inst_encodings.size() * 9 / 10);
#endif
}
