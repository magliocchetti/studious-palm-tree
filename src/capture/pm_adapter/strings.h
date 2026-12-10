#pragma once
// Text of PresentMon's PresentMode / PresentRuntime / FrameType CSV columns (adapter-internal: takes the
// PresentData enums). See strings.cpp for provenance and licence.
#include <PresentData/PresentEventEnums.hpp>

namespace vi::capture::detail {

const char* present_mode_text(PresentMode mode);
const char* runtime_text(Runtime runtime);
const char* frame_type_text(FrameType type);

}  // namespace vi::capture::detail
