// PE32+ parser tests: guest_dll (built by this project), kernel32.dll read from disk (read-only) and
// cross-checked against the live loader, plus truncation / corruption robustness.
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstring>
#include <cstdio>
#include <string>
#include <vector>

#include "vi/core/test.h"
#include "vi/recomp/cfg.h"
#include "vi/recomp/compat.h"
#include "vi/recomp/image.h"

using namespace vi::recomp;

namespace {

const char* kGuestExports[] = {"guest_gcd",        "guest_fib_iter", "guest_popcount_loop", "guest_collatz_steps",
                               "guest_dense_switch", "guest_checksum", "guest_factorial",     "guest_bubble_sort",
                               "guest_gcd3",       "guest_mix6",     "guest_float_mix"};

std::string lower(std::string s) {
  for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::string system_dll(const char* name) {
  char dir[MAX_PATH] = {};
  const UINT n = GetSystemDirectoryA(dir, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) return {};
  return std::string(dir) + "\\" + name;
}

uint64_t splitmix(uint64_t& s) {
  uint64_t z = (s += 0x9E3779B97F4A7C15ull);
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return z ^ (z >> 31);
}

void exercise(const Image& img) {
  CfgOptions o;
  o.max_functions = 64;
  o.max_insns_per_function = 2000;
  Program p = recover_cfg(img, o);
  (void)cfg_to_json(p, img).dump();
  (void)image_to_json(img).dump();
  (void)scan_program(img, p, HostFeatures({"sse2"}));
}

}  // namespace

VI_TEST(pe_guest_dll_structure) {
  auto r = load_image_file(VI_GUEST_DLL_PATH);
  VI_REQUIRE(r.has_value());
  const Image& img = *r;
  VI_CHECK(img.format == ImageFormat::Pe64);
  VI_CHECK_EQ(img.type, std::string("dll"));
  VI_CHECK_EQ(img.machine, std::string("x86-64"));
  for (const auto& w : img.warnings) std::printf("    warning: %s\n", w.c_str());
  VI_CHECK(img.warnings.empty());
  for (const char* n : kGuestExports) {
    auto a = img.address_of(n);
    VI_CHECK(a.has_value());
    if (a) VI_CHECK(img.is_executable(*a));
  }
  VI_CHECK(img.exports.size() >= std::size(kGuestExports));
  // The MSVC CRT DLL startup imports from KERNEL32 (and the VC runtime / UCRT).
  VI_CHECK(!img.imports.empty());
  VI_CHECK(std::any_of(img.needed.begin(), img.needed.end(), [](const std::string& s) { return lower(s) == "kernel32.dll"; }));
  for (const auto& im : img.imports) {
    VI_CHECK(!im.library.empty());
    VI_CHECK(im.by_ordinal || !im.name.empty());
    VI_CHECK(img.is_mapped(im.slot));
  }
  VI_CHECK(img.pe.pdata_entries > 0);
  VI_CHECK(img.has_entry && img.is_executable(img.entry));  // _DllMainCRTStartup
  VI_CHECK(!img.relocations.empty());                       // /DYNAMICBASE
  VI_CHECK(std::all_of(img.relocations.begin(), img.relocations.end(),
                       [&](const Relocation& R) { return R.type == IMAGE_REL_BASED_DIR64 && img.is_mapped(R.addr); }));
  VI_CHECK(img.pe.has_load_config);
  VI_CHECK(img.pe.security_cookie != 0 && img.is_mapped(img.pe.security_cookie));
  std::printf("    guest_dll: %zu exports, %zu imports from %zu DLLs, %u pdata, %zu relocs, %zu hints\n",
              img.exports.size(), img.imports.size(), img.needed.size(), img.pe.pdata_entries,
              img.relocations.size(), img.function_hints.size());
}

VI_TEST(pe_guest_dll_matches_live_loader) {
  HMODULE h = LoadLibraryA(VI_GUEST_DLL_PATH);
  VI_REQUIRE(h != nullptr);
  auto r = load_image_file(VI_GUEST_DLL_PATH);
  VI_REQUIRE(r.has_value());
  const uint64_t delta = reinterpret_cast<uint64_t>(h) - r->image_base;
  for (const char* n : kGuestExports) {
    const uint64_t live = reinterpret_cast<uint64_t>(GetProcAddress(h, n));
    VI_CHECK(live != 0);
    VI_CHECK_EQ(r->address_of(n).value_or(0) + delta, live);
  }
  FreeLibrary(h);
}

VI_TEST(pe_kernel32_from_disk) {
  const std::string path = system_dll("kernel32.dll");
  auto r = load_image_file(path);
  VI_REQUIRE(r.has_value());
  const Image& img = *r;
  VI_CHECK(img.format == ImageFormat::Pe64 && img.type == "dll");
  VI_CHECK(img.exports.size() > 1000);
  VI_CHECK(img.imports.size() > 100);
  VI_CHECK(img.pe.pdata_entries > 1000);
  VI_CHECK(img.pe.delay_import_descriptors >= 1);
  VI_CHECK(!img.relocations.empty());
  size_t forwarders = 0, named = 0, by_ordinal_imports = 0, delay = 0;
  for (const auto& e : img.exports) {
    if (!e.forwarder.empty()) {
      ++forwarders;
      VI_CHECK(e.forwarder.find('.') != std::string::npos);
    }
    named += !e.name.empty();
  }
  for (const auto& i : img.imports) {
    by_ordinal_imports += i.by_ordinal;
    delay += i.delay_load;
  }
  VI_CHECK(forwarders > 0);
  VI_CHECK(named > 1000);
  VI_CHECK(delay > 0);
  VI_CHECK(img.address_of("GetProcAddress").has_value() || [&] {
    for (const auto& e : img.exports)
      if (e.name == "GetProcAddress") return true;
    return false;
  }());

  // Cross-check every non-forwarded named export against the loader's view of the same file.
  HMODULE h = GetModuleHandleA("kernel32.dll");
  VI_REQUIRE(h != nullptr);
  const uint64_t delta = reinterpret_cast<uint64_t>(h) - img.image_base;
  size_t compared = 0, mismatched = 0;
  for (const auto& e : img.exports) {
    if (e.name.empty() || !e.forwarder.empty()) continue;
    const uint64_t live = reinterpret_cast<uint64_t>(GetProcAddress(h, e.name.c_str()));
    ++compared;
    if (live != e.addr + delta) {
      ++mismatched;
      if (mismatched < 5) std::printf("    mismatch: %s parsed=%llx live=%llx\n", e.name.c_str(),
                                      static_cast<unsigned long long>(e.addr + delta), static_cast<unsigned long long>(live));
    }
  }
  std::printf("    kernel32: %zu exports (%zu forwarders), %zu imports (%zu delay-load, %zu by ordinal), %u pdata "
              "(%u chained), %zu relocs; %zu exports cross-checked vs GetProcAddress, %zu mismatches\n",
              img.exports.size(), forwarders, img.imports.size(), delay, by_ordinal_imports, img.pe.pdata_entries,
              img.pe.pdata_chained, img.relocations.size(), compared, mismatched);
  VI_CHECK(compared > 500);
  VI_CHECK_EQ(mismatched, size_t{0});

  // .pdata function starts must all be executable and the CFG must be able to walk them.
  size_t pdata_hints = 0;
  for (const auto& hnt : img.function_hints)
    if (hnt.source == HintSource::Pdata) {
      ++pdata_hints;
      VI_CHECK(img.is_executable(hnt.addr));
    }
  VI_CHECK(pdata_hints + img.pe.pdata_chained == img.pe.pdata_entries);
}

VI_TEST(pe_rejects_wrong_identity) {
  auto good = read_file_bytes(VI_GUEST_DLL_PATH);
  VI_REQUIRE(good.has_value());
  const auto& base = *good;
  auto not_mz = base;
  not_mz[0] = 'Z';
  VI_CHECK(!parse_pe64(not_mz).has_value());
  IMAGE_DOS_HEADER dos{};
  std::memcpy(&dos, base.data(), sizeof dos);
  auto bad_lfanew = base;
  const LONG far_off = 0x7FFFFFF0;
  std::memcpy(bad_lfanew.data() + offsetof(IMAGE_DOS_HEADER, e_lfanew), &far_off, sizeof far_off);
  VI_CHECK(!parse_pe64(bad_lfanew).has_value());
  const size_t nt = static_cast<size_t>(dos.e_lfanew);
  auto pe32 = base;
  const WORD magic32 = IMAGE_NT_OPTIONAL_HDR32_MAGIC;
  std::memcpy(pe32.data() + nt + 4 + sizeof(IMAGE_FILE_HEADER), &magic32, 2);
  auto e = parse_pe64(pe32);
  VI_REQUIRE(!e.has_value());
  VI_CHECK(e.error().message.find("PE32+") != std::string::npos);
  auto arm = base;
  const WORD arm64 = IMAGE_FILE_MACHINE_ARM64;
  std::memcpy(arm.data() + nt + 4, &arm64, 2);
  VI_CHECK(!parse_pe64(arm).has_value());
  auto many = base;  // NumberOfSections pointing far past EOF
  const WORD n = 0xFFFF;
  std::memcpy(many.data() + nt + 4 + offsetof(IMAGE_FILE_HEADER, NumberOfSections), &n, 2);
  VI_CHECK(!parse_pe64(many).has_value());
}

// A relocation block whose SizeOfBlock reaches into a huge zero-filled VirtualSize tail must be bounded by
// the file-backed bytes (otherwise ~2^31 all-zero entries are walked for a ~10 KiB file).
VI_TEST(pe_huge_reloc_block_is_bounded_by_file_data) {
  auto good = read_file_bytes(VI_GUEST_DLL_PATH);
  VI_REQUIRE(good.has_value());
  auto t = *good;
  IMAGE_DOS_HEADER dos{};
  std::memcpy(&dos, t.data(), sizeof dos);
  const size_t nt = static_cast<size_t>(dos.e_lfanew);
  IMAGE_FILE_HEADER fh{};
  std::memcpy(&fh, t.data() + nt + 4, sizeof fh);
  const size_t opt = nt + 4 + sizeof(IMAGE_FILE_HEADER);
  IMAGE_OPTIONAL_HEADER64 oh{};
  std::memcpy(&oh, t.data() + opt, sizeof oh);
  const IMAGE_DATA_DIRECTORY rd = oh.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
  VI_REQUIRE(rd.VirtualAddress != 0 && rd.Size >= sizeof(IMAGE_BASE_RELOCATION));
  const size_t sec0 = opt + fh.SizeOfOptionalHeader;
  bool patched = false;
  for (WORD i = 0; i < fh.NumberOfSections; ++i) {
    const size_t so = sec0 + i * sizeof(IMAGE_SECTION_HEADER);
    IMAGE_SECTION_HEADER sh{};
    std::memcpy(&sh, t.data() + so, sizeof sh);
    if (rd.VirtualAddress < sh.VirtualAddress || rd.VirtualAddress >= sh.VirtualAddress + sh.SizeOfRawData) continue;
    // Section maps ~4 GiB (zero-filled past its raw data), directory and first block claim all of it.
    const DWORD huge = 0xFFFFF000u - (rd.VirtualAddress - sh.VirtualAddress);
    const DWORD vsize = 0xFFFFF000u;
    std::memcpy(t.data() + so + offsetof(IMAGE_SECTION_HEADER, Misc), &vsize, 4);
    const size_t dir_off = opt + offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory) +
                           IMAGE_DIRECTORY_ENTRY_BASERELOC * sizeof(IMAGE_DATA_DIRECTORY) + offsetof(IMAGE_DATA_DIRECTORY, Size);
    std::memcpy(t.data() + dir_off, &huge, 4);
    const size_t blk = sh.PointerToRawData + (rd.VirtualAddress - sh.VirtualAddress);
    std::memcpy(t.data() + blk + offsetof(IMAGE_BASE_RELOCATION, SizeOfBlock), &huge, 4);
    patched = true;
    break;
  }
  VI_REQUIRE(patched);
  auto r = parse_pe64(std::move(t));
  VI_REQUIRE(r.has_value());
  const bool warned = std::any_of(r->warnings.begin(), r->warnings.end(),
                                  [](const std::string& w) { return w.find("base relocation") != std::string::npos; });
  VI_CHECK(warned);
  VI_CHECK(r->relocations.size() <= good->size() / 2);  // never more entries than file bytes could hold
}

VI_TEST(pe_truncation_never_crashes) {
  auto good = read_file_bytes(VI_GUEST_DLL_PATH);
  VI_REQUIRE(good.has_value());
  const auto& base = *good;
  size_t ok = 0, err = 0;
  for (size_t len = 0; len < base.size(); len += (len < 0x600 ? 1 : 61)) {
    auto r = parse_image(std::vector<uint8_t>(base.begin(), base.begin() + static_cast<std::ptrdiff_t>(len)));
    if (r) {
      ++ok;
      if (ok % 3 == 1) exercise(*r);
    } else {
      ++err;
    }
  }
  std::printf("    truncations: %zu parsed, %zu rejected\n", ok, err);
  VI_CHECK(ok > 0 && err > 0);
}

VI_TEST(pe_random_corruption_never_crashes) {
  auto good = read_file_bytes(VI_GUEST_DLL_PATH);
  VI_REQUIRE(good.has_value());
  const auto& base = *good;
  uint64_t seed = 0xC0FFEE11;
  size_t ok = 0, err = 0, warned = 0;
  for (int it = 0; it < 3000; ++it) {
    auto t = base;
    const int flips = 1 + static_cast<int>(splitmix(seed) % 6);
    for (int f = 0; f < flips; ++f) {
      const size_t region = (splitmix(seed) % 3 == 0) ? t.size() : std::min<size_t>(t.size(), 0x400);
      t[static_cast<size_t>(splitmix(seed) % region)] = static_cast<uint8_t>(splitmix(seed));
    }
    auto r = parse_image(std::move(t));
    if (r) {
      ++ok;
      warned += !r->warnings.empty();
      if (it % 8 == 0) exercise(*r);  // downstream stages on a subset (they dominate run time)
    } else {
      ++err;
    }
  }
  std::printf("    corruptions: %zu parsed (%zu with warnings), %zu rejected\n", ok, warned, err);
  VI_CHECK(ok + err == 3000);
}
