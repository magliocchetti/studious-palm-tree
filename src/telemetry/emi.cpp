// EmiSource: Energy Meter Interface (RAPL package / core / graphics-plane / DRAM energy), unelevated.
//
// Interface: Windows SDK 10.0.28000.0 shared/emi.h:33-120 (GUID_DEVICE_ENERGY_METER, IOCTL_EMI_GET_VERSION /
// _METADATA_SIZE / _METADATA / _MEASUREMENT, which are CTL_CODE(..., FILE_READ_ACCESS) and therefore need only a
// GENERIC_READ handle). Measured on this machine (research): one device "Microsoft PPM" rev 1, EMI_VERSION_V2,
// 4 channels in picowatt-hours named RAPL_Package0_{PKG,DRAM,PP0,PP1}; ~10 us per call, ~1.2 ms counter
// granularity. Channels are selected by NAME, never by index.
#include <windows.h>
#include <winioctl.h>
#include <setupapi.h>
#include <initguid.h>
#include <emi.h>

#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

#include "internal.h"
#include "vi/core/timer.h"
#include "vi/core/win.h"
#include "vi/telemetry/sources.h"

namespace vi::telemetry {
namespace emi {

namespace {

template <class T>
T load(std::span<const std::byte> buf, size_t off) {
  T v{};
  std::memcpy(&v, buf.data() + off, sizeof(T));
  return v;
}

// UTF-16LE code units [off, off + bytes) up to the first NUL, as UTF-8. Caller guarantees the range is in bounds.
std::string load_wide(std::span<const std::byte> buf, size_t off, size_t bytes) {
  std::wstring w;
  for (size_t i = 0; i + sizeof(wchar_t) <= bytes; i += sizeof(wchar_t)) {
    wchar_t c{};
    std::memcpy(&c, buf.data() + off + i, sizeof c);
    if (c == L'\0') break;
    w.push_back(c);
  }
  return to_utf8(w);
}

}  // namespace

std::expected<Metadata, std::string> parse_metadata_v2(std::span<const std::byte> buf) {
  constexpr size_t kHeader = offsetof(EMI_METADATA_V2, Channels);
  constexpr size_t kNameOff = offsetof(EMI_CHANNEL_V2, ChannelName);
  if (buf.size() < kHeader)
    return std::unexpected("EMI metadata truncated: " + std::to_string(buf.size()) + " bytes < header " +
                           std::to_string(kHeader));
  Metadata md;
  md.oem = load_wide(buf, offsetof(EMI_METADATA_V2, HardwareOEM), sizeof(EMI_METADATA_V2::HardwareOEM));
  md.model = load_wide(buf, offsetof(EMI_METADATA_V2, HardwareModel), sizeof(EMI_METADATA_V2::HardwareModel));
  md.revision = load<USHORT>(buf, offsetof(EMI_METADATA_V2, HardwareRevision));
  const USHORT count = load<USHORT>(buf, offsetof(EMI_METADATA_V2, ChannelCount));
  size_t pos = kHeader;
  for (USHORT i = 0; i < count; ++i) {
    if (buf.size() - pos < kNameOff)
      return std::unexpected("EMI metadata truncated in the header of channel " + std::to_string(i));
    const auto unit = load<EMI_MEASUREMENT_UNIT>(buf, pos + offsetof(EMI_CHANNEL_V2, MeasurementUnit));
    const USHORT name_bytes = load<USHORT>(buf, pos + offsetof(EMI_CHANNEL_V2, ChannelNameSize));
    if (name_bytes % sizeof(WCHAR) != 0)
      return std::unexpected("EMI channel " + std::to_string(i) + " has an odd ChannelNameSize");
    if (buf.size() - pos - kNameOff < name_bytes)
      return std::unexpected("EMI metadata truncated in the name of channel " + std::to_string(i));
    ChannelMeta ch;
    ch.unit = static_cast<uint32_t>(unit);
    ch.name = load_wide(buf, pos + kNameOff, name_bytes);
    md.channels.push_back(std::move(ch));
    // EMI_CHANNEL_V2_NEXT_CHANNEL: (PUCHAR)channel + EMI_CHANNEL_V2_LENGTH(ChannelNameSize).
    pos += kNameOff + name_bytes;
  }
  return md;
}

std::expected<std::vector<Reading>, std::string> parse_measurement_v2(std::span<const std::byte> buf,
                                                                      size_t channel_count) {
  constexpr size_t kEach = sizeof(EMI_CHANNEL_MEASUREMENT_DATA);
  static_assert(offsetof(EMI_MEASUREMENT_DATA_V2, ChannelData) == 0);
  if (channel_count == 0 || buf.size() / kEach < channel_count)
    return std::unexpected("EMI measurement buffer holds " + std::to_string(buf.size()) + " bytes, " +
                           std::to_string(channel_count * kEach) + " needed");
  std::vector<Reading> out(channel_count);
  for (size_t i = 0; i < channel_count; ++i) {
    const size_t off = i * kEach;
    out[i].energy_pwh = load<ULONGLONG>(buf, off + offsetof(EMI_CHANNEL_MEASUREMENT_DATA, AbsoluteEnergy));
    out[i].time_100ns = load<ULONGLONG>(buf, off + offsetof(EMI_CHANNEL_MEASUREMENT_DATA, AbsoluteTime));
  }
  return out;
}

double watts(double d_energy_pwh, double d_time_100ns) {
  if (!(d_time_100ns > 0)) return kNaN;
  return d_energy_pwh * kJoulesPerPwh / (d_time_100ns * kSecondsPer100ns);
}

}  // namespace emi

namespace {

struct EmiDevice {
  UniqueHandle handle;
  std::string path;
  emi::Metadata md;
  std::vector<int> slot;  // device channel -> selected channel index (-1: not recorded)
  std::vector<std::byte> buf;
};

bool ioctl_out(HANDLE h, DWORD code, void* out, DWORD out_size, DWORD& returned) {
  returned = 0;
  return DeviceIoControl(h, code, nullptr, 0, out, out_size, &returned, nullptr) != FALSE;
}

class EmiSource final : public Source {
 public:
  ~EmiSource() override { close(); }
  SourceKind kind() const override { return SourceKind::Emi; }

  SourceInfo open() override {
    SourceInfo info;
    info.kind = SourceKind::Emi;
    info.meta = json::Value::object();
    json::Value devices_json = json::Value::array();  // shares its container with meta (json.h aliasing)
    info.meta["devices"] = devices_json;
    json::Value excluded = json::Value::array();  // shares its container with meta (json.h aliasing)
    info.meta["excluded_channels"] = excluded;

    HDEVINFO set = SetupDiGetClassDevsW(&GUID_DEVICE_ENERGY_METER, nullptr, nullptr,
                                        DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) {
      info.reason = "SetupDiGetClassDevsW(GUID_DEVICE_ENERGY_METER) failed: " + win32_error_string(GetLastError());
      return info;
    }
    std::string last_error;
    for (DWORD idx = 0;; ++idx) {
      SP_DEVICE_INTERFACE_DATA ifd{};
      ifd.cbSize = sizeof ifd;
      if (!SetupDiEnumDeviceInterfaces(set, nullptr, &GUID_DEVICE_ENERGY_METER, idx, &ifd)) break;
      DWORD need = 0;
      SetupDiGetDeviceInterfaceDetailW(set, &ifd, nullptr, 0, &need, nullptr);
      if (need < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) continue;
      // DWORD-aligned storage for the variable-length detail structure.
      std::vector<DWORD> storage((need + sizeof(DWORD) - 1) / sizeof(DWORD));
      auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(storage.data());
      detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
      if (!SetupDiGetDeviceInterfaceDetailW(set, &ifd, detail, need, nullptr, nullptr)) continue;
      const std::wstring wpath = detail->DevicePath;
      auto dev = open_device(wpath, last_error);
      if (!dev) continue;
      json::Value dj = json::Value::object();
      dj["path"] = dev->path;
      dj["oem"] = dev->md.oem;
      dj["model"] = dev->md.model;
      dj["revision"] = static_cast<uint64_t>(dev->md.revision);
      auto& chans = dj["channels"] = json::Value::array();
      dev->slot.assign(dev->md.channels.size(), -1);
      for (size_t c = 0; c < dev->md.channels.size(); ++c) {
        const auto& ch = dev->md.channels[c];
        json::Value cj = json::Value::object();
        cj["name"] = ch.name;
        cj["unit"] = static_cast<uint64_t>(ch.unit);
        chans.push(cj);
        bool duplicate = false;
        for (const auto& n : names_) duplicate = duplicate || n == ch.name;
        if (ch.unit != static_cast<uint32_t>(EmiMeasurementUnitPicowattHours) || ch.name.empty() || duplicate) {
          excluded.push(ch.name.empty() ? std::string("<unnamed>") : ch.name);
          continue;
        }
        dev->slot[c] = static_cast<int>(names_.size());
        names_.push_back(ch.name);
      }
      devices_json.push(dj);
      devs_.push_back(std::move(*dev));
    }
    SetupDiDestroyDeviceInfoList(set);

    if (names_.empty()) {
      info.reason = devs_.empty() ? (last_error.empty() ? "no EMI device (GUID_DEVICE_ENERGY_METER) present"
                                                        : "no usable EMI v2 device: " + last_error)
                                  : "EMI devices report no picowatt-hour channel";
      close();
      return info;
    }
    // Base energies from a first measurement: stored values are AbsoluteEnergy - base, which keeps every value of
    // a session exactly representable as a double (2^53 pWh is ~25 days at 15 W) while staying a raw counter.
    base_.assign(names_.size(), 0);
    std::vector<emi::Reading> first;
    if (!measure(first)) {
      info.reason = "IOCTL_EMI_GET_MEASUREMENT failed: " + last_measure_error_;
      close();
      return info;
    }
    for (size_t i = 0; i < names_.size(); ++i) base_[i] = first[i].energy_pwh;
    json::Value bases = json::Value::object();  // shares its container with meta (json.h aliasing)
    info.meta["energy_base_pwh"] = bases;
    for (size_t i = 0; i < names_.size(); ++i) {
      info.channels.push_back(names_[i] + emi::kEnergySuffix);
      info.channels.push_back(names_[i] + emi::kTimeSuffix);
      bases[names_[i]] = base_[i];
    }
    json::Value found = json::Value::array();  // shares its container with meta (json.h aliasing)
    info.meta["rapl_channels_found"] = found;
    json::Value missing = json::Value::array();  // shares its container with meta (json.h aliasing)
    info.meta["rapl_channels_missing"] = missing;
    for (const char* want : {emi::kRaplPkg, emi::kRaplPp0, emi::kRaplPp1, emi::kRaplDram}) {
      bool have = false;
      for (const auto& n : names_) have = have || n == want;
      (have ? found : missing).push(want);
    }
    const auto& d0 = devs_.front().md;
    info.version = "EMI v2; " + d0.oem + " " + d0.model + " rev " + std::to_string(d0.revision) + "; " +
                   std::to_string(devs_.size()) + " device(s), " + std::to_string(names_.size()) + " channel(s)";
    info.available = true;
    return info;
  }

  bool sample(RawSample& out) override {
    std::vector<emi::Reading> r;
    const int64_t q0 = qpc_now();
    if (!measure(r)) return false;
    const int64_t q1 = qpc_now();
    out.kind = SourceKind::Emi;
    out.qpc = q0 + (q1 - q0) / 2;
    out.values.resize(names_.size() * 2);
    for (size_t i = 0; i < names_.size(); ++i) {
      // Signed difference: a counter reset shows as a negative value instead of wrapping.
      out.values[2 * i] = static_cast<double>(static_cast<int64_t>(r[i].energy_pwh - base_[i]));
      out.values[2 * i + 1] = static_cast<double>(r[i].time_100ns);
    }
    out.source_time_s = static_cast<double>(r[0].time_100ns) * emi::kSecondsPer100ns;
    return true;
  }

  void close() override {
    devs_.clear();
    names_.clear();
    base_.clear();
  }

 private:
  std::optional<EmiDevice> open_device(const std::wstring& wpath, std::string& err) {
    EmiDevice d;
    d.path = to_utf8(wpath);
    d.handle.reset(CreateFileW(wpath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                               0, nullptr));
    if (!d.handle) {
      err = "CreateFileW: " + win32_error_string(GetLastError());
      return std::nullopt;
    }
    DWORD ret = 0;
    EMI_VERSION ver{};
    if (!ioctl_out(d.handle.get(), IOCTL_EMI_GET_VERSION, &ver, sizeof ver, ret) || ret < sizeof ver) {
      err = "IOCTL_EMI_GET_VERSION: " + win32_error_string(GetLastError());
      return std::nullopt;
    }
    if (ver.EmiVersion != EMI_VERSION_V2) {
      err = "EMI version " + std::to_string(ver.EmiVersion) + " (EMI_VERSION_V2 required)";
      return std::nullopt;
    }
    EMI_METADATA_SIZE msz{};
    if (!ioctl_out(d.handle.get(), IOCTL_EMI_GET_METADATA_SIZE, &msz, sizeof msz, ret) || ret < sizeof msz ||
        msz.MetadataSize == 0 || msz.MetadataSize > (1u << 20)) {
      err = "IOCTL_EMI_GET_METADATA_SIZE failed or out of range";
      return std::nullopt;
    }
    std::vector<std::byte> mbuf(msz.MetadataSize);
    if (!ioctl_out(d.handle.get(), IOCTL_EMI_GET_METADATA, mbuf.data(), msz.MetadataSize, ret)) {
      err = "IOCTL_EMI_GET_METADATA: " + win32_error_string(GetLastError());
      return std::nullopt;
    }
    auto md = emi::parse_metadata_v2(std::span<const std::byte>(mbuf.data(), ret));
    if (!md) {
      err = md.error();
      return std::nullopt;
    }
    d.md = std::move(*md);
    if (d.md.channels.empty()) {
      err = "EMI device reports 0 channels";
      return std::nullopt;
    }
    d.buf.resize(d.md.channels.size() * sizeof(EMI_CHANNEL_MEASUREMENT_DATA));
    return d;
  }

  // One IOCTL_EMI_GET_MEASUREMENT per device; readings in selected-channel order.
  bool measure(std::vector<emi::Reading>& out) {
    out.assign(names_.size(), emi::Reading{});
    for (auto& d : devs_) {
      DWORD ret = 0;
      if (!ioctl_out(d.handle.get(), IOCTL_EMI_GET_MEASUREMENT, d.buf.data(), static_cast<DWORD>(d.buf.size()), ret)) {
        last_measure_error_ = win32_error_string(GetLastError());
        return false;
      }
      auto r = emi::parse_measurement_v2(std::span<const std::byte>(d.buf.data(), ret), d.md.channels.size());
      if (!r) {
        last_measure_error_ = r.error();
        return false;
      }
      for (size_t c = 0; c < d.slot.size(); ++c)
        if (d.slot[c] >= 0) out[static_cast<size_t>(d.slot[c])] = (*r)[c];
    }
    return true;
  }

  std::vector<EmiDevice> devs_;
  std::vector<std::string> names_;
  std::vector<uint64_t> base_;
  std::string last_measure_error_;
};

}  // namespace

std::unique_ptr<Source> make_emi_source() { return std::make_unique<EmiSource>(); }

}  // namespace vi::telemetry
