#include "vi/core/fs.h"

#include <windows.h>
#include <knownfolders.h>
#include <objbase.h>
#include <shlobj_core.h>

#include <algorithm>
#include <atomic>
#include <optional>
#include <stdexcept>
#include <vector>

#include "vi/core/win.h"

namespace vi::fs {
namespace {

Error last_error(const std::string& what) {
  const DWORD e = GetLastError();
  return Error{e, what + ": " + win32_error_string(e)};
}

std::string u8(const std::filesystem::path& p) { return to_utf8(p.wstring()); }

// GetEnvironmentVariableW (not _wgetenv): it observes SetEnvironmentVariableW changes made in-process.
std::optional<std::wstring> env(const wchar_t* name) {
  const DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
  if (n == 0) return std::nullopt;
  std::wstring v(n, L'\0');
  const DWORD got = GetEnvironmentVariableW(name, v.data(), n);
  if (got == 0 || got >= n) return std::nullopt;
  v.resize(got);
  return v;
}

std::atomic<uint32_t> g_tmp_counter{0};

// WriteFile takes a DWORD length, so atomic_write() writes in chunks of at most kWriteChunkBytes; read_file() reads
// through a kReadBufferBytes buffer.
constexpr size_t kWriteChunkBytes = size_t{1} << 24;  // 16 MiB
constexpr size_t kReadBufferBytes = size_t{64} << 10;  // 64 KiB

// Replacing a target another process briefly holds: 40 x 50 ms, about 2 s, before the error is returned.
constexpr int kReplaceAttempts = 40;
constexpr DWORD kReplaceRetryMs = 50;

}  // namespace

std::expected<std::filesystem::path, Error> known_folder(KnownFolder folder) {
  const KNOWNFOLDERID& id = folder == KnownFolder::Documents ? FOLDERID_Documents : FOLDERID_LocalAppData;
  // Microsoft Learn "Known Folders": COM must be initialized on the calling thread. Balance our own
  // CoInitializeEx; RPC_E_CHANGED_MODE means the thread is already initialized (other apartment), which is
  // fine and must not be uninitialized by us.
  const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  struct CoScope {
    bool owned;
    ~CoScope() {
      if (owned) CoUninitialize();
    }
  } co_scope{SUCCEEDED(co)};
  PWSTR p = nullptr;
  const HRESULT hr = SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &p);
  std::expected<std::filesystem::path, Error> out;
  if (SUCCEEDED(hr) && p) {
    out = std::filesystem::path(p);
  } else {
    out = std::unexpected(Error{static_cast<uint32_t>(HRESULT_CODE(hr)),
                                "SHGetKnownFolderPath failed: " + win32_error_string(static_cast<DWORD>(HRESULT_CODE(hr)))});
  }
  CoTaskMemFree(p);  // required even on failure (SHGetKnownFolderPath docs); NULL is a no-op
  return out;
}

std::filesystem::path data_dir() {
  if (auto v = env(kDataDirEnv); v && !v->empty()) return std::filesystem::path(*v);
  auto local = known_folder(KnownFolder::LocalAppData);
  if (!local) throw std::runtime_error("vi::fs::data_dir: " + local.error().message);
  return *local / L"studious-palm-tree";
}

std::expected<void, Error> atomic_write(const std::filesystem::path& target, std::span<const std::byte> bytes) {
  std::filesystem::path tmp = target;
  tmp += L".vi-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
         std::to_wstring(g_tmp_counter.fetch_add(1, std::memory_order_relaxed)) + L".tmp";
  {
    UniqueHandle f(CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr));
    if (!f) return std::unexpected(last_error("create " + u8(tmp)));
    size_t off = 0;
    while (off < bytes.size()) {
      const DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes.size() - off, kWriteChunkBytes));
      DWORD wrote = 0;
      if (!WriteFile(f.get(), bytes.data() + off, chunk, &wrote, nullptr) || wrote == 0) {
        Error e = last_error("write " + u8(tmp));
        f.reset();
        DeleteFileW(tmp.c_str());
        return std::unexpected(std::move(e));
      }
      off += wrote;
    }
    if (!FlushFileBuffers(f.get())) {
      Error e = last_error("flush " + u8(tmp));
      f.reset();
      DeleteFileW(tmp.c_str());
      return std::unexpected(std::move(e));
    }
  }  // closed before the rename: ReplaceFileW opens the replacement without sharing

  const DWORD attrs = GetFileAttributesW(target.c_str());
  if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
    DeleteFileW(tmp.c_str());
    return std::unexpected(Error{ERROR_DIRECTORY_NOT_SUPPORTED, "atomic_write: target is a directory: " + u8(target)});
  }
  if (attrs != INVALID_FILE_ATTRIBUTES) {
    // REPLACEFILE_WRITE_THROUGH is documented as "not supported", so no flags: the data was already
    // flushed through above, and ReplaceFileW preserves the target's identity attributes and ACLs.
    // ERROR_UNABLE_TO_REMOVE_REPLACED and ERROR_SHARING_VIOLATION mean another process holds the target without
    // delete sharing; on this machine that happens for a moment after a write (an on-access scan or an indexer).
    // ReplaceFileW documents that both files keep their names after these errors, so the call is repeated for up
    // to kReplaceAttempts x kReplaceRetryMs before the error is returned.
    DWORD e = ERROR_SUCCESS;
    for (int attempt = 1;; ++attempt) {
      if (ReplaceFileW(target.c_str(), tmp.c_str(), nullptr, 0, nullptr, nullptr)) return {};
      e = GetLastError();
      if ((e != ERROR_UNABLE_TO_REMOVE_REPLACED && e != ERROR_SHARING_VIOLATION) || attempt == kReplaceAttempts) break;
      Sleep(kReplaceRetryMs);
    }
    if (e == ERROR_UNABLE_TO_MOVE_REPLACEMENT) {
      // Documented: without a backup name the replaced file no longer exists and the replacement still has
      // its temporary name. Finish the job with a plain rename.
      if (MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH)) return {};
      return std::unexpected(last_error("rename " + u8(tmp) + " -> " + u8(target)));
    }
    if (e != ERROR_UNABLE_TO_MOVE_REPLACEMENT_2) DeleteFileW(tmp.c_str());
    return std::unexpected(Error{e, "ReplaceFileW " + u8(target) + ": " + win32_error_string(e)});
  }
  if (MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH)) return {};
  Error err = last_error("rename " + u8(tmp) + " -> " + u8(target));
  DeleteFileW(tmp.c_str());
  return std::unexpected(std::move(err));
}

std::expected<void, Error> atomic_write(const std::filesystem::path& target, std::string_view bytes) {
  return atomic_write(target, std::as_bytes(std::span<const char>(bytes.data(), bytes.size())));
}

std::expected<std::string, Error> read_file(const std::filesystem::path& path, size_t max_bytes) {
  UniqueHandle f(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
  if (!f) return std::unexpected(last_error("open " + u8(path)));
  LARGE_INTEGER size{};
  if (!GetFileSizeEx(f.get(), &size)) return std::unexpected(last_error("size " + u8(path)));
  const auto too_large = [&] {
    return std::unexpected(Error{ERROR_FILE_TOO_LARGE, "read " + u8(path) + ": larger than " +
                                                           std::to_string(max_bytes) + " bytes"});
  };
  if (static_cast<uint64_t>(size.QuadPart) > max_bytes) return too_large();
  std::string out;
  out.reserve(static_cast<size_t>(size.QuadPart));
  std::vector<char> buf(kReadBufferBytes);
  for (;;) {
    DWORD got = 0;
    if (!ReadFile(f.get(), buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr))
      return std::unexpected(last_error("read " + u8(path)));
    if (got == 0) break;
    if (out.size() + got > max_bytes) return too_large();  // the file grew while being read
    out.append(buf.data(), got);
  }
  return out;
}

bool is_under_onedrive(const std::filesystem::path& path) {
  const auto normal = [](const std::filesystem::path& p) {
    std::error_code ec;
    std::filesystem::path a = std::filesystem::absolute(p, ec);
    if (ec) a = p;
    return a.lexically_normal();
  };
  const std::filesystem::path target = normal(path);
  for (const wchar_t* var : {L"OneDrive", L"OneDriveConsumer", L"OneDriveCommercial"}) {
    const auto root_env = env(var);
    if (!root_env || root_env->empty()) continue;
    const std::filesystem::path root = normal(*root_env);
    auto ti = target.begin();
    bool prefix = true;
    for (auto ri = root.begin(); ri != root.end(); ++ri) {
      const std::wstring& rc = ri->native();
      if (rc.empty()) continue;  // trailing separator yields an empty final component
      if (ti == target.end()) {
        prefix = false;
        break;
      }
      const std::wstring& tc = ti->native();
      if (CompareStringOrdinal(rc.c_str(), static_cast<int>(rc.size()), tc.c_str(), static_cast<int>(tc.size()), TRUE) !=
          CSTR_EQUAL) {
        prefix = false;
        break;
      }
      ++ti;
    }
    if (prefix) return true;
  }
  return false;
}

}  // namespace vi::fs
