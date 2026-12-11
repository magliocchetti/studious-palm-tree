#pragma once
// Guest-MXCSR restore for exceptions raised inside an RCP/RSQRT replacement's kTempMxcsr window (internal).
//
// An exception that unwinds to an outer frame resumes with the MXCSR that RtlUnwindEx captured from the dispatching
// thread (no unwind code describes MXCSR; Microsoft Learn, "x64 exception handling", UNWIND_CODE operations), and
// inside the window that is kTempMxcsr, not the guest's value: the guest would continue with DAZ/FTZ forced and all
// exceptions masked. A first vectored handler therefore loads the guest MXCSR saved at [RSP + rsp_offset] into the
// thread before frame-based dispatch starts. The CONTEXT record is left untouched, so a handler that resumes
// execution in place (EXCEPTION_CONTINUE_EXECUTION) re-enters the replacement under kTempMxcsr as before.
#include <cstdint>
#include <vector>

#include "vi/isa_bridge/guest_module.h"

namespace vi::isa_bridge::detail {

// Registers the windows under `owner` (installs the handler on first use).
bool add_mxcsr_windows(const void* owner, const std::vector<MxcsrWindow>& windows);
// Unregisters `owner`'s windows (removes the handler when none remain).
void remove_mxcsr_windows(const void* owner);
bool mxcsr_handler_installed();

}  // namespace vi::isa_bridge::detail
