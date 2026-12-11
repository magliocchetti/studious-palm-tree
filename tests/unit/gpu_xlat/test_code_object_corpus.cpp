// test_code_object_corpus: the code-object reader on the committed gfx1030 corpus. Kernel descriptor and
// NT_AMDGPU_METADATA must match what llvm-readobj-18 printed (out/<k>.notes.txt: section table, symbols and the
// metadata YAML) and what b2_corpus recorded in manifest.json (descriptor fields, metadata, explicit arguments).
#include <cstdio>
#include <map>
#include <string>

#include "gpu_xlat_test_util.h"
#include "vi/gpu_xlat/code_object.h"
#include "vi/gpu_xlat/msgpack.h"

using namespace vi::gpu_xlat;
using namespace vi::gpu_xlat::test;

namespace {

// "key: value" lines of the llvm-readobj metadata YAML that appear once per kernel (the corpus has one kernel
// per object), plus the .text section size from the section table.
struct ReadobjFacts {
  std::map<std::string, uint64_t> meta;
  uint64_t text_size = 0;
  bool have_text = false;
};

ReadobjFacts readobj_facts(const std::string& notes) {
  ReadobjFacts f;
  const char* keys[] = {".kernarg_segment_size", ".kernarg_segment_align", ".group_segment_fixed_size",
                        ".private_segment_fixed_size", ".wavefront_size", ".sgpr_count", ".vgpr_count",
                        ".max_flat_workgroup_size"};
  bool in_text = false;
  size_t pos = 0;
  while (pos < notes.size()) {
    size_t nl = notes.find('\n', pos);
    if (nl == std::string::npos) nl = notes.size();
    const std::string line = trim(notes.substr(pos, nl - pos));
    pos = nl + 1;
    if (line.rfind("Name: .text (", 0) == 0) in_text = true;
    if (in_text && line.rfind("Size: ", 0) == 0) {
      f.text_size = std::stoull(line.substr(6));
      f.have_text = true;
      in_text = false;
    }
    for (const char* k : keys) {
      const std::string prefix = std::string(k) + ":";
      if (line.rfind(prefix, 0) == 0) f.meta[k] = std::stoull(trim(line.substr(prefix.size())));
    }
  }
  return f;
}

uint64_t u(const vi::json::Value* v) { return v != nullptr ? v->as_uint64().value_or(~uint64_t{0}) : ~uint64_t{0}; }

}  // namespace

VI_TEST(code_object_corpus_descriptor_and_metadata) {
  const vi::json::Value manifest = corpus_manifest();
  size_t kernels = 0;
  for (const auto& mk : *manifest.find("kernels")->as_array()) {
    const std::string name = *mk.find("name")->as_string();
    const auto bytes = read_bytes(corpus_dir() / *mk.find("object")->find("path")->as_string());
    auto co = code_object::parse(bytes);
    if (!co) std::fprintf(stderr, "    %s: %s\n", name.c_str(), co.error().message.c_str());
    VI_REQUIRE(co.has_value());
    VI_CHECK_EQ(uint64_t{co->e_type}, u(mk.find("e_type_value")));
    VI_CHECK_EQ(uint64_t{co->os_abi}, u(manifest.find("target")->find("ei_osabi")));
    VI_CHECK_EQ(uint64_t{co->abi_version}, u(manifest.find("target")->find("ei_abiversion")));
    VI_CHECK_EQ(uint64_t{co->e_flags & 0xFFu}, u(manifest.find("target")->find("e_flags_mach")));
    VI_REQUIRE(co->kernels.size() == 1);
    const code_object::Kernel& k = co->kernels[0];
    VI_CHECK_EQ(k.name, name);
    VI_CHECK_EQ(k.kd_symbol, *mk.find("kd_symbol")->as_string());

    // Descriptor vs manifest (b2_corpus) and vs the documented corpus invariants (docs/PHASE1_DESIGN.md, wave-0
    // integration notes).
    const vi::json::Value* kd = mk.find("kernel_descriptor");
    VI_CHECK_EQ(uint64_t{k.kd.kernel_code_properties}, u(kd->find("kernel_code_properties")));
    VI_CHECK_EQ(uint64_t{k.kd.enable_wavefront_size32}, u(kd->find("enable_wavefront_size32")));
    VI_CHECK_EQ(uint64_t{k.kd.group_segment_fixed_size}, u(kd->find("group_segment_fixed_size")));
    VI_CHECK_EQ(uint64_t{k.kd.private_segment_fixed_size}, u(kd->find("private_segment_fixed_size")));
    VI_CHECK_EQ(uint64_t{k.kd.kernarg_size}, u(kd->find("kernarg_size")));
    VI_CHECK_EQ(k.kd.kernel_code_properties, uint16_t{0x409});
    VI_CHECK(k.kd.enable_sgpr_private_segment_buffer && k.kd.enable_sgpr_kernarg_segment_ptr);
    VI_CHECK(!k.kd.enable_sgpr_dispatch_ptr && !k.kd.enable_sgpr_queue_ptr && !k.kd.uses_dynamic_stack);
    VI_CHECK(k.kd.enable_wavefront_size32);
    VI_CHECK_EQ(k.kd.float_denorm_mode_32, uint8_t{3});  // denormals kept (no flush)
    VI_CHECK_EQ(k.kd.kernel_code_entry_byte_offset, int64_t{0});  // ET_REL: the entry is a relocation
    VI_CHECK_EQ(k.code_vaddr, uint64_t{0});
    VI_CHECK(k.code_size > 0 && k.code_size % 4 == 0 && k.code.size() == k.code_size);
    VI_CHECK(k.code_size <= co->text.size());

    // Metadata vs llvm-readobj's rendering of the same note, and vs the manifest.
    const std::string notes = read_text(corpus_dir() / *mk.find("notes")->find("path")->as_string());
    const ReadobjFacts rf = readobj_facts(notes);
    VI_REQUIRE(rf.have_text);
    VI_CHECK_EQ(uint64_t{co->text.size()}, rf.text_size);
    auto meta = code_object::kernel_metadata(*co);
    VI_REQUIRE(meta.has_value() && meta->size() == 1);
    const code_object::KernelMetadata& m = (*meta)[0];
    VI_CHECK_EQ(m.name, name);
    VI_CHECK_EQ(m.symbol, k.kd_symbol);
    VI_CHECK_EQ(m.kernarg_segment_size, rf.meta.at(".kernarg_segment_size"));
    VI_CHECK_EQ(m.kernarg_segment_align, rf.meta.at(".kernarg_segment_align"));
    VI_CHECK_EQ(m.group_segment_fixed_size, rf.meta.at(".group_segment_fixed_size"));
    VI_CHECK_EQ(m.private_segment_fixed_size, rf.meta.at(".private_segment_fixed_size"));
    VI_CHECK_EQ(m.wavefront_size, rf.meta.at(".wavefront_size"));
    VI_CHECK_EQ(m.sgpr_count, rf.meta.at(".sgpr_count"));
    VI_CHECK_EQ(m.vgpr_count, rf.meta.at(".vgpr_count"));
    VI_CHECK_EQ(m.max_flat_workgroup_size, rf.meta.at(".max_flat_workgroup_size"));
    VI_CHECK_EQ(m.wavefront_size, uint64_t{32});
    VI_CHECK_EQ(m.kernarg_segment_size, uint64_t{k.kd.kernarg_size});
    VI_CHECK_EQ(m.group_segment_fixed_size, uint64_t{k.kd.group_segment_fixed_size});
    const vi::json::Value* mm = mk.find("metadata");
    VI_CHECK_EQ(m.sgpr_count, u(mm->find("sgpr_count")));
    VI_CHECK_EQ(m.vgpr_count, u(mm->find("vgpr_count")));
    VI_CHECK_EQ(m.max_flat_workgroup_size, u(mm->find("max_flat_workgroup_size")));
    VI_CHECK_EQ(m.kernarg_segment_align, u(mm->find("kernarg_segment_align")));

    // Explicit arguments equal the manifest's (name order, offset, size, kind).
    std::vector<code_object::KernelArg> explicit_args;
    for (const auto& a : m.args) {
      if (a.value_kind.rfind("hidden_", 0) != 0) explicit_args.push_back(a);
    }
    const auto& margs = *mk.find("args")->as_array();
    VI_REQUIRE(explicit_args.size() == margs.size());
    for (size_t i = 0; i < margs.size(); ++i) {
      const auto& ma = margs[i];
      VI_CHECK_EQ(explicit_args[i].offset, u(ma.find("offset")));
      VI_CHECK_EQ(explicit_args[i].size, u(ma.find("size")));
      VI_CHECK_EQ(explicit_args[i].value_kind, *ma.find("value_kind")->as_string());
      if (explicit_args[i].value_kind == "global_buffer") VI_CHECK_EQ(explicit_args[i].address_space, std::string("global"));
    }
    ++kernels;
  }
  VI_CHECK(kernels >= 12);
}

VI_TEST(code_object_msgpack_roundtrip_values) {
  // Hand-assembled MessagePack (spec "Formats"): {"a": [1, -1, 300, -300, 70000, 1.5f, nil, true, "xyz"],
  // "b": {"c": 18446744073709551615}}
  const std::vector<uint8_t> doc = {
      0x82, 0xa1, 'a', 0x99, 0x01, 0xff, 0xcd, 0x01, 0x2c, 0xd1, 0xfe, 0xd4, 0xce, 0x00, 0x01, 0x11, 0x70,
      0xca, 0x3f, 0xc0, 0x00, 0x00, 0xc0, 0xc3, 0xa3, 'x', 'y', 'z',
      0xa1, 'b', 0x81, 0xa1, 'c', 0xcf, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
  auto v = msgpack::parse(doc);
  if (!v) std::fprintf(stderr, "    %s at %zu\n", v.error().message.c_str(), v.error().offset);
  VI_REQUIRE(v.has_value());
  const auto* a = v->find("a")->as_array();
  VI_REQUIRE(a != nullptr && a->size() == 9);
  VI_CHECK_EQ((*a)[0].as_int64().value_or(0), int64_t{1});
  VI_CHECK_EQ((*a)[1].as_int64().value_or(0), int64_t{-1});
  VI_CHECK_EQ((*a)[2].as_int64().value_or(0), int64_t{300});
  VI_CHECK_EQ((*a)[3].as_int64().value_or(0), int64_t{-300});
  VI_CHECK_EQ((*a)[4].as_int64().value_or(0), int64_t{70000});
  VI_CHECK_EQ((*a)[5].as_double().value_or(0), 1.5);
  VI_CHECK((*a)[6].is_null());
  VI_CHECK_EQ((*a)[7].as_bool().value_or(false), true);
  VI_CHECK_EQ(*(*a)[8].as_string(), std::string("xyz"));
  VI_CHECK_EQ(v->find("b")->find("c")->as_uint64().value_or(0), ~uint64_t{0});
}
