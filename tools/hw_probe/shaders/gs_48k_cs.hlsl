// 48 KiB: the Arc 140V's measured MaxGroupSharedMemoryPerGroupCS (49152 bytes,
// docs/PHASE1_DESIGN.md "Wave-0 integration notes", caps.summary.max_groupshared_cs_bytes): exactly at capacity.
#define VI_GS_BYTES 49152
#include "gs_body.hlsli"
