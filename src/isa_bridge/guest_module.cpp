// GuestModule: PE32+ loader + patcher integration (see include/vi/isa_bridge/guest_module.h).
#include "vi/isa_bridge/guest_module.h"

#include <windows.h>

#include <Zydis/Zydis.h>
#include <intrin.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <deque>

#include "fault_fixup.h"
#include "pe_dirs.h"
#include "unwind.h"
#include "vi/core/log.h"
#include "vi/isa_bridge/eh_guard.h"
#include "vi/recomp/cfg.h"
#include "vi/recomp/compat.h"
#include "vi/recomp/sse4a.h"
#include "vi/runtime/cpuid.h"

namespace vi::isa_bridge {

using recomp::hex_addr;
using recomp::Image;
using recomp::make_error;
using recomp::PatchKind;
using recomp::PatchMethod;

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint64_t kGranule = 64 * 1024;  // placeholder / allocation granularity (guest_memory.h)

uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }

std::string lower(std::string_view s) {
  std::string r(s);
  for (char& c : r) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return r;
}

std::wstring widen(const std::string& s) {
  std::wstring w(s.size(), L'\0');
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), static_cast<int>(w.size()));
  w.resize(n > 0 ? static_cast<size_t>(n) : 0);
  return w;
}

struct StubInfo {
  std::string dll, symbol;
};

// Target of every unresolved-import stub (entered by `jmp`, so the guest's call frame is the caller).
void raise_unresolved(const StubInfo* s) {
  const ULONG_PTR args[2] = {reinterpret_cast<ULONG_PTR>(s->dll.c_str()), reinterpret_cast<ULONG_PTR>(s->symbol.c_str())};
  RaiseException(kUnresolvedImportException, EXCEPTION_NONCONTINUABLE, 2, args);
}

// mov rcx, info ; mov rax, raise_unresolved ; jmp rax
Result<std::vector<uint8_t>> encode_stub(uint64_t info) {
  std::vector<uint8_t> out;
  auto emit = [&](ZydisMnemonic m, ZydisRegister r, const uint64_t* imm) {
    ZydisEncoderRequest req;
    std::memset(&req, 0, sizeof req);
    req.machine_mode = ZYDIS_MACHINE_MODE_LONG_64;
    req.mnemonic = m;
    req.operand_count = imm ? 2 : 1;
    req.operands[0].type = ZYDIS_OPERAND_TYPE_REGISTER;
    req.operands[0].reg.value = r;
    if (imm) {
      req.operands[1].type = ZYDIS_OPERAND_TYPE_IMMEDIATE;
      req.operands[1].imm.u = *imm;
    }
    uint8_t buf[ZYDIS_MAX_INSTRUCTION_LENGTH];
    ZyanUSize len = sizeof buf;
    if (!ZYAN_SUCCESS(ZydisEncoderEncodeInstruction(&req, buf, &len))) return false;
    out.insert(out.end(), buf, buf + len);
    return true;
  };
  const uint64_t fn = reinterpret_cast<uint64_t>(&raise_unresolved);
  if (!emit(ZYDIS_MNEMONIC_MOV, ZYDIS_REGISTER_RCX, &info) || !emit(ZYDIS_MNEMONIC_MOV, ZYDIS_REGISTER_RAX, &fn) ||
      !emit(ZYDIS_MNEMONIC_JMP, ZYDIS_REGISTER_RAX, nullptr))
    return make_error("cannot encode an import stub");
  return out;
}
constexpr uint64_t kStubSlot = 32;  // bytes reserved per import stub (encode_stub emits at most 10 + 10 + 2)

uint32_t section_protection(uint64_t characteristics) {
  if (characteristics & IMAGE_SCN_MEM_EXECUTE) return PAGE_EXECUTE_READ;
  if (characteristics & IMAGE_SCN_MEM_WRITE) return PAGE_READWRITE;
  if (characteristics & IMAGE_SCN_MEM_READ) return PAGE_READONLY;
  return PAGE_NOACCESS;
}

// Rebases the file bytes to `new_base`: DIR64 fix-ups (PE/COFF base relocations) applied in place and
// OptionalHeader.ImageBase updated, so the re-parsed Image (and the CFG, scan and plan made from it) describe the
// image exactly as it is mapped.
Result<Image> rebase(const Image& img, uint64_t new_base, const detail::PeLayout& layout) {
  std::vector<uint8_t> bytes = img.data;
  const uint64_t delta = new_base - img.image_base;
  for (const auto& r : img.relocations) {
    if (r.type == IMAGE_REL_BASED_ABSOLUTE) continue;
    if (r.type != IMAGE_REL_BASED_DIR64)
      return make_error("unsupported base relocation type " + std::to_string(r.type), r.addr);
    const auto fb = img.file_bytes_at(r.addr);
    if (fb.size() < 8) return make_error("DIR64 relocation outside the file-backed bytes", r.addr);
    const size_t off = static_cast<size_t>(fb.data() - img.data.data());
    uint64_t v = 0;
    std::memcpy(&v, bytes.data() + off, 8);
    v += delta;
    std::memcpy(bytes.data() + off, &v, 8);
  }
  std::memcpy(bytes.data() + layout.optional_header + offsetof(IMAGE_OPTIONAL_HEADER64, ImageBase), &new_base, 8);
  return recomp::parse_pe64(std::move(bytes));
}

// Host TSC rate against QueryPerformanceCounter over ~10 ms (only needed when the guest TSC runs at another rate).
uint64_t measure_tsc_hz() {
  LARGE_INTEGER f{}, q0{}, q1{};
  QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&q0);
  const uint64_t c0 = __rdtsc();
  do QueryPerformanceCounter(&q1);
  while (q1.QuadPart - q0.QuadPart < f.QuadPart / 100);
  const uint64_t c1 = __rdtsc();
  uint64_t hi = 0, rem = 0;
  const uint64_t lo = _umul128(c1 - c0, static_cast<uint64_t>(f.QuadPart), &hi);
  return _udiv128(hi, lo, static_cast<uint64_t>(q1.QuadPart - q0.QuadPart), &rem);
}

bool is_rcp(PatchKind k) { return k == PatchKind::Rcp || k == PatchKind::Rsqrt; }

}  // namespace

// ---------------------------------------------------------------------------------------------------------------

void HleRegistry::add(std::string_view dll, std::string_view name, const void* fn) {
  fns_[lower(dll) + "!" + std::string(name)] = fn;
}

const void* HleRegistry::find(std::string_view dll, std::string_view name) const {
  auto it = fns_.find(lower(dll) + "!" + std::string(name));
  return it == fns_.end() ? nullptr : it->second;
}

std::string_view to_string(ImportBinding b) {
  switch (b) {
    case ImportBinding::Hle: return "hle";
    case ImportBinding::Host: return "host";
    case ImportBinding::Stub: return "stub";
  }
  return "?";
}

struct GuestModule::State {
  runtime::GuestAddressSpace as;
  Image img;
  uint64_t preferred = 0;
  bool relocated = false;
  PatchMode mode = PatchMode::Patch;
  recomp::PatchPlan plan;
  recomp::EmittedPatches em;
  recomp::PatchData* data = nullptr;
  std::vector<ResolvedImport> imports;
  std::deque<StubInfo> stubs;  // stable addresses: the stubs pass pointers to these
  std::vector<UnwindRange> ranges;
  std::vector<MxcsrWindow> windows;
  std::vector<uint64_t> veh_sites;
  bool veh_installed = false;
  PVOID table = nullptr;
  uint32_t table_entries = 0, image_entries = 0;
  size_t eh_changed = 0;
  CpuidReport cpuid;

  ~State() { teardown(); }
  void teardown() {
    if (table) RtlDeleteGrowableFunctionTable(table);
    table = nullptr;
    detail::remove_mxcsr_windows(this);
    // Only while registered: once the range is released another guest may register sites at these addresses.
    if (veh_installed) {
      for (uint64_t a : veh_sites) recomp::sse4a::VehBridge::unregister_site(reinterpret_cast<const void*>(a));
      recomp::sse4a::VehBridge::uninstall();
    }
    veh_installed = false;
    as = runtime::GuestAddressSpace{};
  }
};

GuestModule::GuestModule() = default;
GuestModule::~GuestModule() = default;
GuestModule::GuestModule(GuestModule&&) noexcept = default;
GuestModule& GuestModule::operator=(GuestModule&&) noexcept = default;

Result<GuestModule> GuestModule::load(const std::string& path, const LoadOptions& opt) {
  auto bytes = recomp::read_file_bytes(path);
  if (!bytes) return std::unexpected(bytes.error());
  auto parsed = recomp::parse_image(std::move(*bytes));
  if (!parsed) return std::unexpected(parsed.error());
  if (parsed->format != recomp::ImageFormat::Pe64) return make_error("only PE32+ x64 guests are supported");
  auto layout = detail::pe_layout(parsed->data);
  if (!layout) return make_error("unreadable PE headers");
  const auto present = [&](unsigned d) {
    const IMAGE_DATA_DIRECTORY e = detail::directory(*layout, d);
    return e.VirtualAddress != 0 || e.Size != 0;
  };
  if (present(IMAGE_DIRECTORY_ENTRY_TLS)) return make_error("tls-unsupported: the image has a TLS directory (Phase 2)");
  if (present(IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT) || parsed->pe.delay_import_descriptors)
    return make_error("delay-load imports are refused");
  if (parsed->pe.section_alignment < kPage) return make_error("section alignment below the page size");
  for (const auto& s : parsed->sections)
    if ((s.raw_flags & IMAGE_SCN_MEM_EXECUTE) && (s.raw_flags & IMAGE_SCN_MEM_WRITE))
      return make_error("section '" + s.name + "' is writable and executable (W^X)", s.vaddr);

  GuestModule m;
  m.s_ = std::make_unique<State>();
  State& st = *m.s_;
  st.mode = opt.mode;
  st.preferred = parsed->image_base;
  const uint64_t image_bytes = align_up(parsed->pe.size_of_image, kGranule);
  // IMAGE_FILE_RELOCS_STRIPPED: no base relocations, "must therefore be loaded at its preferred base address"
  // (Microsoft Learn, PE Format, Characteristics); mapped elsewhere its absolute addresses would stay unrelocated.
  const bool fixed_base = (parsed->pe.characteristics & IMAGE_FILE_RELOCS_STRIPPED) != 0;
  auto as = runtime::GuestAddressSpace::reserve(st.preferred, image_bytes + kCaveBytes,
                                                !opt.require_preferred_base && !fixed_base);
  if (!as)
    return make_error("cannot reserve " + hex_addr(image_bytes + kCaveBytes) + " bytes at " + hex_addr(st.preferred) +
                      (fixed_base ? " (relocations stripped: preferred base only)" : "") + " (Win32 error " +
                      std::to_string(as.error()) + ")");
  st.as = std::move(*as);
  const uint64_t base = st.as.base();
  if (base != st.preferred) {
    auto r = rebase(*parsed, base, *layout);
    if (!r) return std::unexpected(r.error());
    st.img = std::move(*r);
    st.relocated = true;
  } else {
    st.img = std::move(*parsed);
  }
  const Image& img = st.img;

  // ---- patch plan (pure analysis on the image as it will be mapped) ----
  auto eh = EhIndex::build(img);
  if (!eh) return std::unexpected(eh.error());
  const recomp::HostFeatures host = recomp::HostFeatures::detect();
  st.cpuid.host_hypervisor_bit = (runtime::cpuid(1).ecx >> 31) & 1;
  std::vector<std::pair<uint64_t, uint32_t>> veh;  // (address, length)
  if (opt.mode != PatchMode::None) {
    const recomp::Program prog = recomp::recover_cfg(img);
    const recomp::ScanReport scan = recomp::scan_program(img, prog, host);
    if (opt.mode == PatchMode::VehOnly) {
      recomp::Decoder dec;
      for (const auto& f : scan.findings) {
        recomp::DecodedInsn d;
        if (dec.decode_at(img, f.address, d) &&
            (d.zi.mnemonic == ZYDIS_MNEMONIC_EXTRQ || d.zi.mnemonic == ZYDIS_MNEMONIC_INSERTQ))
          veh.emplace_back(f.address, d.insn.length);
      }
      std::sort(veh.begin(), veh.end());
      veh.erase(std::unique(veh.begin(), veh.end()), veh.end());
    } else {
      st.plan = recomp::plan_patches(img, prog, scan, opt.policy);
      st.eh_changed = apply_eh_guard(st.plan, img, *eh, opt.policy);
      // CPUID.1:ECX[31] is "Not Used. Always returns 0" on the processor itself, and no processor returns
      // information for leaves 40000000H-4FFFFFFFH (Intel SDM Vol. 2A, CPUID, Table 3-10 and the leaf table;
      // felixcloutier.com/x86/cpuid). On this machine the bit is set (measured, test_bridge_diff prints it): it
      // reports the hypervisor Windows runs under, and host_cpuid_profile() has no 4000_00xxH leaves to go with it.
      // The default profile therefore describes the bare CPU consistently: bit cleared, no hypervisor leaves (they
      // answer zeros like every unknown leaf). An explicit policy profile is used as given.
      if (opt.policy.cpuid_profile.empty() && !st.plan.cpuid_profile.empty()) {
        auto& p = st.plan.cpuid_profile;
        std::erase_if(p, [](const recomp::CpuidLeaf& e) { return e.leaf >= 0x40000000u && e.leaf <= 0x4FFFFFFFu; });
        for (auto& e : p)
          if (e.leaf == 1) e.ecx &= ~(1u << 31);
        st.cpuid.hypervisor_hidden = true;
      }
    }
  }

  // ---- imports (resolution needs no guest memory) ----
  for (const auto& im : img.imports) {
    if (im.delay_load) continue;  // refused above
    ResolvedImport r;
    r.dll = im.library;
    r.name = im.by_ordinal ? "#" + std::to_string(im.ordinal) : im.name;
    r.slot = im.slot;
    if (const void* f = opt.hle ? opt.hle->find(im.library, r.name) : nullptr) {
      r.target = reinterpret_cast<uint64_t>(f);
      r.binding = ImportBinding::Hle;
    } else if (std::any_of(opt.host_exports.begin(), opt.host_exports.end(), [&](const HostExport& h) {
                 return lower(h.dll) == lower(im.library) && h.name == r.name;
               })) {
      if (HMODULE mod = GetModuleHandleW(widen(im.library).c_str())) {
        FARPROC p = im.by_ordinal ? GetProcAddress(mod, MAKEINTRESOURCEA(im.ordinal)) : GetProcAddress(mod, im.name.c_str());
        if (p) {
          r.target = reinterpret_cast<uint64_t>(p);
          r.binding = ImportBinding::Host;
        }
      }
    }
    st.imports.push_back(std::move(r));
  }
  const size_t nstubs = std::count_if(st.imports.begin(), st.imports.end(), [](const auto& r) { return r.target == 0; });

  // ---- cave layout: stubs | patch region (trampolines, PatchData) | function table + unwind info ----
  const uint64_t cave = base + image_bytes;
  const uint64_t stub_bytes = align_up(nstubs * kStubSlot, kPage);
  const uint64_t region_base = cave + stub_bytes;
  const bool patching = opt.mode == PatchMode::Patch;
  if (patching) {
    auto em = recomp::emit_patches(img, st.plan, opt.policy, region_base, st.plan.region_bytes());
    if (!em) return std::unexpected(em.error());
    st.em = std::move(*em);
  }
  const uint64_t region_end = region_base + (patching ? st.em.region.size() : 0);

  // ---- unwind ranges and MXCSR windows of the emitted trampolines ----
  std::map<uint64_t, PatchKind> kinds;
  for (const auto& s : st.plan.sites) kinds[s.address] = s.kind;
  std::vector<std::vector<uint8_t>> infos;  // UNWIND_INFO of each range with depth > 0
  std::vector<int> info_of;                 // st.ranges index -> infos index (-1: depth 0)
  for (const auto& t : st.em.trampolines) {
    const std::span<const uint8_t> code(st.em.region.data() + (t.begin - region_base), t.end - t.begin);
    auto runs = detail::depth_runs(code, t.begin);
    if (!runs) return std::unexpected(runs.error());
    uint32_t max_depth = 0;
    for (const auto& r : *runs) max_depth = std::max(max_depth, r.depth);
    if (max_depth != t.stack_bytes) return make_error("trampoline frame differs from TrampolineInfo", t.begin);
    const UnwindEntry* e = eh->entry_for(t.span_begin);
    for (const auto& r : *runs) {
      st.ranges.push_back({r.begin, r.end, r.depth, e ? e->begin : 0, r.depth > 0 || e});
      info_of.push_back(-1);
      if (r.depth > 0) {
        auto ui = detail::frame_unwind_info(e, r.depth);
        if (!ui) return std::unexpected(ui.error());
        info_of.back() = static_cast<int>(infos.size());
        infos.push_back(std::move(*ui));
      }
    }
    if (is_rcp(kinds[t.site])) {
      // Only the replacement is searched: relocated guest instructions may use STMXCSR/LDMXCSR themselves.
      if (t.replacement_begin > t.replacement_end || t.replacement_end > code.size())
        return make_error("trampoline replacement range outside its code", t.begin);
      auto w = detail::mxcsr_window(code.subspan(t.replacement_begin, t.replacement_end - t.replacement_begin),
                                    t.begin + t.replacement_begin, *runs);
      if (!w) return std::unexpected(w.error());
      if (!*w) return make_error("RCP/RSQRT replacement without its MXCSR save/restore", t.begin);
      st.windows.push_back(**w);
    }
  }

  // Function table: the image's .pdata records (copied verbatim), then one entry per registered trampoline range.
  const IMAGE_DATA_DIRECTORY pdir = detail::directory(*layout, IMAGE_DIRECTORY_ENTRY_EXCEPTION);
  std::vector<RUNTIME_FUNCTION> table(pdir.Size / sizeof(RUNTIME_FUNCTION));
  if (!table.empty() && !img.read(base + pdir.VirtualAddress, table.data(), table.size() * sizeof(RUNTIME_FUNCTION)))
    return make_error("unreadable .pdata");
  if (!std::is_sorted(table.begin(), table.end(),
                      [](const auto& a, const auto& b) { return a.BeginAddress < b.BeginAddress; }))
    return make_error(".pdata is not sorted by address");
  st.image_entries = static_cast<uint32_t>(table.size());
  const uint64_t unwind_base = align_up(region_end, kPage);
  const uint64_t table_bytes = align_up((table.size() + st.ranges.size()) * sizeof(RUNTIME_FUNCTION), 16);
  uint64_t info_at = unwind_base + table_bytes;
  std::vector<uint64_t> info_va(infos.size());
  for (size_t i = 0; i < infos.size(); ++i) {
    info_va[i] = info_at;
    info_at += align_up(infos[i].size(), 4);
  }
  for (size_t i = 0; i < st.ranges.size(); ++i) {
    const UnwindRange& r = st.ranges[i];
    if (!r.registered) continue;
    RUNTIME_FUNCTION rf{};
    rf.BeginAddress = static_cast<DWORD>(r.begin - base);
    rf.EndAddress = static_cast<DWORD>(r.end - base);
    if (r.depth == 0) {
      // Indirect entry to the guest function's own record in this table (RUNTIME_FUNCTION_INDIRECT, winnt.h:4544).
      const auto last = table.begin() + st.image_entries;
      auto it = std::lower_bound(table.begin(), last, r.guest_entry - base,
                                 [](const RUNTIME_FUNCTION& a, uint64_t rva) { return a.BeginAddress < rva; });
      if (it == last || it->BeginAddress != r.guest_entry - base)
        return make_error("guest function-table entry not found", r.guest_entry);
      const uint64_t idx = static_cast<uint64_t>(it - table.begin());
      rf.UnwindData = static_cast<DWORD>(unwind_base + idx * sizeof(RUNTIME_FUNCTION) - base) | RUNTIME_FUNCTION_INDIRECT;
    } else {
      rf.UnwindData = static_cast<DWORD>(info_va[static_cast<size_t>(info_of[i])] - base);
    }
    table.push_back(rf);
  }
  const uint64_t cave_used = info_at - cave;
  if (cave_used > kCaveBytes) return make_error("code cave too small: " + std::to_string(cave_used) + " bytes needed");
  if (info_at - base > UINT32_MAX) return make_error("unwind data out of 32-bit RVA range");

  // ---- map: everything written while RW, then W^X protections ----
  // The parser only warns about sections or IAT slots outside SizeOfImage; nothing may be written outside it.
  const auto in_image = [&](uint64_t va, uint64_t n) { return va >= base && n <= image_bytes && va - base <= image_bytes - n; };
  for (const auto& sg : img.segments)
    if (sg.loadable && sg.file_size && !in_image(sg.vaddr, sg.file_size))
      return make_error("segment '" + sg.name + "' lies outside SizeOfImage", sg.vaddr);
  for (const auto& r : st.imports)
    if (!in_image(r.slot, 8)) return make_error("import slot outside SizeOfImage", r.slot);
  if (!st.as.allocate(base, image_bytes, PAGE_READWRITE))
    return make_error("cannot commit the image (Win32 error " + std::to_string(st.as.last_error()) + ")", base);
  const uint64_t cave_alloc = align_up(cave_used, kGranule);
  if (cave_alloc && !st.as.allocate(cave, cave_alloc, PAGE_READWRITE))
    return make_error("cannot commit the code cave (Win32 error " + std::to_string(st.as.last_error()) + ")", cave);
  auto mem = [](uint64_t va) { return reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(va)); };
  for (const auto& sg : img.segments)
    if (sg.loadable && sg.file_size) std::memcpy(mem(sg.vaddr), img.data.data() + sg.file_offset, sg.file_size);

  uint64_t stub_at = cave;
  for (auto& r : st.imports) {
    if (r.target == 0) {
      st.stubs.push_back({r.dll, r.name});
      auto code = encode_stub(reinterpret_cast<uint64_t>(&st.stubs.back()));
      if (!code || code->size() > kStubSlot) return make_error("cannot encode an import stub");
      std::memcpy(mem(stub_at), code->data(), code->size());
      r.target = stub_at;
      stub_at += kStubSlot;
    }
    std::memcpy(mem(r.slot), &r.target, 8);
  }

  if (patching) {
    for (const auto& w : st.em.image_writes) std::memcpy(mem(w.address), w.bytes.data(), w.bytes.size());
    std::memcpy(mem(region_base), st.em.region.data(), st.em.region.size());
    st.data = reinterpret_cast<recomp::PatchData*>(mem(region_base + st.em.data_offset));
    if (opt.policy.guest_tsc_hz) {
      const uint64_t mult = recomp::tsc_mult_for(opt.policy.guest_tsc_hz, measure_tsc_hz());
      if (mult == 0) return make_error("guest_tsc_hz is out of range for this host's TSC rate");
      st.data->tsc_mult = mult;
    }
    st.data->tsc_guest_base = 0;  // the guest's TSC starts at 0 at load time
    st.data->tsc_host_base = __rdtsc();
    for (const auto& v : st.em.veh_sites) veh.emplace_back(v.address, v.length);
  }
  std::memcpy(mem(unwind_base), table.data(), table.size() * sizeof(RUNTIME_FUNCTION));
  for (size_t i = 0; i < infos.size(); ++i) std::memcpy(mem(info_va[i]), infos[i].data(), infos[i].size());

  auto protect = [&](uint64_t va, uint64_t len, uint32_t prot) -> Result<void> {
    if (len && !st.as.protect(va, align_up(len, kPage), prot))
      return make_error("VirtualProtect failed (Win32 error " + std::to_string(st.as.last_error()) + ")", va);
    return {};
  };
  Result<void> pr = protect(base, image_bytes, PAGE_NOACCESS);
  if (pr) pr = protect(base, img.pe.size_of_headers, PAGE_READONLY);
  for (const auto& s : img.sections)
    if (pr && s.mapped) pr = protect(s.vaddr, std::max<uint64_t>(s.vsize, 1), section_protection(s.raw_flags));
  if (pr) pr = protect(cave, cave_alloc, PAGE_NOACCESS);
  if (pr) pr = protect(cave, stub_at - cave, PAGE_EXECUTE_READ);
  if (pr && patching) pr = protect(region_base, st.em.data_offset, PAGE_EXECUTE_READ);
  if (pr && patching) pr = protect(region_base + st.em.data_offset, st.em.region.size() - st.em.data_offset, PAGE_READWRITE);
  if (pr) pr = protect(unwind_base, info_at - unwind_base, PAGE_READONLY);
  if (!pr) return std::unexpected(pr.error());
  FlushInstructionCache(GetCurrentProcess(), mem(base), image_bytes + cave_alloc);

  // ---- registration: function table, VEH sites, MXCSR windows ----
  st.table_entries = static_cast<uint32_t>(table.size());
  if (!table.empty()) {
    const DWORD status = RtlAddGrowableFunctionTable(&st.table, reinterpret_cast<PRUNTIME_FUNCTION>(mem(unwind_base)),
                                                     st.table_entries, st.table_entries, static_cast<ULONG_PTR>(base),
                                                     static_cast<ULONG_PTR>(cave + cave_alloc));
    if (status != 0) return make_error("RtlAddGrowableFunctionTable failed (NTSTATUS " + hex_addr(status) + ")");
  }
  if (!veh.empty()) {
    if (!recomp::sse4a::VehBridge::install()) return make_error("cannot install the SSE4a VEH");
    st.veh_installed = true;
    for (const auto& [a, n] : veh) {
      recomp::sse4a::VehBridge::register_site(reinterpret_cast<const void*>(a), n);
      st.veh_sites.push_back(a);
    }
  }
  if (!detail::add_mxcsr_windows(&st, st.windows)) return make_error("cannot install the MXCSR fault handler");
  VI_DEBUG("isa_bridge: loaded at %s (%s), %zu imports, %zu trampolines, %u table entries",
           hex_addr(base).c_str(), base == st.preferred ? "preferred" : "relocated", st.imports.size(),
           st.em.trampolines.size(), st.table_entries);
  return m;
}

void GuestModule::unload() {
  if (s_) s_->teardown();
}

bool GuestModule::loaded() const { return s_ && s_->as.valid(); }
uint64_t GuestModule::base() const { return s_ ? s_->as.base() : 0; }
uint64_t GuestModule::preferred_base() const { return s_ ? s_->preferred : 0; }
bool GuestModule::at_preferred_base() const { return loaded() && s_->as.base() == s_->preferred; }
bool GuestModule::relocated() const { return s_ && s_->relocated; }
uint64_t GuestModule::reservation_size() const { return s_ ? s_->as.size() : 0; }
std::vector<runtime::RegionInfo> GuestModule::regions() const {
  return s_ ? s_->as.regions() : std::vector<runtime::RegionInfo>{};
}
const Image& GuestModule::image() const { return s_->img; }
std::optional<uint64_t> GuestModule::export_address(std::string_view name) const {
  if (!loaded()) return std::nullopt;
  for (const auto& e : s_->img.exports)
    if (e.name == name && e.addr) return e.addr;
  return std::nullopt;
}
PatchMode GuestModule::mode() const { return s_->mode; }
const recomp::PatchPlan& GuestModule::plan() const { return s_->plan; }
const recomp::EmittedPatches& GuestModule::patches() const { return s_->em; }
recomp::PatchData* GuestModule::patch_data() const { return loaded() ? s_->data : nullptr; }
const std::vector<ResolvedImport>& GuestModule::imports() const { return s_->imports; }
const std::vector<UnwindRange>& GuestModule::unwind_ranges() const { return s_->ranges; }
const std::vector<MxcsrWindow>& GuestModule::mxcsr_windows() const { return s_->windows; }
const std::vector<uint64_t>& GuestModule::veh_sites() const { return s_->veh_sites; }
uint32_t GuestModule::function_table_entries() const { return loaded() && s_->table ? s_->table_entries : 0; }
CpuidReport GuestModule::cpuid_report() const { return s_->cpuid; }

json::Value GuestModule::report() const {
  using json::Value;
  const State& st = *s_;
  Value j = Value::object();
  j["base"] = hex_addr(base());
  j["preferred_base"] = hex_addr(st.preferred);
  j["at_preferred_base"] = at_preferred_base();
  j["relocated"] = st.relocated;
  j["mode"] = st.mode == PatchMode::Patch ? "patch" : st.mode == PatchMode::VehOnly ? "veh-only" : "none";
  Value im = Value::array();
  for (const auto& r : st.imports) {
    Value o = Value::object();
    o["dll"] = r.dll;
    o["name"] = r.name;
    o["binding"] = std::string(to_string(r.binding));
    im.push(std::move(o));
  }
  j["imports"] = std::move(im);
  Value p = Value::object();
  const recomp::PatchCounts c = st.plan.counts();
  p["sites"] = c.sites;
  p["trampoline"] = c.trampoline;
  p["inline_rewrite"] = c.inline_rewrite;
  p["veh_trap"] = c.veh_trap;
  p["refused"] = c.refused;
  Value bk = Value::object();
  for (const auto& [k, v] : c.by_kind) bk[k] = v;
  p["by_kind"] = std::move(bk);
  p["eh_guard_changed"] = static_cast<uint64_t>(st.eh_changed);
  j["patches"] = std::move(p);
  Value u = Value::object();
  u["registered"] = st.table != nullptr;
  u["function_table_entries"] = st.table_entries;
  u["image_entries"] = st.image_entries;
  u["trampoline_ranges"] = static_cast<uint64_t>(st.ranges.size());
  u["mxcsr_windows"] = static_cast<uint64_t>(st.windows.size());
  j["unwind"] = std::move(u);
  j["veh_sites"] = static_cast<uint64_t>(st.veh_sites.size());
  Value cp = Value::object();
  cp["host_hypervisor_bit"] = st.cpuid.host_hypervisor_bit;
  cp["hypervisor_hidden"] = st.cpuid.hypervisor_hidden;
  cp["profile_entries"] = static_cast<uint64_t>(st.plan.cpuid_profile.size());
  j["cpuid"] = std::move(cp);
  return j;
}

}  // namespace vi::isa_bridge
