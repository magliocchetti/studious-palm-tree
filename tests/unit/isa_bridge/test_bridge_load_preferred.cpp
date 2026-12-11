// test_bridge_load_preferred: the guest maps at its preferred base without relocation; imports resolve per policy
// (HLE registry, then the host allow-list, then a fail-loud stub whose exception names the DLL and the symbol);
// images the bridge does not support are refused with their reason.
#include <windows.h>

#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>

#include "bridge_test_util.h"
#include "seh_calls.h"

using namespace vi::isa_bridge;
namespace recomp = vi::recomp;

namespace {

struct MissingCall {
  int64_t (*fn)(int64_t);
};
void call_missing(void* p) { static_cast<MissingCall*>(p)->fn(7); }

using Qpc = int64_t (*)();
void call_qpc(void* p) { (*static_cast<Qpc*>(p))(); }

const ResolvedImport* find_import(const GuestModule& m, const char* name) {
  for (const auto& r : m.imports())
    if (r.name == name) return &r;
  return nullptr;
}

// Writes a copy of the guest with `edit` applied to its headers; returns its path.
std::filesystem::path edited_copy(const char* tag, const std::function<void(std::vector<uint8_t>&, size_t nt)>& edit) {
  auto bytes = recomp::read_file_bytes(bt::kGuest);
  if (!bytes) throw vi::test::Failure{};
  IMAGE_DOS_HEADER dos{};
  std::memcpy(&dos, bytes->data(), sizeof dos);
  edit(*bytes, static_cast<size_t>(dos.e_lfanew));
  const auto p = std::filesystem::temp_directory_path() /
                 ("vi_bridge_" + std::to_string(GetCurrentProcessId()) + "_" + tag + ".dll");
  std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(bytes->data()), static_cast<std::streamsize>(bytes->size()));
  return p;
}

size_t data_directory_offset(size_t nt, unsigned index) {
  return nt + 4 + sizeof(IMAGE_FILE_HEADER) + offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory) +
         index * sizeof(IMAGE_DATA_DIRECTORY);
}

}  // namespace

VI_TEST(bridge_loads_at_preferred_base_without_relocation) {
  const HleRegistry hle = bt::standard_hle();
  LoadOptions o = bt::standard_options(&hle);
  o.require_preferred_base = true;
  GuestModule m = bt::load_or_fail(o);
  auto file = recomp::load_image_file(bt::kGuest);
  VI_REQUIRE(file.has_value());
  VI_CHECK_EQ(m.preferred_base(), file->image_base);
  VI_CHECK_EQ(m.base(), file->image_base);
  VI_CHECK(m.at_preferred_base());
  VI_CHECK(!m.relocated());
  // No fix-up was applied: every relocated word in memory equals the file's.
  size_t relocs = 0;
  for (const auto& r : file->relocations) {
    if (r.type != IMAGE_REL_BASED_DIR64) continue;
    uint64_t want = 0;
    VI_REQUIRE(file->read(r.addr, &want, 8));
    VI_CHECK_EQ(*reinterpret_cast<const uint64_t*>(r.addr), want);
    ++relocs;
  }
  VI_CHECK(relocs >= 2);  // g_table
}

VI_TEST(bridge_imports_resolve_per_policy) {
  const HleRegistry hle = bt::standard_hle();
  GuestModule m = bt::load_or_fail(bt::standard_options(&hle));
  const HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
  const ResolvedImport* qpc = find_import(m, "QueryPerformanceCounter");
  const ResolvedImport* raise = find_import(m, "RaiseException");
  const ResolvedImport* cspec = find_import(m, "__C_specific_handler");
  const ResolvedImport* add = find_import(m, "hle_add");
  const ResolvedImport* missing = find_import(m, "hle_missing");
  VI_REQUIRE(qpc && raise && cspec && add && missing);
  VI_CHECK(qpc->binding == ImportBinding::Host);
  VI_CHECK_EQ(qpc->target, reinterpret_cast<uint64_t>(GetProcAddress(k32, "QueryPerformanceCounter")));
  VI_CHECK(raise->binding == ImportBinding::Host);
  VI_CHECK(cspec->binding == ImportBinding::Host);
  VI_CHECK_EQ(cspec->target,
              reinterpret_cast<uint64_t>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "__C_specific_handler")));
  VI_CHECK(add->binding == ImportBinding::Hle);
  VI_CHECK_EQ(add->target, reinterpret_cast<uint64_t>(&bt::hle_add_impl));
  VI_CHECK(missing->binding == ImportBinding::Stub);
  for (const auto& r : m.imports()) VI_CHECK_EQ(*reinterpret_cast<const uint64_t*>(r.slot), r.target);

  VI_CHECK_EQ(m.export_fn<int64_t (*)(int64_t, int64_t)>("g_hle_add")(40, 2), int64_t{42});
  MissingCall c{m.export_fn<int64_t (*)(int64_t)>("g_hle_missing")};
  const bt::SehResult r = bt::seh_call(&call_missing, &c);
  VI_CHECK_EQ(r.code, kUnresolvedImportException);
  VI_REQUIRE(r.nparams == 2);
  VI_CHECK_EQ(std::string(reinterpret_cast<const char*>(r.params[0])), missing->dll);
  VI_CHECK_EQ(std::string(reinterpret_cast<const char*>(r.params[1])), std::string("hle_missing"));
}

VI_TEST(bridge_unlisted_host_import_gets_a_stub) {
  LoadOptions o;  // no HLE registry, empty allow-list
  GuestModule m = bt::load_or_fail(o);
  for (const auto& r : m.imports()) VI_CHECK(r.binding == ImportBinding::Stub);
  Qpc qpc = m.export_fn<Qpc>("g_qpc");
  const bt::SehResult r = bt::seh_call(&call_qpc, &qpc);
  VI_CHECK_EQ(r.code, kUnresolvedImportException);
  VI_REQUIRE(r.nparams == 2);
  VI_CHECK_EQ(_stricmp(reinterpret_cast<const char*>(r.params[0]), "kernel32.dll"), 0);
  VI_CHECK_EQ(std::string(reinterpret_cast<const char*>(r.params[1])), std::string("QueryPerformanceCounter"));
}

VI_TEST(bridge_refuses_unsupported_images) {
  struct Case {
    const char* tag;
    std::function<void(std::vector<uint8_t>&, size_t)> edit;
    const char* reason;
  };
  const Case cases[] = {
      {"tls",
       [](std::vector<uint8_t>& b, size_t nt) {
         const IMAGE_DATA_DIRECTORY d{0x1000, sizeof(IMAGE_TLS_DIRECTORY64)};
         std::memcpy(b.data() + data_directory_offset(nt, IMAGE_DIRECTORY_ENTRY_TLS), &d, sizeof d);
       },
       "tls-unsupported"},
      {"tls-va",  // an address with a zero size still names a TLS directory
       [](std::vector<uint8_t>& b, size_t nt) {
         const IMAGE_DATA_DIRECTORY d{0x1000, 0};
         std::memcpy(b.data() + data_directory_offset(nt, IMAGE_DIRECTORY_ENTRY_TLS), &d, sizeof d);
       },
       "tls-unsupported"},
      {"delay",
       [](std::vector<uint8_t>& b, size_t nt) {
         const IMAGE_DATA_DIRECTORY d{0x1000, 64};
         std::memcpy(b.data() + data_directory_offset(nt, IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT), &d, sizeof d);
       },
       "delay-load"},
      {"wx",
       [](std::vector<uint8_t>& b, size_t nt) {
         IMAGE_FILE_HEADER fh{};
         std::memcpy(&fh, b.data() + nt + 4, sizeof fh);
         const size_t sec = nt + 4 + sizeof fh + fh.SizeOfOptionalHeader;
         for (WORD i = 0; i < fh.NumberOfSections; ++i) {
           IMAGE_SECTION_HEADER sh{};
           std::memcpy(&sh, b.data() + sec + i * sizeof sh, sizeof sh);
           if (sh.Characteristics & IMAGE_SCN_MEM_EXECUTE) sh.Characteristics |= IMAGE_SCN_MEM_WRITE;
           std::memcpy(b.data() + sec + i * sizeof sh, &sh, sizeof sh);
         }
       },
       "W^X"},
  };
  for (const auto& c : cases) {
    const auto path = edited_copy(c.tag, c.edit);
    auto m = GuestModule::load(path.string(), {});
    std::error_code ec;
    std::filesystem::remove(path, ec);
    VI_REQUIRE(!m.has_value());
    VI_CHECK(m.error().message.find(c.reason) != std::string::npos);
  }
  auto not_pe = GuestModule::load(std::string(VI_BRIDGE_GUEST_PATH) + ".missing", {});
  VI_CHECK(!not_pe.has_value());
}
