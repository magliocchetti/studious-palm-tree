// Shared Win32 helpers of vi_telemetry: Authenticode verification and stoppable periodic waits.
#include <windows.h>
#include <wincrypt.h>
#include <wintrust.h>
#include <softpub.h>
#include <mscat.h>
#include <bcrypt.h>

#include <cstdio>
#include <vector>

#include "internal.h"
#include "vi/core/timer.h"
#include "vi/core/win.h"

namespace vi::telemetry::detail {

std::string hex32(uint32_t v) {
  char b[16];
  std::snprintf(b, sizeof b, "0x%08X", static_cast<unsigned>(v));
  return b;
}

namespace {

// One WinVerifyTrust(WINTRUST_ACTION_GENERIC_VERIFY_V2) round with state close. `data` carries the union choice.
LONG run_win_verify_trust(WINTRUST_DATA& data) {
  GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
  data.cbStruct = sizeof(WINTRUST_DATA);
  data.dwUIChoice = WTD_UI_NONE;
  data.fdwRevocationChecks = WTD_REVOKE_NONE;
  // Offline: never fetch CRLs / AIA over the network during a telemetry start.
  data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL | WTD_REVOCATION_CHECK_NONE;
  data.dwStateAction = WTD_STATEACTION_VERIFY;
  // INVALID_HANDLE_VALUE as hwnd: no interactive user, never any UI.
  const LONG status = WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &data);
  data.dwStateAction = WTD_STATEACTION_CLOSE;
  WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &data);
  return status;
}

SignatureCheck verify_catalog(const std::wstring& path, HANDLE pinned) {
  SignatureCheck r;
  r.status = TRUST_E_NOSIGNATURE;
  UniqueHandle own;
  if (!pinned) {
    own.reset(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                          nullptr));
    if (!own) {
      r.detail = "catalog lookup: cannot open file (" + win32_error_string(GetLastError()) + ")";
      return r;
    }
  }
  const HANDLE file = pinned ? pinned : own.get();
  HCATADMIN admin = nullptr;
  if (!CryptCATAdminAcquireContext2(&admin, nullptr, BCRYPT_SHA256_ALGORITHM, nullptr, 0)) {
    r.detail = "CryptCATAdminAcquireContext2 failed (" + win32_error_string(GetLastError()) + ")";
    return r;
  }
  DWORD hash_size = 0;
  CryptCATAdminCalcHashFromFileHandle2(admin, file, &hash_size, nullptr, 0);
  std::vector<BYTE> hash(hash_size ? hash_size : 64);
  hash_size = static_cast<DWORD>(hash.size());
  if (!CryptCATAdminCalcHashFromFileHandle2(admin, file, &hash_size, hash.data(), 0)) {
    r.detail = "CryptCATAdminCalcHashFromFileHandle2 failed (" + win32_error_string(GetLastError()) + ")";
    CryptCATAdminReleaseContext(admin, 0);
    return r;
  }
  hash.resize(hash_size);
  HCATINFO cat = CryptCATAdminEnumCatalogFromHash(admin, hash.data(), hash_size, 0, nullptr);
  if (!cat) {
    r.detail = "no embedded signature and no system catalog lists the file hash";
    CryptCATAdminReleaseContext(admin, 0);
    return r;
  }
  CATALOG_INFO ci{};
  ci.cbStruct = sizeof ci;
  if (!CryptCATCatalogInfoFromContext(cat, &ci, 0)) {
    r.detail = "CryptCATCatalogInfoFromContext failed (" + win32_error_string(GetLastError()) + ")";
    CryptCATAdminReleaseCatalogContext(admin, cat, 0);
    CryptCATAdminReleaseContext(admin, 0);
    return r;
  }
  // The catalog member tag is the file hash as upper-case hex.
  std::wstring tag;
  static constexpr wchar_t kHex[] = L"0123456789ABCDEF";
  for (BYTE b : hash) {
    tag.push_back(kHex[b >> 4]);
    tag.push_back(kHex[b & 0xF]);
  }
  WINTRUST_CATALOG_INFO wci{};
  wci.cbStruct = sizeof wci;
  wci.pcwszCatalogFilePath = ci.wszCatalogFile;
  wci.pcwszMemberTag = tag.c_str();
  wci.pcwszMemberFilePath = path.c_str();
  wci.hMemberFile = file;
  wci.pbCalculatedFileHash = hash.data();
  wci.cbCalculatedFileHash = hash_size;
  wci.hCatAdmin = admin;
  WINTRUST_DATA wd{};
  wd.dwUnionChoice = WTD_CHOICE_CATALOG;
  wd.pCatalog = &wci;
  r.status = run_win_verify_trust(wd);
  r.method = "catalog";
  r.valid = r.status == ERROR_SUCCESS;
  if (!r.valid) r.detail = "catalog signature rejected by WinVerifyTrust (" + hex32(static_cast<uint32_t>(r.status)) + ")";
  CryptCATAdminReleaseCatalogContext(admin, cat, 0);
  CryptCATAdminReleaseContext(admin, 0);
  return r;
}

}  // namespace

SignatureCheck verify_file_signature(const std::wstring& path, HANDLE file) {
  WINTRUST_FILE_INFO fi{};
  fi.cbStruct = sizeof fi;
  fi.pcwszFilePath = path.c_str();
  fi.hFile = file;  // optional (wintrust.h): verify exactly the bytes behind the caller's pinned handle
  WINTRUST_DATA wd{};
  wd.dwUnionChoice = WTD_CHOICE_FILE;
  wd.pFile = &fi;
  SignatureCheck r;
  r.status = run_win_verify_trust(wd);
  if (r.status == ERROR_SUCCESS) {
    r.valid = true;
    r.method = "embedded";
    return r;
  }
  // Only a MISSING embedded signature falls back to the catalogs; a present but bad one is a hard refusal.
  if (r.status == TRUST_E_NOSIGNATURE || r.status == TRUST_E_SUBJECT_FORM_UNKNOWN ||
      r.status == TRUST_E_PROVIDER_UNKNOWN) {
    return verify_catalog(path, file);
  }
  r.detail = "embedded signature rejected by WinVerifyTrust (" + hex32(static_cast<uint32_t>(r.status)) + ")";
  return r;
}

StoppableTimer::StoppableTimer() {
  timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  high_res_ = timer_ != nullptr;
  if (!timer_) timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
}

StoppableTimer::~StoppableTimer() {
  if (timer_) CloseHandle(timer_);
}

bool StoppableTimer::wait_until_qpc(int64_t qpc_deadline, HANDLE stop_event) {
  const int64_t now = qpc_now();
  if (qpc_deadline <= now) return WaitForSingleObject(stop_event, 0) != WAIT_OBJECT_0;
  const int64_t ticks = qpc_deadline - now;
  // Relative due time in 100 ns units (negative = relative).
  const int64_t due_100ns = static_cast<int64_t>(static_cast<double>(ticks) * 1e7 / static_cast<double>(qpc_frequency()));
  if (timer_) {
    LARGE_INTEGER due{};
    due.QuadPart = -(due_100ns > 0 ? due_100ns : 1);
    if (SetWaitableTimerEx(timer_, &due, 0, nullptr, nullptr, nullptr, 0)) {
      const HANDLE handles[2] = {stop_event, timer_};
      const DWORD w = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
      if (w == WAIT_OBJECT_0) {
        CancelWaitableTimer(timer_);
        return false;
      }
      if (w == WAIT_OBJECT_0 + 1) return true;
      CancelWaitableTimer(timer_);  // WAIT_FAILED: fall through to the coarse wait below
    }
  }
  // No timer: coarse wait on the stop event alone (ms granularity, still no spinning).
  const DWORD ms = static_cast<DWORD>(due_100ns / 10000) + 1;
  return WaitForSingleObject(stop_event, ms) != WAIT_OBJECT_0;
}

}  // namespace vi::telemetry::detail
