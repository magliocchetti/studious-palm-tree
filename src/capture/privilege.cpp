// Live-capture privilege probe. A real-time ETW session (StartTraceW) needs an elevated token or membership of
// "Performance Log Users" (well-known SID S-1-5-32-559): Microsoft Learn, StartTraceW remarks; PresentMon
// MainThread.cpp prints the same requirement after ERROR_ACCESS_DENIED.
#include <windows.h>

#include <cstddef>
#include <vector>

#include "vi/capture/capture.h"
#include "vi/core/win.h"

namespace vi::capture {

const char* to_string(CapturePrivilege p) {
  switch (p) {
    case CapturePrivilege::Elevated: return "elevated";
    case CapturePrivilege::PerfLogUsers: return "perf_log_users";
    case CapturePrivilege::None: return "none";
  }
  return "none";
}

namespace {

// Contains no user name: the owner substitutes their own account in the command.
constexpr char kOwnerAction[] =
    "live capture needs 'Performance Log Users' membership (S-1-5-32-559) or an elevated run: from an elevated "
    "prompt run  net localgroup \"Performance Log Users\" %USERNAME% /add  then sign out and back in "
    "(ETL replay needs no privilege)";

bool well_known_sid(WELL_KNOWN_SID_TYPE type, BYTE (&sid)[SECURITY_MAX_SID_SIZE]) {
  DWORD size = sizeof(sid);
  return CreateWellKnownSid(type, nullptr, sid, &size) != FALSE;
}

}  // namespace

PrivilegeReport probe_capture_privilege() {
  PrivilegeReport r;
  auto note_error = [&r](DWORD e) {
    if (r.query_error == 0) r.query_error = e;
  };

  HANDLE raw = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) {
    note_error(GetLastError());
  } else {
    UniqueHandle token(raw);
    TOKEN_ELEVATION elevation{};
    DWORD len = 0;
    if (GetTokenInformation(token.get(), TokenElevation, &elevation, sizeof(elevation), &len)) {
      r.elevated = elevation.TokenIsElevated != 0;
    } else {
      note_error(GetLastError());
    }

    // UAC-filtered admin: Administrators present with SE_GROUP_USE_FOR_DENY_ONLY.
    DWORD need = 0;
    GetTokenInformation(token.get(), TokenGroups, nullptr, 0, &need);
    if (need == 0) {
      note_error(GetLastError());
    } else {
      std::vector<std::byte> buf(need);
      BYTE admins[SECURITY_MAX_SID_SIZE];
      if (!GetTokenInformation(token.get(), TokenGroups, buf.data(), need, &need)) {
        note_error(GetLastError());
      } else if (!well_known_sid(WinBuiltinAdministratorsSid, admins)) {
        note_error(GetLastError());
      } else {
        const auto* groups = reinterpret_cast<const TOKEN_GROUPS*>(buf.data());
        for (DWORD i = 0; i < groups->GroupCount; ++i) {
          const SID_AND_ATTRIBUTES& g = groups->Groups[i];
          if (EqualSid(g.Sid, admins) && (g.Attributes & SE_GROUP_USE_FOR_DENY_ONLY) != 0) r.admin_deny_only = true;
        }
      }
    }
  }

  BYTE plu[SECURITY_MAX_SID_SIZE];
  if (!well_known_sid(WinBuiltinPerfLoggingUsersSid, plu)) {
    note_error(GetLastError());
  } else {
    BOOL member = FALSE;
    // TokenHandle nullptr: the calling thread's impersonation token, else a duplicate of the primary token.
    if (CheckTokenMembership(nullptr, plu, &member)) {
      r.perf_log_users_member = member != FALSE;
    } else {
      note_error(GetLastError());
    }
  }

  r.level = r.elevated ? CapturePrivilege::Elevated
            : r.perf_log_users_member ? CapturePrivilege::PerfLogUsers
                                      : CapturePrivilege::None;
  if (r.level == CapturePrivilege::None) r.owner_action = kOwnerAction;
  return r;
}

}  // namespace vi::capture
