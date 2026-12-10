// EMI metadata / measurement parsing on synthetic buffers. Every truncated buffer is placed so that it ends
// exactly at a PAGE_NOACCESS guard page: a single out-of-bounds read crashes the test instead of passing silently.
#include <windows.h>
#include <winioctl.h>
#include <emi.h>

#include <cmath>
#include <cstddef>
#include <cstring>
#include <cwchar>
#include <span>
#include <string>
#include <vector>

#include "vi/core/test.h"
#include "vi/telemetry/sources.h"

using namespace vi::telemetry;

namespace {

// Hand-written EMI_METADATA_V2 layout, cross-checked against the SDK header.
constexpr size_t kOffOem = 0, kOffModel = 32, kOffRev = 64, kOffCount = 66, kOffChannels = 68;
constexpr size_t kChanUnit = 0, kChanNameSize = 4, kChanName = 6;
static_assert(offsetof(EMI_METADATA_V2, HardwareOEM) == kOffOem);
static_assert(offsetof(EMI_METADATA_V2, HardwareModel) == kOffModel);
static_assert(offsetof(EMI_METADATA_V2, HardwareRevision) == kOffRev);
static_assert(offsetof(EMI_METADATA_V2, ChannelCount) == kOffCount);
static_assert(offsetof(EMI_METADATA_V2, Channels) == kOffChannels);
static_assert(offsetof(EMI_CHANNEL_V2, MeasurementUnit) == kChanUnit);
static_assert(offsetof(EMI_CHANNEL_V2, ChannelNameSize) == kChanNameSize);
static_assert(offsetof(EMI_CHANNEL_V2, ChannelName) == kChanName);
static_assert(sizeof(EMI_CHANNEL_MEASUREMENT_DATA) == 16);

void put16(std::vector<std::byte>& b, size_t off, uint16_t v) { std::memcpy(b.data() + off, &v, 2); }
void put32(std::vector<std::byte>& b, size_t off, uint32_t v) { std::memcpy(b.data() + off, &v, 4); }
void put64(std::vector<std::byte>& b, size_t off, uint64_t v) { std::memcpy(b.data() + off, &v, 8); }
void put_wide(std::vector<std::byte>& b, size_t off, const wchar_t* s, size_t max_chars) {
  for (size_t i = 0; s[i] && i < max_chars; ++i) put16(b, off + 2 * i, static_cast<uint16_t>(s[i]));
}

struct Chan {
  const wchar_t* name;
  uint32_t unit;
};

// Name size includes the terminating NUL, as the device reports it.
std::vector<std::byte> metadata(const std::vector<Chan>& chans, uint16_t declared_count) {
  std::vector<std::byte> b(kOffChannels);
  put_wide(b, kOffOem, L"Microsoft", 16);
  put_wide(b, kOffModel, L"PPM", 16);
  put16(b, kOffRev, 1);
  put16(b, kOffCount, declared_count);
  for (const auto& c : chans) {
    const size_t at = b.size();
    const size_t name_bytes = (std::wcslen(c.name) + 1) * 2;
    b.resize(at + kChanName + name_bytes);
    put32(b, at + kChanUnit, c.unit);
    put16(b, at + kChanNameSize, static_cast<uint16_t>(name_bytes));
    put_wide(b, at + kChanName, c.name, name_bytes / 2);
  }
  return b;
}

const std::vector<Chan> kRapl = {{L"RAPL_Package0_PKG", 0}, {L"RAPL_Package0_DRAM", 0}, {L"RAPL_Package0_PP0", 0},
                                 {L"RAPL_Package0_PP1", 0}};

// Two pages: the second is PAGE_NOACCESS. Data is copied so that it ends at the guard page.
class GuardedBuffer {
 public:
  GuardedBuffer() {
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    page_ = si.dwPageSize;
    base_ = static_cast<std::byte*>(VirtualAlloc(nullptr, 2 * page_, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    DWORD old = 0;
    ok_ = base_ && VirtualProtect(base_ + page_, page_, PAGE_NOACCESS, &old);
  }
  ~GuardedBuffer() {
    if (base_) VirtualFree(base_, 0, MEM_RELEASE);
  }
  bool ok() const { return ok_; }
  std::span<const std::byte> place(const std::vector<std::byte>& src, size_t len) {
    std::byte* dst = base_ + page_ - len;
    if (len) std::memcpy(dst, src.data(), len);
    return {dst, len};
  }

 private:
  std::byte* base_ = nullptr;
  size_t page_ = 0;
  bool ok_ = false;
};

}  // namespace

VI_TEST(emi_parse_four_rapl_channels) {
  const auto buf = metadata(kRapl, 4);
  GuardedBuffer g;
  VI_REQUIRE(g.ok());
  const auto md = emi::parse_metadata_v2(g.place(buf, buf.size()));
  VI_REQUIRE(md.has_value());
  VI_CHECK_EQ(md->oem, std::string("Microsoft"));
  VI_CHECK_EQ(md->model, std::string("PPM"));
  VI_CHECK_EQ(md->revision, 1);
  VI_REQUIRE(md->channels.size() == 4);
  VI_CHECK_EQ(md->channels[0].name, std::string("RAPL_Package0_PKG"));
  VI_CHECK_EQ(md->channels[1].name, std::string("RAPL_Package0_DRAM"));
  VI_CHECK_EQ(md->channels[2].name, std::string("RAPL_Package0_PP0"));
  VI_CHECK_EQ(md->channels[3].name, std::string(emi::kRaplPp1));
  for (const auto& c : md->channels) VI_CHECK_EQ(c.unit, static_cast<uint32_t>(EmiMeasurementUnitPicowattHours));
}

VI_TEST(emi_parse_every_truncation_is_rejected_without_oob_reads) {
  const auto buf = metadata(kRapl, 4);
  GuardedBuffer g;
  VI_REQUIRE(g.ok());
  for (size_t len = 0; len < buf.size(); ++len) {
    const auto md = emi::parse_metadata_v2(g.place(buf, len));
    if (md.has_value())
      vi::test::report_failure(__FILE__, __LINE__, "truncated length " + std::to_string(len) + " parsed");
  }
  // The full buffer still parses from the guarded position (the walk stops exactly at the end).
  VI_CHECK(emi::parse_metadata_v2(g.place(buf, buf.size())).has_value());
}

VI_TEST(emi_parse_rejects_inconsistent_metadata) {
  GuardedBuffer g;
  VI_REQUIRE(g.ok());
  // Declares 5 channels but carries 4.
  auto over = metadata(kRapl, 5);
  VI_CHECK(!emi::parse_metadata_v2(g.place(over, over.size())).has_value());
  // Odd ChannelNameSize (not a whole number of UTF-16 code units).
  auto odd = metadata({{L"X", 0}}, 1);
  put16(odd, kOffChannels + kChanNameSize, 3);
  odd.resize(kOffChannels + kChanName + 3);
  VI_CHECK(!emi::parse_metadata_v2(g.place(odd, odd.size())).has_value());
  // A name size that runs past the end of the buffer.
  auto big = metadata({{L"RAPL_Package0_PKG", 0}}, 1);
  put16(big, kOffChannels + kChanNameSize, 0xFFFE);
  VI_CHECK(!emi::parse_metadata_v2(g.place(big, big.size())).has_value());
  // Zero channels is well-formed (the source then reports itself unavailable).
  const auto none = metadata({}, 0);
  const auto md = emi::parse_metadata_v2(g.place(none, none.size()));
  VI_REQUIRE(md.has_value());
  VI_CHECK(md->channels.empty());
  // Units other than picowatt-hours are reported as such (the source excludes them).
  const auto other = metadata({{L"RAPL_Package0_PKG", 7}}, 1);
  const auto mo = emi::parse_metadata_v2(g.place(other, other.size()));
  VI_REQUIRE(mo.has_value());
  VI_CHECK_EQ(mo->channels[0].unit, 7u);
}

VI_TEST(emi_measurement_parse_and_truncation) {
  std::vector<std::byte> m(4 * 16);
  for (uint64_t i = 0; i < 4; ++i) {
    put64(m, i * 16 + 0, 1'000'000'000'000ull * (i + 1) + 7);  // AbsoluteEnergy (pWh)
    put64(m, i * 16 + 8, 123'456'789ull + i);                  // AbsoluteTime (100 ns)
  }
  GuardedBuffer g;
  VI_REQUIRE(g.ok());
  const auto r = emi::parse_measurement_v2(g.place(m, m.size()), 4);
  VI_REQUIRE(r.has_value());
  VI_REQUIRE(r->size() == 4);
  VI_CHECK_EQ((*r)[2].energy_pwh, 3'000'000'000'007ull);
  VI_CHECK_EQ((*r)[3].time_100ns, 123'456'792ull);
  for (size_t len = 0; len < m.size(); ++len) VI_CHECK(!emi::parse_measurement_v2(g.place(m, len), 4).has_value());
  VI_CHECK(!emi::parse_measurement_v2(g.place(m, m.size()), 0).has_value());
}

VI_TEST(emi_watts_formula) {
  // 1e9 pWh = 3.6 J over 1e7 x 100 ns = 1 s -> 3.6 W.
  const double w = emi::watts(1e9, 1e7);
  VI_CHECK(std::fabs(w - 3.6) <= 3.6 * 1e-15);
  VI_CHECK(std::isnan(emi::watts(1e9, 0)));
}
