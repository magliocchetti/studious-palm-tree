#pragma once
// Private helpers shared by the vi_telemetry translation units (not installed, not part of the API).
#include <windows.h>

#include <cstdint>
#include <string>
#include <string_view>

#include "vi/telemetry/telemetry.h"

namespace vi::telemetry::detail {

inline Luid to_luid(const LUID& l) { return Luid{l.LowPart, l.HighPart}; }
inline LUID to_win_luid(const Luid& l) {
  LUID w{};
  w.LowPart = l.low;
  w.HighPart = l.high;
  return w;
}

// "0x%08X" of an NTSTATUS / HRESULT / Win32 code.
std::string hex32(uint32_t v);

// Authenticode check of a PE file: the embedded signature first (WinVerifyTrust WTD_CHOICE_FILE); a file without
// one is looked up in the system catalogs (CryptCATAdmin*, WTD_CHOICE_CATALOG). No UI, no revocation network
// fetches (WTD_REVOKE_NONE + WTD_CACHE_ONLY_URL_RETRIEVAL): the chain must still build to a trusted root.
// `file` (optional): an open handle to `path` (at least GENERIC_READ, wintrust.h WINTRUST_FILE_INFO::hFile). The
// caller opens it WITHOUT FILE_SHARE_WRITE / FILE_SHARE_DELETE and keeps it open until the file is loaded, so the
// verified bytes cannot be replaced between the check and LoadLibraryExW.
struct SignatureCheck {
  bool valid = false;
  int32_t status = 0;      // WinVerifyTrust result (0 = ERROR_SUCCESS)
  std::string method;      // "embedded", "catalog" or "" (none found)
  std::string detail;      // human-readable failure reason (no path)
};
SignatureCheck verify_file_signature(const std::wstring& path, HANDLE file = nullptr);

// Periodic pacing without spinning: a high-resolution waitable timer (CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, the
// same primitive as vi::runtime::PreciseSleeper) waited on TOGETHER with a stop event, so stop() never waits for
// a long period (the battery source sleeps 1 s) and no thread ever spins.
class StoppableTimer {
 public:
  StoppableTimer();
  ~StoppableTimer();
  StoppableTimer(const StoppableTimer&) = delete;
  StoppableTimer& operator=(const StoppableTimer&) = delete;
  // Waits until QPC >= deadline or `stop_event` is signalled. Returns false when stopped.
  bool wait_until_qpc(int64_t qpc_deadline, HANDLE stop_event);
  bool high_resolution() const { return high_res_; }

 private:
  HANDLE timer_ = nullptr;
  bool high_res_ = false;
};

}  // namespace vi::telemetry::detail
