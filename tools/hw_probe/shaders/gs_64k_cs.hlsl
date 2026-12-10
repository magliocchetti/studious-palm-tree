// 64 KiB: the design's round-trip size (docs/PHASE1_DESIGN.md hw_probe_p1). Dispatched only when the device
// reports MaxGroupSharedMemoryPerGroupCS >= 65536; on a smaller device only its PSO creation is attempted (to
// record whether the runtime rejects it), never a dispatch.
#define VI_GS_BYTES 65536
#include "gs_body.hlsli"
