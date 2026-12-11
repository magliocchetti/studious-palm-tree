#include "vi/gpu/pso_cache.h"

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <system_error>

#include "vi/core/log.h"
#include "vi/gpu/device.h"

namespace vi::gpu {

// ---------------------------------------------------------------------------------------------------
// Hashing
// ---------------------------------------------------------------------------------------------------
void Hasher::bytes(const void* data, size_t n) {
  const auto* p = static_cast<const uint8_t*>(data);
  uint64_t h = h_;
  for (size_t i = 0; i < n; ++i) {
    h ^= p[i];
    h *= 0x100000001b3ull;  // FNV-1a 64-bit prime
  }
  h_ = h;
}

void Hasher::str(const char* s) {
  const uint8_t present = s ? 1 : 0;
  value(present);
  if (s) bytes(s, std::strlen(s) + 1);  // include the terminator
}

uint64_t fnv1a64(const void* data, size_t n) {
  Hasher h;
  h.bytes(data, n);
  return h.digest();
}

namespace {

void hash_bytecode(Hasher& h, const D3D12_SHADER_BYTECODE& b) {
  h.value(static_cast<uint64_t>(b.BytecodeLength));
  if (b.pShaderBytecode && b.BytecodeLength) h.bytes(b.pShaderBytecode, b.BytecodeLength);
}

std::wstring key_name(uint64_t key) {
  wchar_t buf[24];
  std::swprintf(buf, std::size(buf), L"%016llx", static_cast<unsigned long long>(key));
  return buf;
}

std::string key_hex(uint64_t key) {
  char buf[24];
  std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(key));
  return buf;
}

}  // namespace

// Pointer-free, padding-free identity of a PSO: every scalar field individually (structs like
// D3D12_RENDER_TARGET_BLEND_DESC / D3D12_DEPTH_STENCIL_DESC contain padding bytes after UINT8 members).
// CachedPSO is deliberately excluded: it is an input hint, not part of the pipeline's identity.
uint64_t pso_key(const D3D12_COMPUTE_PIPELINE_STATE_DESC& d, uint64_t root_signature_hash) {
  Hasher h;
  h.value(uint32_t{'C'});
  h.value(root_signature_hash);
  hash_bytecode(h, d.CS);
  h.value(d.NodeMask);
  h.value(d.Flags);
  return h.digest();
}

uint64_t pso_key(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d, uint64_t root_signature_hash) {
  Hasher h;
  h.value(uint32_t{'G'});
  h.value(root_signature_hash);
  hash_bytecode(h, d.VS);
  hash_bytecode(h, d.PS);
  hash_bytecode(h, d.DS);
  hash_bytecode(h, d.HS);
  hash_bytecode(h, d.GS);

  const D3D12_STREAM_OUTPUT_DESC& so = d.StreamOutput;
  h.value(so.NumEntries);
  for (UINT i = 0; so.pSODeclaration && i < so.NumEntries; ++i) {
    const D3D12_SO_DECLARATION_ENTRY& e = so.pSODeclaration[i];
    h.value(e.Stream);
    h.str(e.SemanticName);
    h.value(e.SemanticIndex);
    h.value(e.StartComponent);
    h.value(e.ComponentCount);
    h.value(e.OutputSlot);
  }
  h.value(so.NumStrides);
  for (UINT i = 0; so.pBufferStrides && i < so.NumStrides; ++i) h.value(so.pBufferStrides[i]);
  h.value(so.RasterizedStream);

  h.value(d.BlendState.AlphaToCoverageEnable);
  h.value(d.BlendState.IndependentBlendEnable);
  for (const D3D12_RENDER_TARGET_BLEND_DESC& rt : d.BlendState.RenderTarget) {
    h.value(rt.BlendEnable);
    h.value(rt.LogicOpEnable);
    h.value(rt.SrcBlend);
    h.value(rt.DestBlend);
    h.value(rt.BlendOp);
    h.value(rt.SrcBlendAlpha);
    h.value(rt.DestBlendAlpha);
    h.value(rt.BlendOpAlpha);
    h.value(rt.LogicOp);
    h.value(rt.RenderTargetWriteMask);
  }
  h.value(d.SampleMask);

  const D3D12_RASTERIZER_DESC& r = d.RasterizerState;
  h.value(r.FillMode);
  h.value(r.CullMode);
  h.value(r.FrontCounterClockwise);
  h.value(r.DepthBias);
  h.value(r.DepthBiasClamp);
  h.value(r.SlopeScaledDepthBias);
  h.value(r.DepthClipEnable);
  h.value(r.MultisampleEnable);
  h.value(r.AntialiasedLineEnable);
  h.value(r.ForcedSampleCount);
  h.value(r.ConservativeRaster);

  const D3D12_DEPTH_STENCIL_DESC& ds = d.DepthStencilState;
  h.value(ds.DepthEnable);
  h.value(ds.DepthWriteMask);
  h.value(ds.DepthFunc);
  h.value(ds.StencilEnable);
  h.value(ds.StencilReadMask);
  h.value(ds.StencilWriteMask);
  for (const D3D12_DEPTH_STENCILOP_DESC* f : {&ds.FrontFace, &ds.BackFace}) {
    h.value(f->StencilFailOp);
    h.value(f->StencilDepthFailOp);
    h.value(f->StencilPassOp);
    h.value(f->StencilFunc);
  }

  h.value(d.InputLayout.NumElements);
  for (UINT i = 0; d.InputLayout.pInputElementDescs && i < d.InputLayout.NumElements; ++i) {
    const D3D12_INPUT_ELEMENT_DESC& e = d.InputLayout.pInputElementDescs[i];
    h.str(e.SemanticName);
    h.value(e.SemanticIndex);
    h.value(e.Format);
    h.value(e.InputSlot);
    h.value(e.AlignedByteOffset);
    h.value(e.InputSlotClass);
    h.value(e.InstanceDataStepRate);
  }
  h.value(d.IBStripCutValue);
  h.value(d.PrimitiveTopologyType);
  h.value(d.NumRenderTargets);
  for (DXGI_FORMAT f : d.RTVFormats) h.value(f);
  h.value(d.DSVFormat);
  h.value(d.SampleDesc.Count);
  h.value(d.SampleDesc.Quality);
  h.value(d.NodeMask);
  h.value(d.Flags);
  return h.digest();
}

PsoCacheIdentity make_pso_cache_identity(const Device& dev) {
  PsoCacheIdentity id;
  const AdapterInfo& a = dev.adapter_info();
  id.vendor_id = a.vendor_id;
  id.device_id = a.device_id;
  id.subsys_id = a.subsys_id;
  id.revision = a.revision;
  id.umd_version = a.umd_version_raw;
  id.runtime_version = dev.runtime().d3d12core_version_raw;
  id.sdk_version = D3D12_SDK_VERSION;
  return id;
}

// ---------------------------------------------------------------------------------------------------
// PsoCache
// ---------------------------------------------------------------------------------------------------
const char* PsoCache::to_string(OpenResult r) {
  switch (r) {
    case OpenResult::Fresh: return "fresh";
    case OpenResult::Loaded: return "loaded";
    case OpenResult::InvalidatedIdentity: return "invalidated_identity";
    case OpenResult::InvalidatedCorrupt: return "invalidated_corrupt";
    case OpenResult::InvalidatedDriver: return "invalidated_driver";
    case OpenResult::Unsupported: return "unsupported";
  }
  return "?";
}

PsoCache::PsoCache(ID3D12Device* device, const PsoCacheIdentity& identity, std::filesystem::path dir,
                   std::string name)
    : device_(device), identity_(identity), dir_(std::move(dir)), name_(std::move(name)) {
  static_assert(offsetof(PsoCache, blob_) < offsetof(PsoCache, library_),
                "blob_ must be declared before library_ so it outlives the pipeline library");
  if (FAILED(device_.As(&device1_))) {
    open_result_ = OpenResult::Unsupported;
    library_hr_ = E_NOINTERFACE;
    return;
  }
  std::error_code ec;
  std::filesystem::create_directories(dir_, ec);

  const std::filesystem::path path = file_path();
  if (!std::filesystem::exists(path, ec)) {
    open_result_ = OpenResult::Fresh;
    create_empty_library();
    return;
  }

  // Read + validate the file (bounded: never trust sizes from disk).
  std::vector<uint8_t> file;
  {
    const uintmax_t size = std::filesystem::file_size(path, ec);
    if (ec || size < sizeof(FileHeader) || size > kMaxBlobBytes + sizeof(FileHeader)) {
      open_result_ = OpenResult::InvalidatedCorrupt;
    } else {
      file.resize(static_cast<size_t>(size));
      std::ifstream in(path, std::ios::binary);
      if (!in.read(reinterpret_cast<char*>(file.data()), static_cast<std::streamsize>(file.size())))
        open_result_ = OpenResult::InvalidatedCorrupt;
    }
  }
  FileHeader h{};
  if (open_result_ != OpenResult::InvalidatedCorrupt) {
    std::memcpy(&h, file.data(), sizeof h);
    const uint64_t payload = file.size() - sizeof(FileHeader);
    if (h.magic != kMagic || h.format_version != kFormatVersion || h.header_size != sizeof(FileHeader) ||
        h.blob_size != payload || h.blob_hash != fnv1a64(file.data() + sizeof(FileHeader), static_cast<size_t>(payload))) {
      open_result_ = OpenResult::InvalidatedCorrupt;
    } else if (h.vendor_id != identity_.vendor_id || h.device_id != identity_.device_id ||
               h.subsys_id != identity_.subsys_id || h.revision != identity_.revision ||
               h.umd_version != identity_.umd_version || h.runtime_version != identity_.runtime_version ||
               h.sdk_version != identity_.sdk_version) {
      // Driver or runtime changed (or different GPU): the serialized driver blobs are meaningless now.
      open_result_ = OpenResult::InvalidatedIdentity;
    }
  }
  if (open_result_ == OpenResult::InvalidatedCorrupt || open_result_ == OpenResult::InvalidatedIdentity) {
    VI_INFO("pso_cache: %s invalidated (%s); starting empty", to_utf8(path.wstring()).c_str(), to_string(open_result_));
    create_empty_library();
    dirty_ = library_ != nullptr;  // rewrite the stale file on the next save()
    return;
  }

  blob_.assign(file.begin() + sizeof(FileHeader), file.end());
  const HRESULT hr = device1_->CreatePipelineLibrary(blob_.data(), blob_.size(), IID_PPV_ARGS(&library_));
  if (SUCCEEDED(hr)) {
    open_result_ = OpenResult::Loaded;
    return;
  }
  library_hr_ = hr;
  if (hr == DXGI_ERROR_UNSUPPORTED) {
    open_result_ = OpenResult::Unsupported;
    blob_.clear();
    return;
  }
  // D3D12_ERROR_DRIVER_VERSION_MISMATCH / D3D12_ERROR_ADAPTER_NOT_FOUND / E_INVALIDARG (corrupt blob):
  // the identity matched but the driver still refused it -> rebuild.
  VI_INFO("pso_cache: driver rejected library blob (%s); starting empty", hr_string(hr).c_str());
  open_result_ = OpenResult::InvalidatedDriver;
  create_empty_library();
  dirty_ = library_ != nullptr;
}

PsoCache::~PsoCache() = default;

void PsoCache::create_empty_library() {
  library_.Reset();
  blob_.clear();
  const HRESULT hr = device1_->CreatePipelineLibrary(nullptr, 0, IID_PPV_ARGS(&library_));
  if (FAILED(hr)) {
    library_hr_ = hr;
    library_.Reset();
    open_result_ = OpenResult::Unsupported;
    VI_WARN("pso_cache: CreatePipelineLibrary unsupported (%s); PSOs will not be cached", hr_string(hr).c_str());
  }
}

ComPtr<ID3D12PipelineState> PsoCache::lookup_or_store(uint64_t key, const void* desc, bool compute) {
  std::lock_guard lock(mutex_);
  const std::wstring name = key_name(key);
  ComPtr<ID3D12PipelineState> pso;
  if (library_) {
    const HRESULT hr =
        compute ? library_->LoadComputePipeline(name.c_str(), static_cast<const D3D12_COMPUTE_PIPELINE_STATE_DESC*>(desc),
                                                IID_PPV_ARGS(&pso))
                : library_->LoadGraphicsPipeline(name.c_str(),
                                                 static_cast<const D3D12_GRAPHICS_PIPELINE_STATE_DESC*>(desc),
                                                 IID_PPV_ARGS(&pso));
    if (SUCCEEDED(hr)) {
      ++hits_;
      return pso;
    }
    // E_INVALIDARG = name not present (or stored desc differs). Anything else is worth a log line.
    if (hr != E_INVALIDARG) VI_WARN("pso_cache: Load*Pipeline(%s) failed: %s", key_hex(key).c_str(), hr_string(hr).c_str());
    pso.Reset();
  }
  ++misses_;
  if (compute)
    VI_GPU_CHECK(device_->CreateComputePipelineState(static_cast<const D3D12_COMPUTE_PIPELINE_STATE_DESC*>(desc),
                                                     IID_PPV_ARGS(&pso)));
  else
    VI_GPU_CHECK(device_->CreateGraphicsPipelineState(static_cast<const D3D12_GRAPHICS_PIPELINE_STATE_DESC*>(desc),
                                                      IID_PPV_ARGS(&pso)));
  if (library_) {
    const HRESULT hr = library_->StorePipeline(name.c_str(), pso.Get());
    if (SUCCEEDED(hr)) {
      ++stores_;
      dirty_ = true;
    } else {
      // E_INVALIDARG here means the name already exists with a different desc: a 64-bit key collision
      // or a caller passing a different desc under the same key. Keep the fresh PSO, don't overwrite.
      VI_WARN("pso_cache: StorePipeline(%s) failed: %s", key_hex(key).c_str(), hr_string(hr).c_str());
    }
  }
  return pso;
}

ComPtr<ID3D12PipelineState> PsoCache::get_compute(const D3D12_COMPUTE_PIPELINE_STATE_DESC& desc, uint64_t rs_hash) {
  return lookup_or_store(pso_key(desc, rs_hash), &desc, true);
}

ComPtr<ID3D12PipelineState> PsoCache::get_graphics(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc, uint64_t rs_hash) {
  return lookup_or_store(pso_key(desc, rs_hash), &desc, false);
}

bool PsoCache::save() {
  std::lock_guard lock(mutex_);
  if (!library_) return false;
  if (!dirty_) return true;

  const SIZE_T size = library_->GetSerializedSize();
  if (size == 0 || size > kMaxBlobBytes) {
    VI_WARN("pso_cache: implausible serialized size %llu", static_cast<unsigned long long>(size));
    return false;
  }
  std::vector<uint8_t> out(sizeof(FileHeader) + size);
  const HRESULT hr = library_->Serialize(out.data() + sizeof(FileHeader), size);
  if (FAILED(hr)) {
    VI_WARN("pso_cache: Serialize failed: %s", hr_string(hr).c_str());
    return false;
  }
  FileHeader h{};
  h.magic = kMagic;
  h.format_version = kFormatVersion;
  h.header_size = sizeof(FileHeader);
  h.vendor_id = identity_.vendor_id;
  h.device_id = identity_.device_id;
  h.subsys_id = identity_.subsys_id;
  h.revision = identity_.revision;
  h.sdk_version = identity_.sdk_version;
  h.umd_version = identity_.umd_version;
  h.runtime_version = identity_.runtime_version;
  h.blob_size = size;
  h.blob_hash = fnv1a64(out.data() + sizeof(FileHeader), size);
  std::memcpy(out.data(), &h, sizeof h);

  // Write a temp file, then replace the cache with MoveFileExW. If this process dies while writing, the previous cache
  // file stays intact. The temp file is neither flushed to disk (no FlushFileBuffers) nor checked when it closes, so a
  // power loss, an OS crash or a failed final flush can leave a torn cache file; the constructor rejects it (size and
  // FNV-1a hash checks: InvalidatedCorrupt) and starts with an empty library.
  const std::filesystem::path path = file_path();
  std::filesystem::path tmp = path;
  tmp += L".tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()))) {
      VI_WARN("pso_cache: cannot write %s", to_utf8(tmp.wstring()).c_str());
      return false;
    }
  }
  if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    VI_WARN("pso_cache: cannot replace %s (%s)", to_utf8(path.wstring()).c_str(),
            hr_string(HRESULT_FROM_WIN32(GetLastError())).c_str());
    std::error_code ec;
    std::filesystem::remove(tmp, ec);
    return false;
  }
  dirty_ = false;
  return true;
}

vi::json::Value PsoCache::stats() const {
  vi::json::Value v;
  v["open_result"] = to_string(open_result_);
  v["library_supported"] = library_ != nullptr;
  v["hits"] = hits_;
  v["misses"] = misses_;
  v["stores"] = stores_;
  v["file"] = to_utf8(file_path().wstring());
  if (FAILED(library_hr_)) v["library_hresult"] = hr_string(library_hr_);
  return v;
}

// ---------------------------------------------------------------------------------------------------
// Self-test
// ---------------------------------------------------------------------------------------------------
vi::json::Value pso_cache_selftest(Device& dev, const std::filesystem::path& dir) {
  vi::json::Value r;
  const std::string name = "selftest_" + std::to_string(GetCurrentProcessId());
  std::filesystem::path file;
  try {
    const PsoCacheIdentity id = make_pso_cache_identity(dev);
    const RootSignature rs = create_compute_root_signature(dev.d3d());
    const D3D12_COMPUTE_PIPELINE_STATE_DESC desc = compute_pso_desc(rs, ShaderId::TransformCS);
    r["key"] = key_hex(pso_key(desc, rs.hash));

    bool saved = false;
    PsoCache::OpenResult first_open = PsoCache::OpenResult::Fresh, second_open = PsoCache::OpenResult::Fresh;
    uint64_t first_hits = 0, first_misses = 0, second_hits = 0, second_misses = 0;
    {
      PsoCache c1(dev.d3d(), id, dir, name);
      file = c1.file_path();
      first_open = c1.open_result();
      if (!c1.library_supported()) {
        r["ok"] = false;
        r["library_supported"] = false;
        r["reason"] = "ID3D12PipelineLibrary unavailable: " + hr_string(c1.last_library_hr());
        return r;
      }
      const auto pso = c1.get_compute(desc, rs.hash);
      first_hits = c1.hits();
      first_misses = c1.misses();
      saved = c1.save() && pso != nullptr;
    }
    std::error_code ec;
    r["file_bytes"] = static_cast<uint64_t>(std::filesystem::file_size(file, ec));
    {
      PsoCache c2(dev.d3d(), id, dir, name);
      second_open = c2.open_result();
      const auto pso = c2.get_compute(desc, rs.hash);
      second_hits = c2.hits();
      second_misses = c2.misses();
      if (!pso) second_hits = 0;
    }
    r["library_supported"] = true;
    r["first_open"] = PsoCache::to_string(first_open);
    r["first_hits"] = first_hits;
    r["first_misses"] = first_misses;
    r["saved"] = saved;
    r["second_open"] = PsoCache::to_string(second_open);
    r["second_hits"] = second_hits;
    r["second_misses"] = second_misses;
    r["ok"] = first_open == PsoCache::OpenResult::Fresh && first_misses == 1 && first_hits == 0 && saved &&
              second_open == PsoCache::OpenResult::Loaded && second_hits == 1 && second_misses == 0;
  } catch (const std::exception& e) {
    r["ok"] = false;
    r["error"] = e.what();
  }
  if (!file.empty()) {
    std::error_code ec;
    std::filesystem::remove(file, ec);
  }
  return r;
}

}  // namespace vi::gpu
