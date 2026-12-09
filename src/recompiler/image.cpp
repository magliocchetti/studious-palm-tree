#include "vi/recomp/image.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstring>

#include "bytes.h"

namespace vi::recomp {

std::string_view to_string(ImageFormat f) {
  switch (f) {
    case ImageFormat::Elf64: return "elf64";
    case ImageFormat::Pe64: return "pe32+";
    default: return "unknown";
  }
}

std::string_view to_string(HintSource s) {
  switch (s) {
    case HintSource::Entry: return "entry";
    case HintSource::Export: return "export";
    case HintSource::Symbol: return "symbol";
    case HintSource::Pdata: return "pdata";
    case HintSource::InitArray: return "init_array";
    case HintSource::FiniArray: return "fini_array";
    case HintSource::PreinitArray: return "preinit_array";
    case HintSource::Init: return "dt_init";
    case HintSource::Fini: return "dt_fini";
    case HintSource::TlsCallback: return "tls_callback";
    case HintSource::GuardCF: return "guard_cf";
    case HintSource::CallTarget: return "call_target";
    case HintSource::User: return "user";
  }
  return "?";
}

std::string_view to_string(SymbolKind k) {
  switch (k) {
    case SymbolKind::Function: return "func";
    case SymbolKind::Object: return "object";
    case SymbolKind::Tls: return "tls";
    case SymbolKind::Other: return "other";
    default: return "unknown";
  }
}

std::string perms_string(uint32_t p) {
  std::string s = "---";
  if (p & kPermR) s[0] = 'r';
  if (p & kPermW) s[1] = 'w';
  if (p & kPermX) s[2] = 'x';
  return s;
}

std::string hex_addr(uint64_t v) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "0x%llx", static_cast<unsigned long long>(v));
  return buf;
}

std::optional<uint64_t> parse_u64(std::string_view s) {
  int base = 10;
  if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
    s.remove_prefix(2);
    base = 16;
  }
  if (s.empty()) return std::nullopt;
  uint64_t v = 0;
  auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v, base);
  if (ec != std::errc{} || p != s.data() + s.size()) return std::nullopt;
  return v;
}

// ---------------------------------------------------------------------------------------------

const Segment* Image::segment_for(uint64_t va) const {
  for (const auto& s : segments) {
    if (!s.loadable) continue;
    if (va >= s.vaddr && va - s.vaddr < s.vsize) return &s;
  }
  return nullptr;
}

const Section* Image::section_for(uint64_t va) const {
  for (const auto& s : sections) {
    if (!s.mapped || s.vsize == 0) continue;
    if (va >= s.vaddr && va - s.vaddr < s.vsize) return &s;
  }
  return nullptr;
}

bool Image::is_executable(uint64_t va) const {
  // PE: section characteristics are authoritative. ELF: the PT_LOAD flags are what the loader maps.
  if (format == ImageFormat::Pe64) {
    const Section* s = section_for(va);
    return s && (s->perms & kPermX);
  }
  const Segment* g = segment_for(va);
  return g && (g->perms & kPermX);
}

std::optional<uint64_t> Image::va_to_offset(uint64_t va) const {
  const Segment* s = segment_for(va);
  if (!s) return std::nullopt;
  const uint64_t rel = va - s->vaddr;
  if (rel >= s->file_size) return std::nullopt;
  return s->file_offset + rel;
}

uint64_t Image::mapped_extent(uint64_t va) const {
  const Segment* s = segment_for(va);
  return s ? s->vsize - (va - s->vaddr) : 0;
}

std::span<const uint8_t> Image::file_bytes_at(uint64_t va) const {
  const Segment* s = segment_for(va);
  if (!s) return {};
  const uint64_t rel = va - s->vaddr;
  if (rel >= s->file_size) return {};
  // file_offset/file_size were clamped to data.size() by the parsers; re-check defensively.
  const uint64_t off = s->file_offset + rel;
  const uint64_t len = s->file_size - rel;
  detail::ByteReader r(data);
  return r.sub(off, len);
}

bool Image::read(uint64_t va, void* dst, size_t n) const {
  auto* out = static_cast<uint8_t*>(dst);
  size_t done = 0;
  while (done < n) {
    if (detail::add_overflows(va, done)) return false;
    const uint64_t cur = va + done;
    const Segment* s = segment_for(cur);
    if (!s) return false;
    const uint64_t rel = cur - s->vaddr;
    const uint64_t in_seg = s->vsize - rel;
    const size_t chunk = static_cast<size_t>(std::min<uint64_t>(in_seg, n - done));
    for (size_t i = 0; i < chunk;) {
      const uint64_t r = rel + i;
      if (r < s->file_size) {
        const size_t take = static_cast<size_t>(std::min<uint64_t>(s->file_size - r, chunk - i));
        const uint64_t off = s->file_offset + r;
        if (off > data.size() || take > data.size() - off) return false;
        std::memcpy(out + done + i, data.data() + off, take);
        i += take;
      } else {
        std::memset(out + done + i, 0, chunk - i);  // zero-fill (bss part of the segment)
        i = chunk;
      }
    }
    done += chunk;
  }
  return true;
}

std::optional<std::string> Image::read_cstr(uint64_t va, size_t max_len) const {
  auto bytes = file_bytes_at(va);
  if (bytes.empty()) return std::nullopt;
  detail::ByteReader r(bytes);
  auto s = r.cstr(0, max_len);
  if (!s) return std::nullopt;
  return std::string(*s);
}

std::string Image::name_at(uint64_t va) const {
  for (const auto& e : exports)
    if (e.addr == va && !e.name.empty()) return e.name;
  for (const auto& s : symbols)
    if (s.defined && s.addr == va && !s.name.empty() && s.kind == SymbolKind::Function) return s.name;
  for (const auto& s : symbols)
    if (s.defined && s.addr == va && !s.name.empty()) return s.name;
  return {};
}

const Import* Image::import_for_slot(uint64_t va) const {
  for (const auto& i : imports)
    if (i.slot == va) return &i;
  return nullptr;
}

std::optional<uint64_t> Image::address_of(std::string_view name) const {
  for (const auto& e : exports)
    if (e.name == name && e.addr) return e.addr;
  for (const auto& s : symbols)
    if (s.defined && s.name == name && s.addr) return s.addr;
  return std::nullopt;
}

// ---------------------------------------------------------------------------------------------

json::Value image_to_json(const Image& img, size_t max_list) {
  using json::Value;
  Value j = Value::object();
  j["format"] = std::string(to_string(img.format));
  j["machine"] = img.machine;
  j["type"] = img.type;
  j["image_base"] = hex_addr(img.image_base);
  j["entry"] = img.has_entry ? Value(hex_addr(img.entry)) : Value(nullptr);
  j["file_size"] = static_cast<uint64_t>(img.data.size());

  auto bounded = [&](size_t n) { return max_list == 0 ? n : std::min(n, max_list); };

  Value secs = Value::array();
  for (const auto& s : img.sections) {
    Value o = Value::object();
    o["name"] = s.name;
    o["vaddr"] = hex_addr(s.vaddr);
    o["vsize"] = s.vsize;
    o["file_offset"] = hex_addr(s.file_offset);
    o["file_size"] = s.file_size;
    o["perms"] = perms_string(s.perms);
    o["mapped"] = s.mapped;
    secs.push(std::move(o));
  }
  j["sections"] = std::move(secs);

  Value segs = Value::array();
  for (const auto& s : img.segments) {
    Value o = Value::object();
    o["name"] = s.name;
    o["type"] = hex_addr(s.type);
    o["vaddr"] = hex_addr(s.vaddr);
    o["vsize"] = s.vsize;
    o["file_offset"] = hex_addr(s.file_offset);
    o["file_size"] = s.file_size;
    o["perms"] = perms_string(s.perms);
    o["loadable"] = s.loadable;
    segs.push(std::move(o));
  }
  j["segments"] = std::move(segs);

  Value needed = Value::array();
  for (const auto& n : img.needed) needed.push(n);
  j["needed"] = std::move(needed);

  Value counts = Value::object();
  counts["sections"] = static_cast<uint64_t>(img.sections.size());
  counts["symbols"] = static_cast<uint64_t>(img.symbols.size());
  counts["imports"] = static_cast<uint64_t>(img.imports.size());
  counts["exports"] = static_cast<uint64_t>(img.exports.size());
  counts["relocations"] = static_cast<uint64_t>(img.relocations.size());
  counts["function_hints"] = static_cast<uint64_t>(img.function_hints.size());
  counts["tls_callbacks"] = static_cast<uint64_t>(img.tls_callbacks.size());
  j["counts"] = std::move(counts);

  Value imps = Value::array();
  for (size_t i = 0; i < bounded(img.imports.size()); ++i) {
    const auto& im = img.imports[i];
    Value o = Value::object();
    o["library"] = im.library;
    if (im.by_ordinal) o["ordinal"] = static_cast<unsigned>(im.ordinal);
    else o["name"] = im.name;
    o["slot"] = hex_addr(im.slot);
    if (im.delay_load) o["delay_load"] = true;
    imps.push(std::move(o));
  }
  j["imports"] = std::move(imps);

  Value exps = Value::array();
  for (size_t i = 0; i < bounded(img.exports.size()); ++i) {
    const auto& e = img.exports[i];
    Value o = Value::object();
    o["name"] = e.name;
    o["ordinal"] = e.ordinal;
    if (e.forwarder.empty()) o["addr"] = hex_addr(e.addr);
    else o["forwarder"] = e.forwarder;
    exps.push(std::move(o));
  }
  j["exports"] = std::move(exps);

  // Relocation type histogram (full lists can be huge).
  {
    std::vector<std::pair<uint32_t, uint64_t>> hist;
    for (const auto& r : img.relocations) {
      auto it = std::find_if(hist.begin(), hist.end(), [&](auto& p) { return p.first == r.type; });
      if (it == hist.end()) hist.emplace_back(r.type, 1);
      else ++it->second;
    }
    Value h = Value::object();
    for (auto& [t, n] : hist) h[std::to_string(t)] = n;
    j["relocation_types"] = std::move(h);
  }

  {
    std::vector<std::pair<HintSource, uint64_t>> hist;
    for (const auto& f : img.function_hints) {
      auto it = std::find_if(hist.begin(), hist.end(), [&](auto& p) { return p.first == f.source; });
      if (it == hist.end()) hist.emplace_back(f.source, 1);
      else ++it->second;
    }
    Value h = Value::object();
    for (auto& [s, n] : hist) h[std::string(to_string(s))] = n;
    j["function_hint_sources"] = std::move(h);
  }

  Value tls = Value::array();
  for (auto a : img.tls_callbacks) tls.push(hex_addr(a));
  j["tls_callbacks"] = std::move(tls);

  if (img.format == ImageFormat::Pe64) {
    Value p = Value::object();
    p["timestamp"] = img.pe.timestamp;
    p["characteristics"] = hex_addr(img.pe.characteristics);
    p["subsystem"] = static_cast<unsigned>(img.pe.subsystem);
    p["dll_characteristics"] = hex_addr(img.pe.dll_characteristics);
    p["size_of_image"] = img.pe.size_of_image;
    p["pdata_entries"] = img.pe.pdata_entries;
    p["pdata_chained"] = img.pe.pdata_chained;
    p["base_reloc_blocks"] = img.pe.base_reloc_blocks;
    p["delay_import_descriptors"] = img.pe.delay_import_descriptors;
    Value lc = Value::object();
    lc["present"] = img.pe.has_load_config;
    lc["size"] = img.pe.load_config_size;
    lc["security_cookie"] = hex_addr(img.pe.security_cookie);
    lc["guard_cf_function_count"] = img.pe.guard_cf_function_count;
    lc["guard_flags"] = hex_addr(img.pe.guard_flags);
    p["load_config"] = std::move(lc);
    j["pe"] = std::move(p);
  } else if (img.format == ImageFormat::Elf64) {
    Value e = Value::object();
    e["e_type"] = hex_addr(img.elf.e_type);
    e["os_abi"] = static_cast<unsigned>(img.elf.os_abi);
    e["interp"] = img.elf.interp;
    e["soname"] = img.elf.soname;
    e["has_dynamic"] = img.elf.has_dynamic;
    e["init"] = hex_addr(img.elf.init);
    e["fini"] = hex_addr(img.elf.fini);
    Value ia = Value::array();
    for (auto a : img.elf.init_array) ia.push(hex_addr(a));
    e["init_array"] = std::move(ia);
    Value fa = Value::array();
    for (auto a : img.elf.fini_array) fa.push(hex_addr(a));
    e["fini_array"] = std::move(fa);
    j["elf"] = std::move(e);
  }

  Value w = Value::array();
  for (const auto& s : img.warnings) w.push(s);
  j["warnings"] = std::move(w);
  return j;
}

}  // namespace vi::recomp
