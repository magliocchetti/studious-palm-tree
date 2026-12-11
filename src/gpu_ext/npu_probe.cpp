#include "vi/gpu_ext/npu_probe.h"

#include <windows.h>
// DXCore GUIDs (DXCORE_ADAPTER_ATTRIBUTE_*, DXCORE_HARDWARE_TYPE_ATTRIBUTE_*, IID_IDXCore*) are defined
// in dxguid.lib (verified with dumpbin -linkermember), so no INITGUID here.
#include <dxcore.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "vi/core/log.h"
#include "win_util.h"

namespace vi::gpu_ext {
namespace {

using Microsoft::WRL::ComPtr;

constexpr uint32_t kIntelVendorId = 0x8086;  // PCI vendor ID

struct AttrDesc {
  const GUID* guid;
  const char* name;
};
// Every attribute GUID declared in dxcore_interface.h (SDK 10.0.28000).
const AttrDesc kAttrs[] = {
    {&DXCORE_ADAPTER_ATTRIBUTE_D3D11_GRAPHICS, "D3D11_GRAPHICS"},
    {&DXCORE_ADAPTER_ATTRIBUTE_D3D12_GRAPHICS, "D3D12_GRAPHICS"},
    {&DXCORE_ADAPTER_ATTRIBUTE_D3D12_CORE_COMPUTE, "D3D12_CORE_COMPUTE"},
    {&DXCORE_ADAPTER_ATTRIBUTE_D3D12_GENERIC_ML, "D3D12_GENERIC_ML"},
    {&DXCORE_ADAPTER_ATTRIBUTE_D3D12_GENERIC_MEDIA, "D3D12_GENERIC_MEDIA"},
    {&DXCORE_HARDWARE_TYPE_ATTRIBUTE_GPU, "HARDWARE_TYPE_GPU"},
    {&DXCORE_HARDWARE_TYPE_ATTRIBUTE_COMPUTE_ACCELERATOR, "HARDWARE_TYPE_COMPUTE_ACCELERATOR"},
    {&DXCORE_HARDWARE_TYPE_ATTRIBUTE_NPU, "HARDWARE_TYPE_NPU"},
    {&DXCORE_HARDWARE_TYPE_ATTRIBUTE_MEDIA_ACCELERATOR, "HARDWARE_TYPE_MEDIA_ACCELERATOR"},
};
// The adapter lists requested by the probe (one CreateAdapterList per attribute).
const AttrDesc kListAttrs[] = {
    {&DXCORE_ADAPTER_ATTRIBUTE_D3D12_GENERIC_ML, "D3D12_GENERIC_ML"},
    {&DXCORE_ADAPTER_ATTRIBUTE_D3D12_CORE_COMPUTE, "D3D12_CORE_COMPUTE"},
    {&DXCORE_ADAPTER_ATTRIBUTE_D3D12_GRAPHICS, "D3D12_GRAPHICS"},
};

// Fixed-size property read; refuses the read unless the runtime reports exactly sizeof(T) bytes.
template <class T>
std::optional<T> prop(IDXCoreAdapter* a, DXCoreAdapterProperty p) {
  if (!a->IsPropertySupported(p)) return std::nullopt;
  size_t sz = 0;
  if (FAILED(a->GetPropertySize(p, &sz)) || sz != sizeof(T)) return std::nullopt;
  T v{};
  if (FAILED(a->GetProperty(p, sizeof(T), &v))) return std::nullopt;
  return v;
}

// bool properties: documented as C++ bool (1 byte); accept a 4-byte BOOL too, never read past the buffer.
std::optional<bool> prop_bool(IDXCoreAdapter* a, DXCoreAdapterProperty p) {
  if (!a->IsPropertySupported(p)) return std::nullopt;
  size_t sz = 0;
  if (FAILED(a->GetPropertySize(p, &sz)) || (sz != 1 && sz != 4)) return std::nullopt;
  uint8_t buf[4] = {};
  if (FAILED(a->GetProperty(p, sz, buf))) return std::nullopt;
  return (buf[0] | buf[1] | buf[2] | buf[3]) != 0;
}

std::optional<std::string> prop_string(IDXCoreAdapter* a, DXCoreAdapterProperty p) {
  if (!a->IsPropertySupported(p)) return std::nullopt;
  size_t sz = 0;
  if (FAILED(a->GetPropertySize(p, &sz)) || sz == 0 || sz > 64 * 1024) return std::nullopt;
  std::vector<char> buf(sz, '\0');
  if (FAILED(a->GetProperty(p, sz, buf.data()))) return std::nullopt;
  return std::string(buf.data(), strnlen(buf.data(), sz));  // bounded: no reliance on the terminator
}

uint64_t luid_key(const LUID& l) {
  return (static_cast<uint64_t>(static_cast<uint32_t>(l.HighPart)) << 32) | l.LowPart;
}

std::string luid_string(const LUID& l) {
  char buf[40];
  std::snprintf(buf, sizeof buf, "%08lX:%08lX", static_cast<unsigned long>(l.HighPart),
                static_cast<unsigned long>(l.LowPart));
  return buf;
}

std::string hex16(uint32_t v) {
  char buf[16];
  std::snprintf(buf, sizeof buf, "0x%04X", v);
  return buf;
}

// Driver version is packed 16.16.16.16 (same layout as LARGE_INTEGER UMD version in DXGI).
std::string driver_version_string(uint64_t v) {
  char buf[48];
  std::snprintf(buf, sizeof buf, "%u.%u.%u.%u", static_cast<unsigned>((v >> 48) & 0xFFFF),
                static_cast<unsigned>((v >> 32) & 0xFFFF), static_cast<unsigned>((v >> 16) & 0xFFFF),
                static_cast<unsigned>(v & 0xFFFF));
  return buf;
}

json::Value budget_json(IDXCoreAdapter* a, DXCoreSegmentGroup g) {
  if (!a->IsQueryStateSupported(DXCoreAdapterState::AdapterMemoryBudget)) return nullptr;
  DXCoreAdapterMemoryBudgetNodeSegmentGroup in{};
  in.nodeIndex = 0;
  in.segmentGroup = g;
  DXCoreAdapterMemoryBudget out{};
  if (FAILED(a->QueryState(DXCoreAdapterState::AdapterMemoryBudget, &in, &out))) return nullptr;
  json::Value v;
  v["budget"] = out.budget;
  v["current_usage"] = out.currentUsage;
  v["available_for_reservation"] = out.availableForReservation;
  v["current_reservation"] = out.currentReservation;
  return v;
}

struct AdapterEntry {
  ComPtr<IDXCoreAdapter> adapter;
  LUID luid{};
  std::vector<std::string> in_lists;
};

}  // namespace

json::Value probe_npu() {
  json::Value out;
  ComPtr<IDXCoreAdapterFactory> factory;
  HRESULT hr = DXCoreCreateAdapterFactory(IID_PPV_ARGS(&factory));
  out["factory"] = SUCCEEDED(hr) ? "ok" : detail::hr_string(hr);
  out["factory_created"] = SUCCEEDED(hr);
  out["npu_found"] = false;
  out["npu"] = nullptr;
  if (FAILED(hr)) return out;

  std::vector<AdapterEntry> unique;  // insertion-ordered, deduplicated by InstanceLuid
  auto add_adapter = [&](ComPtr<IDXCoreAdapter> a, const char* list_name) -> std::string {
    const auto luid = prop<LUID>(a.Get(), DXCoreAdapterProperty::InstanceLuid);
    if (!luid) return "?";
    for (auto& e : unique)
      if (luid_key(e.luid) == luid_key(*luid)) {
        e.in_lists.emplace_back(list_name);
        return luid_string(*luid);
      }
    unique.push_back({std::move(a), *luid, {list_name}});
    return luid_string(*luid);
  };

  json::Value lists;
  for (const AttrDesc& ad : kListAttrs) {
    json::Value lj;
    ComPtr<IDXCoreAdapterList> list;
    hr = factory->CreateAdapterList(1, ad.guid, IID_PPV_ARGS(&list));
    if (FAILED(hr)) {
      lj["error"] = detail::hr_string(hr);
      lists[ad.name] = std::move(lj);
      continue;
    }
    const uint32_t n = list->GetAdapterCount();
    lj["count"] = n;
    json::Value luids = json::Value::array();
    for (uint32_t i = 0; i < n; ++i) {
      ComPtr<IDXCoreAdapter> a;
      if (SUCCEEDED(list->GetAdapter(i, IID_PPV_ARGS(&a)))) luids.push(add_adapter(std::move(a), ad.name));
    }
    lj["luids"] = std::move(luids);
    lists[ad.name] = std::move(lj);
  }
  out["lists"] = std::move(lists);

  // Workload-based enumeration (IDXCoreAdapterFactory1, newer DXCore): ML workload on NPU-type hardware.
  {
    json::Value wj;
    ComPtr<IDXCoreAdapterFactory1> f1;
    hr = factory.As(&f1);
    if (FAILED(hr)) {
      wj["available"] = false;
      wj["error"] = detail::hr_string(hr);
    } else {
      wj["available"] = true;
      ComPtr<IDXCoreAdapterList> list;
      hr = f1->CreateAdapterListByWorkload(DXCoreWorkload::MachineLearning, DXCoreRuntimeFilterFlags::D3D12,
                                           DXCoreHardwareTypeFilterFlags::NPU, IID_PPV_ARGS(&list));
      if (FAILED(hr)) {
        wj["error"] = detail::hr_string(hr);
      } else {
        const uint32_t n = list->GetAdapterCount();
        wj["count"] = n;
        json::Value luids = json::Value::array();
        for (uint32_t i = 0; i < n; ++i) {
          ComPtr<IDXCoreAdapter> a;
          if (SUCCEEDED(list->GetAdapter(i, IID_PPV_ARGS(&a))))
            luids.push(add_adapter(std::move(a), "WORKLOAD_ML_D3D12_NPU"));
        }
        wj["luids"] = std::move(luids);
      }
    }
    out["workload_ml_npu"] = std::move(wj);
  }

  json::Value adapters = json::Value::array();
  for (const AdapterEntry& e : unique) {
    IDXCoreAdapter* a = e.adapter.Get();
    json::Value aj;
    aj["luid"] = luid_string(e.luid);
    json::Value in = json::Value::array();
    for (const auto& s : e.in_lists) in.push(s);
    aj["in_lists"] = std::move(in);
    const auto desc = prop_string(a, DXCoreAdapterProperty::DriverDescription);
    aj["driver_description"] = desc ? json::Value(*desc) : json::Value(nullptr);
    uint32_t vendor = 0;
    if (const auto parts = prop<DXCoreHardwareIDParts>(a, DXCoreAdapterProperty::HardwareIDParts)) {
      json::Value h;
      h["vendor_id"] = hex16(parts->vendorID);
      h["device_id"] = hex16(parts->deviceID);
      h["subsystem_id"] = hex16(parts->subSystemID);
      h["subvendor_id"] = hex16(parts->subVendorID);
      h["revision_id"] = parts->revisionID;
      aj["hardware_id_parts"] = std::move(h);
      vendor = parts->vendorID;
    }
    if (const auto hid = prop<DXCoreHardwareID>(a, DXCoreAdapterProperty::HardwareID)) {
      json::Value h;
      h["vendor_id"] = hex16(hid->vendorID);
      h["device_id"] = hex16(hid->deviceID);
      h["subsys_id"] = hex16(hid->subSysID);
      h["revision"] = hid->revision;
      aj["hardware_id"] = std::move(h);
      if (!vendor) vendor = hid->vendorID;
    }
    if (const auto dv = prop<uint64_t>(a, DXCoreAdapterProperty::DriverVersion))
      aj["driver_version"] = driver_version_string(*dv);
    const auto is_hw = prop_bool(a, DXCoreAdapterProperty::IsHardware);
    const auto is_int = prop_bool(a, DXCoreAdapterProperty::IsIntegrated);
    const auto is_det = prop_bool(a, DXCoreAdapterProperty::IsDetachable);
    aj["is_hardware"] = is_hw ? json::Value(*is_hw) : json::Value(nullptr);
    aj["is_integrated"] = is_int ? json::Value(*is_int) : json::Value(nullptr);
    aj["is_detachable"] = is_det ? json::Value(*is_det) : json::Value(nullptr);
    for (auto [p, key] : {std::pair{DXCoreAdapterProperty::DedicatedAdapterMemory, "dedicated_adapter_memory"},
                          std::pair{DXCoreAdapterProperty::DedicatedSystemMemory, "dedicated_system_memory"},
                          std::pair{DXCoreAdapterProperty::SharedSystemMemory, "shared_system_memory"}}) {
      const auto v = prop<uint64_t>(a, p);
      aj[key] = v ? json::Value(*v) : json::Value(nullptr);
    }
    json::Value budget;
    budget["local"] = budget_json(a, DXCoreSegmentGroup::Local);
    budget["non_local"] = budget_json(a, DXCoreSegmentGroup::NonLocal);
    aj["memory_budget_node0"] = std::move(budget);

    json::Value attrs;
    for (const AttrDesc& ad : kAttrs) attrs[ad.name] = a->IsAttributeSupported(*ad.guid);
    aj["attributes"] = attrs;

    // NPU classification: the explicit hardware-type attribute when the runtime knows it, otherwise
    // the classic MCDM signature (ML-capable but no D3D12 graphics).
    const bool hw_npu = a->IsAttributeSupported(DXCORE_HARDWARE_TYPE_ATTRIBUTE_NPU);
    const bool ml = a->IsAttributeSupported(DXCORE_ADAPTER_ATTRIBUTE_D3D12_GENERIC_ML);
    const bool gfx = a->IsAttributeSupported(DXCORE_ADAPTER_ATTRIBUTE_D3D12_GRAPHICS);
    const bool is_npu = hw_npu || (ml && !gfx);
    aj["is_npu"] = is_npu;
    aj["npu_reason"] = hw_npu ? "DXCORE_HARDWARE_TYPE_ATTRIBUTE_NPU"
                       : (ml && !gfx) ? "GENERIC_ML without D3D12_GRAPHICS (compute-only MCDM)"
                                      : "not an NPU";
    const bool ai_boost = vendor == kIntelVendorId && desc && desc->find("AI Boost") != std::string::npos;
    aj["intel_ai_boost"] = ai_boost;
    if (is_npu && !out.find("npu")->is_object()) {
      out["npu_found"] = true;
      out["npu"] = aj;
      VI_INFO("gpu_ext: NPU found via DXCore: '%s' (%s)", desc ? desc->c_str() : "?",
              hw_npu ? "hardware-type attribute" : "ML-only heuristic");
    }
    VI_INFO("gpu_ext: DXCore adapter %s '%s' npu=%d", luid_string(e.luid).c_str(), desc ? desc->c_str() : "?",
            is_npu ? 1 : 0);
    adapters.push(std::move(aj));
  }
  out["adapter_count"] = static_cast<uint64_t>(unique.size());
  out["adapters"] = std::move(adapters);
  if (!out.find("npu")->is_object()) VI_INFO("gpu_ext: no NPU exposed through DXCore");
  return out;
}

}  // namespace vi::gpu_ext
