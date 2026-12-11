// test_bridge_load_relocated: with the preferred range taken, the guest is mapped elsewhere, every DIR64 fix-up is
// applied, and the bridged exports compute exactly what they compute at the preferred base. An image marked
// relocations-stripped is refused instead.
#include <windows.h>

#include <cstring>
#include <filesystem>
#include <fstream>

#include "bridge_test_util.h"
#include "seh_calls.h"
#include "vi/recomp/sse4a.h"

using namespace vi::isa_bridge;
namespace recomp = vi::recomp;

namespace {

struct RaiseCall {
  int (*fn)(uint32_t, int);
};
void call_raise(void* p) { static_cast<RaiseCall*>(p)->fn(0xE0005678, 3); }

// A copy of the guest whose COFF header says IMAGE_FILE_RELOCS_STRIPPED (what /FIXED produces).
std::filesystem::path relocs_stripped_copy() {
  auto bytes = recomp::read_file_bytes(bt::kGuest);
  if (!bytes) throw vi::test::Failure{};
  IMAGE_DOS_HEADER dos{};
  std::memcpy(&dos, bytes->data(), sizeof dos);
  IMAGE_FILE_HEADER fh{};
  const size_t at = static_cast<size_t>(dos.e_lfanew) + 4;
  std::memcpy(&fh, bytes->data() + at, sizeof fh);
  fh.Characteristics |= IMAGE_FILE_RELOCS_STRIPPED;
  std::memcpy(bytes->data() + at, &fh, sizeof fh);
  const auto p = std::filesystem::temp_directory_path() /
                 ("vi_bridge_" + std::to_string(GetCurrentProcessId()) + "_fixed.dll");
  std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(bytes->data()), static_cast<std::streamsize>(bytes->size()));
  return p;
}

}  // namespace

VI_TEST(bridge_relocates_when_the_preferred_base_is_taken) {
  auto file = recomp::load_image_file(bt::kGuest);
  VI_REQUIRE(file.has_value());
  const uint64_t preferred = file->image_base;
  // Occupy the preferred base first.
  void* blocker = VirtualAlloc(reinterpret_cast<void*>(preferred), 1 << 16, MEM_RESERVE, PAGE_NOACCESS);
  VI_REQUIRE(blocker == reinterpret_cast<void*>(preferred));

  const HleRegistry hle = bt::standard_hle();
  LoadOptions strict = bt::standard_options(&hle);
  strict.require_preferred_base = true;
  VI_CHECK(!GuestModule::load(bt::kGuest, strict).has_value());
  // IMAGE_FILE_RELOCS_STRIPPED: "must therefore be loaded at its preferred base address. If the base address is not
  // available, the loader reports an error" (Microsoft Learn, PE Format, Characteristics).
  const auto fixed = relocs_stripped_copy();
  auto fixed_load = GuestModule::load(fixed.string(), bt::standard_options(&hle));
  std::error_code ec;
  std::filesystem::remove(fixed, ec);
  VI_REQUIRE(!fixed_load.has_value());
  VI_CHECK(fixed_load.error().message.find("relocations stripped") != std::string::npos);

  GuestModule m = bt::load_or_fail(bt::standard_options(&hle));
  VI_CHECK(m.relocated());
  VI_CHECK(!m.at_preferred_base());
  VI_CHECK(m.base() != preferred);
  VI_CHECK_EQ(m.preferred_base(), preferred);
  VI_CHECK_EQ(m.image().image_base, m.base());

  // Every DIR64 word in memory = the file's word + delta.
  const uint64_t delta = m.base() - preferred;
  size_t relocs = 0;
  for (const auto& r : file->relocations) {
    if (r.type != IMAGE_REL_BASED_DIR64) continue;
    uint64_t in_file = 0;
    VI_REQUIRE(file->read(r.addr, &in_file, 8));
    VI_CHECK_EQ(*reinterpret_cast<const uint64_t*>(r.addr + delta), in_file + delta);
    ++relocs;
  }
  VI_CHECK(relocs >= 2);

  // Same results as at the preferred base (each compared with its model).
  using U2 = uint64_t (*)(uint64_t, uint64_t);
  const U2 dispatch = m.export_fn<U2>("g_dispatch");  // calls through the relocated pointer table
  bt::SplitMix64 g{0xB1D1FF10};
  for (int i = 0; i < 1000; ++i) {
    const uint64_t x = g.next();
    VI_CHECK_EQ(dispatch(0, x), recomp::sse4a::extrq({x, 0}, 12, 4).lo);
    VI_CHECK_EQ(dispatch(1, x), x + 1);
    alignas(16) float in[4];
    float out[4];
    for (float& f : in) f = bt::interesting_float(g);
    alignas(16) float want[4];
    _mm_store_ps(want, bt::model_rcp(_mm_load_ps(in), false));
    m.export_fn<void (*)(const float*, float*)>("g_rcp_ps")(in, out);
    for (int l = 0; l < 4; ++l) VI_CHECK_EQ(bt::bits(out[l]), bt::bits(want[l]));
  }
  VI_CHECK_EQ(m.export_fn<int64_t (*)(int64_t, int64_t)>("g_hle_add")(-5, 7), int64_t{2});
  // The function table follows the image: a raise unwinds across the relocated guest frames.
  RaiseCall c{m.export_fn<int (*)(uint32_t, int)>("g_raise_nested")};
  VI_CHECK_EQ(bt::seh_call(&call_raise, &c).code, 0xE0005678u);
  m.unload();
  VirtualFree(blocker, 0, MEM_RELEASE);
}
