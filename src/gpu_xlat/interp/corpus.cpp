// The gfx1030 corpus contract (tests/gpu_corpus): manifest launch facts, input generators and a one-call run, shared
// by the interpreter tests and the backend's GPU-vs-interpreter comparison.
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "vi/gpu_xlat/interp.h"

namespace vi::gpu_xlat::interp {

namespace {

using vi::json::Value;

std::string text(const Value* v) { return v != nullptr && v->as_string() != nullptr ? *v->as_string() : std::string(); }

std::expected<uint32_t, std::string> u32(const Value* v, const char* what) {
  const auto x = v != nullptr ? v->as_uint64() : std::nullopt;
  if (!x || *x > 0xFFFFFFFFu) return std::unexpected(std::string("manifest: bad ") + what);
  return static_cast<uint32_t>(*x);
}

std::expected<std::array<uint32_t, 3>, std::string> dims(const Value* v, const char* what) {
  const auto* a = v != nullptr ? v->as_array() : nullptr;
  if (a == nullptr || a->size() != 3) return std::unexpected(std::string("manifest: bad ") + what);
  std::array<uint32_t, 3> out{};
  for (size_t i = 0; i < 3; ++i) {
    auto x = u32(&(*a)[i], what);
    if (!x) return std::unexpected(x.error());
    out[i] = *x;
  }
  return out;
}

std::expected<Dispatch, std::string> dispatch(const Value& v) {
  auto wg = dims(v.find("workgroup_size"), "workgroup_size");
  if (!wg) return std::unexpected(wg.error());
  auto grid = dims(v.find("grid"), "grid");
  if (!grid) return std::unexpected(grid.error());
  return Dispatch{*grid, *wg};
}

// splitmix64 (Sebastiano Vigna, public domain, https://prng.di.unimi.it/splitmix64.c) as corpus_spec.json
// "generators" defines it.
struct SplitMix64 {
  uint64_t state;
  uint64_t next() {
    state += 0x9E3779B97F4A7C15ull;
    uint64_t z = state;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
  }
};

template <class T>
void put(std::vector<uint8_t>& b, size_t off, T v) {
  std::memcpy(b.data() + off, &v, sizeof v);
}

uint32_t elem_size(const std::string& elem) {
  if (elem == "u32" || elem == "i32" || elem == "f32") return 4;
  if (elem == "u64") return 8;
  if (elem == "f16") return 2;
  return 0;
}

std::expected<std::vector<uint8_t>, std::string> buffer(const Value& arg, uint32_t seed) {
  const std::string elem = text(arg.find("elem"));
  const uint32_t es = elem_size(elem);
  auto count = u32(arg.find("count"), "buffer count");
  auto index = u32(arg.find("index"), "argument index");
  if (es == 0 || !count || !index) {
    return std::unexpected("manifest: bad buffer argument '" + text(arg.find("name")) + "'");
  }
  std::vector<uint8_t> b(size_t{*count} * es, 0);
  const Value* init = arg.find("init");
  const std::string gen = init != nullptr ? text(init->find("gen")) : std::string();
  SplitMix64 rng{(uint64_t{seed} << 32) | *index};
  if (gen == "zero") return b;
  if (gen == "u32" && es == 4 && elem != "f32") {
    for (uint32_t i = 0; i < *count; ++i) put(b, i * 4, static_cast<uint32_t>(rng.next() >> 32));
    return b;
  }
  if (gen == "u64" && elem == "u64") {
    for (uint32_t i = 0; i < *count; ++i) put(b, i * 8, rng.next());
    return b;
  }
  if (gen == "f32" && elem == "f32") {
    // bits = sign << 31 | (127 + e) << 23 | (z >> 41), e = emin + ((z >> 8) & 0xFFFF) % (emax - emin + 1).
    const auto emin = init->find("emin") ? init->find("emin")->as_int64() : std::nullopt;
    const auto emax = init->find("emax") ? init->find("emax")->as_int64() : std::nullopt;
    const bool is_signed = init->find("signed") && init->find("signed")->as_bool().value_or(false);
    if (!emin || !emax || *emin > *emax || *emin < -126 || *emax > 127) {
      return std::unexpected("manifest: bad f32 generator");
    }
    const uint64_t span = static_cast<uint64_t>(*emax - *emin + 1);
    for (uint32_t i = 0; i < *count; ++i) {
      const uint64_t z = rng.next();
      const int e = static_cast<int>(*emin) + static_cast<int>(((z >> 8) & 0xFFFFu) % span);
      const uint32_t sign = is_signed ? static_cast<uint32_t>(z & 1u) : 0u;
      put(b, i * 4, (sign << 31) | (static_cast<uint32_t>(127 + e) << 23) | static_cast<uint32_t>(z >> 41));
    }
    return b;
  }
  return std::unexpected("manifest: generator '" + gen + "' for " + elem + " is not supported");
}

// One little-endian 32-bit scalar of type u32 / i32 / f32; "wg.x" / "wg.y" are the dispatch's work-group size.
std::expected<uint32_t, std::string> scalar_bits(const std::string& type, const Value* v, const Dispatch& d) {
  if (v == nullptr) return std::unexpected(std::string("manifest: scalar without a value"));
  if (const std::string* s = v->as_string()) {
    if (*s == "wg.x") return d.workgroup_size[0];
    if (*s == "wg.y") return d.workgroup_size[1];
    return std::unexpected("manifest: unknown scalar value '" + *s + "'");
  }
  if (type == "u32") return u32(v, "u32 scalar");
  if (type == "i32") {
    const auto x = v->as_int64();
    if (!x || *x < std::numeric_limits<int32_t>::min() || *x > std::numeric_limits<int32_t>::max()) {
      return std::unexpected(std::string("manifest: bad i32 scalar"));
    }
    return static_cast<uint32_t>(static_cast<int32_t>(*x));
  }
  if (type == "f32") {
    const auto x = v->as_double();
    if (!x || static_cast<double>(static_cast<float>(*x)) != *x) {
      return std::unexpected(std::string("manifest: inexact f32 scalar"));
    }
    return std::bit_cast<uint32_t>(static_cast<float>(*x));
  }
  return std::unexpected("manifest: scalar type '" + type + "' is not supported");
}

}  // namespace

std::expected<std::vector<CorpusKernel>, std::string> load_corpus(const vi::json::Value& manifest) {
  const Value* kernels = manifest.find("kernels");
  if (kernels == nullptr || kernels->as_array() == nullptr) return std::unexpected(std::string("manifest: no kernels"));
  std::vector<CorpusKernel> out;
  for (const Value& k : *kernels->as_array()) {
    CorpusKernel ck;
    ck.name = text(k.find("name"));
    ck.object = k.find("object") != nullptr ? text(k.find("object")->find("path")) : std::string();
    auto d = dispatch(k);
    auto ulp = u32(k.find("ulp_budget"), "ulp_budget");
    if (ck.name.empty() || ck.object.empty() || !d || !ulp) {
      return std::unexpected("manifest: bad kernel entry '" + ck.name + "'");
    }
    ck.dispatch = *d;
    ck.ulp_budget = *ulp;
    if (const Value* alt = k.find("alt_launches"); alt != nullptr && alt->as_array() != nullptr) {
      for (const Value& a : *alt->as_array()) {
        auto ad = dispatch(a);
        if (!ad) return std::unexpected(ad.error());
        ck.alt_dispatches.push_back(*ad);
      }
    }
    if (const Value* seeds = k.find("seeds"); seeds != nullptr && seeds->as_array() != nullptr) {
      for (const Value& s : *seeds->as_array()) {
        auto x = u32(&s, "seed");
        if (!x) return std::unexpected(x.error());
        ck.seeds.push_back(*x);
      }
    }
    const Value* args = k.find("args");
    if (args == nullptr || args->as_array() == nullptr) return std::unexpected("manifest: no args for " + ck.name);
    ck.args = args->clone();
    out.push_back(std::move(ck));
  }
  return out;
}

std::expected<std::vector<std::vector<uint8_t>>, std::string> corpus_inputs(const CorpusKernel& ck, const Dispatch& d,
                                                                            uint32_t seed) {
  std::vector<std::vector<uint8_t>> out;
  for (const Value& arg : *ck.args.as_array()) {
    const std::string kind = text(arg.find("kind"));
    if (kind == "buffer") {
      auto b = buffer(arg, seed);
      if (!b) return std::unexpected(b.error());
      out.push_back(std::move(*b));
    } else if (kind == "scalar") {
      auto bits = scalar_bits(text(arg.find("type")), arg.find("value"), d);
      if (!bits) return std::unexpected(bits.error());
      std::vector<uint8_t> b(4);
      put(b, 0, *bits);
      out.push_back(std::move(b));
    } else if (kind == "struct") {
      auto size = u32(arg.find("size"), "struct size");
      const Value* fields = arg.find("fields");
      if (!size || fields == nullptr || fields->as_array() == nullptr) {
        return std::unexpected(std::string("manifest: bad struct"));
      }
      std::vector<uint8_t> b(*size, 0);
      for (const Value& f : *fields->as_array()) {
        auto off = u32(f.find("offset"), "struct field offset");
        auto bits = scalar_bits(text(f.find("type")), f.find("value"), d);
        if (!off || !bits || *off > *size || *size - *off < 4) {
          return std::unexpected(std::string("manifest: bad struct field"));
        }
        put(b, *off, *bits);
      }
      out.push_back(std::move(b));
    } else {
      return std::unexpected("manifest: argument kind '" + kind + "' is not supported");
    }
  }
  return out;
}

std::expected<void, Error> run_corpus(const ir::Kernel& k, const CorpusKernel& ck, const Dispatch& d,
                                      std::vector<std::vector<uint8_t>>& args, const Options& options) {
  const auto& margs = *ck.args.as_array();
  if (args.size() != margs.size()) return std::unexpected(Error{"argument count differs from the manifest"});
  Memory mem;
  std::vector<std::vector<uint8_t>> kernarg_values;
  size_t meta = 0;
  for (size_t i = 0; i < margs.size(); ++i) {
    while (meta < k.info.args.size() && k.info.args[meta].value_kind.starts_with("hidden_")) ++meta;
    const auto offset = margs[i].find("offset") != nullptr ? margs[i].find("offset")->as_uint64() : std::nullopt;
    if (meta >= k.info.args.size() || offset != k.info.args[meta].offset) {
      return std::unexpected(Error{"manifest argument " + std::to_string(i) + " does not match the kernel metadata"});
    }
    ++meta;
    if (text(margs[i].find("kind")) == "buffer") {
      const uint64_t va = mem.map(args[i]);
      std::vector<uint8_t> b(8);
      std::memcpy(b.data(), &va, 8);
      kernarg_values.push_back(std::move(b));
    } else {
      kernarg_values.push_back(args[i]);
    }
  }
  auto kernarg = build_kernarg(k.info, kernarg_values);
  if (!kernarg) return std::unexpected(Error{kernarg.error()});
  const uint64_t kernarg_va = mem.map(*kernarg);
  return run(k, d, mem, kernarg_va, options);
}

}  // namespace vi::gpu_xlat::interp
