// k11_bpermute: RDNA2 gfx1030 wave32 kernel translated by vi_gpu_xlat (b2_backend). Generated; do not edit.
// Work-group 64x1x1 = 64 work-items in 2 wave(s) of 32; LDS 0 bytes; cs_6_6; f32 denormals: preserve.
#define VI_ROOT_SIGNATURE "RootConstants(num32BitConstants=8, b0), SRV(t0), UAV(u0), UAV(u1)"

struct ViLaunch {
  uint arena_base_lo;
  uint arena_base_hi;
  uint arena_size;
  uint kernarg_base_lo;
  uint kernarg_base_hi;
  uint kernarg_size;
  uint max_steps;
  uint zero;  // always 0: the salt of the loop-carried variables
};
ConstantBuffer<ViLaunch> vi_launch : register(b0);
ByteAddressBuffer vi_kernarg : register(t0);
RWByteAddressBuffer vi_arena : register(u0);
RWByteAddressBuffer vi_fault : register(u1);

static const uint VI_WG_X = 64u;
static const uint VI_WG_Y = 1u;
static const uint VI_ITEMS = 64u;
static const uint VI_NO_LANE = 0xFFFFFFFFu;
// Wave states of the scheduler (hlsl_emitter.h): runnable, at s_barrier, at an LDS sync point, ended.
static const uint VI_RUN = 0u;
static const uint VI_AT_BARRIER = 1u;
static const uint VI_AT_SYNC = 2u;
static const uint VI_ENDED = 3u;
// Run-time zero, distinct per loop-carried variable n: see the salts in hlsl_emitter.h.
#define VI_SALT(n) (vi_zero & (0x80000000u | (n)))
groupshared uint vi_wave_counter;
// Scheduler slots, one per phase in rotation: bit 0 a wave is live, bit 1 a wave is at an LDS sync point.
groupshared uint vi_sched[3];
static uint vi_wave;
static uint3 vi_group;

bool vi_active(uint exec) { return ((exec >> WaveGetLaneIndex()) & 1u) != 0u; }

// Fault record (hlsl_emitter.h abi): the first fault of the dispatch wins.
void vi_fault_at(uint kind, uint pc, uint lane, uint64_t addr) {
  uint first;
  vi_fault.InterlockedCompareExchange(0u, 0u, kind, first);
  if (first == 0u) {
    vi_fault.Store4(4u, uint4(pc, lane, uint(addr), uint(addr >> 32)));
    vi_fault.Store4(20u, uint4(vi_wave, vi_group.x, vi_group.y, vi_group.z));
  }
}

// DS_BPERMUTE_B32: lane ((index >> 2) & 31) of data, 0 when that lane is inactive. WaveReadLaneAt with a per-lane
// index (test_gpu_wave_ops checks this lowering on the device).
uint vi_bpermute(uint index, uint data, uint exec) {
  const uint src = (index >> 2) & 31u;
  const uint v = WaveReadLaneAt(data, src);
  return ((exec >> src) & 1u) != 0u ? v : 0u;
}

uint64_t vi_arena_offset(uint64_t va) {
  return va - ((uint64_t(vi_launch.arena_base_hi) << 32) | vi_launch.arena_base_lo);
}
bool vi_in_arena(uint64_t offset, uint bytes) {
  const uint64_t size = vi_launch.arena_size;
  return offset < size && size - offset >= bytes;
}
// Little-endian `bytes` (1, 2 or 4) at any in-bounds offset; the arena size is a multiple of 4.
uint vi_arena_read(uint offset, uint bytes) {
  const uint word = offset & ~3u;
  const uint shift = (offset & 3u) * 8u;
  uint v = vi_arena.Load(word) >> shift;
  if (shift != 0u && shift + bytes * 8u > 32u) v |= vi_arena.Load(word + 4u) << (32u - shift);
  return bytes == 4u ? v : v & ((1u << (bytes * 8u)) - 1u);
}
// Narrow or unaligned stores change only their own bytes (atomic AND then OR on each covered word), so lanes storing
// neighbouring halves of one word cannot overwrite each other.
void vi_arena_write(uint offset, uint bytes, uint v) {
  if (bytes == 4u && (offset & 3u) == 0u) {
    vi_arena.Store(offset, v);
    return;
  }
  const uint word = offset & ~3u;
  const uint shift = (offset & 3u) * 8u;
  const uint mask = bytes == 4u ? 0xFFFFFFFFu : (1u << (bytes * 8u)) - 1u;
  v &= mask;
  vi_arena.InterlockedAnd(word, ~(mask << shift));
  vi_arena.InterlockedOr(word, v << shift);
  if (shift != 0u && shift + bytes * 8u > 32u) {
    vi_arena.InterlockedAnd(word + 4u, ~(mask >> (32u - shift)));
    vi_arena.InterlockedOr(word + 4u, v >> (32u - shift));
  }
}

uint vi_gload(uint64_t va, uint bytes, uint exec, uint pc) {
  if (!vi_active(exec)) return 0u;
  const uint64_t offset = vi_arena_offset(va);
  if (!vi_in_arena(offset, bytes)) {
    vi_fault_at(1u, pc, WaveGetLaneIndex(), va);
    return 0u;
  }
  return vi_arena_read(uint(offset), bytes);
}

void vi_gstore(uint64_t va, uint v, uint bytes, uint exec, uint pc) {
  if (!vi_active(exec)) return;
  const uint64_t offset = vi_arena_offset(va);
  if (!vi_in_arena(offset, bytes)) {
    vi_fault_at(1u, pc, WaveGetLaneIndex(), va);
    return;
  }
  vi_arena_write(uint(offset), bytes, v);
}

// Scalar loads ignore address bits 1:0 (RDNA2 ISA guide §7.2.1) and read the kernarg segment or the arena.
uint vi_sload(uint64_t va, uint pc) {
  va &= ~3ull;
  const uint64_t k = va - ((uint64_t(vi_launch.kernarg_base_hi) << 32) | vi_launch.kernarg_base_lo);
  const uint64_t ksize = vi_launch.kernarg_size;
  if (k < ksize && ksize - k >= 4u) return vi_kernarg.Load(uint(k));
  const uint64_t offset = vi_arena_offset(va);
  if (vi_in_arena(offset, 4u)) return vi_arena.Load(uint(offset));
  vi_fault_at(2u, pc, VI_NO_LANE, va);
  return 0u;
}

[RootSignature(VI_ROOT_SIGNATURE)]
[WaveSize(32)]
[numthreads(64, 1, 1)]
void main(uint3 vi_group_id : SV_GroupID, uint vi_index : SV_GroupIndex) {
  if (vi_index == 0u) {
    vi_wave_counter = 0u;
    vi_sched[0] = 0u;
    vi_sched[1] = 0u;
    vi_sched[2] = 0u;
  }
  GroupMemoryBarrierWithGroupSync();
  uint vi_slot = 0u;
  if (WaveIsFirstLane()) InterlockedAdd(vi_wave_counter, 1u, vi_slot);
  vi_wave = WaveReadLaneFirst(vi_slot);
  vi_group = vi_group_id;
  if (WaveGetLaneCount() != 32u || WaveActiveCountBits(true) != 32u) vi_fault_at(7u, 0u, VI_NO_LANE, 0ull);
  const uint vi_item = vi_wave * 32u + WaveGetLaneIndex();  // RDNA2 work-item: 32 per wave, x fastest
  const bool vi_real = vi_item < VI_ITEMS;
  const uint vi_launch_exec = WaveActiveBallot(vi_real).x;
  const uint3 vi_local = vi_real ? uint3(vi_item % VI_WG_X, vi_item / VI_WG_X % VI_WG_Y, vi_item / (VI_WG_X * VI_WG_Y)) : uint3(0u, 0u, 0u);
  const uint vi_zero = vi_launch.zero;
  uint v3 = 0u, v4 = 0u, v55 = 0u, v60 = 0u, v70 = 0u, v84 = 0u, v87 = 0u, v98 = 0u;
  uint vi_block = 0u;
  uint vi_steps = 0u;
  uint vi_state = VI_RUN;
  uint vi_phase = 0u;
  // Scheduler: every thread of the group runs this loop to the end, so its one barrier is in group-uniform
  // control flow; the dispatcher inside never syncs (hlsl_emitter.h).
  [loop] while (true) {
    if (vi_state == VI_RUN) {
      [loop] while (true) {
        switch (WaveReadLaneFirst(vi_block)) {
          case 0u: {  // bb0 [0x0, 0xb4)
            // 0x0
            uint v0 = vi_launch.kernarg_base_lo;
            uint v1 = vi_launch.kernarg_base_hi;
            uint v2 = vi_group.x;
            v3 = vi_local.x ^ VI_SALT(3u);
            v4 = vi_launch_exec ^ VI_SALT(4u);
            // 0x4
            uint64_t v5 = (uint64_t(v0) | (uint64_t(v1) << 32));
            uint64_t v6 = v5 + 0x10ull;
            uint v7 = vi_sload(v6, 0x4u);
            // 0xc
            uint64_t v8 = (uint64_t(v0) | (uint64_t(v1) << 32));
            uint v9 = vi_sload(v8, 0xCu);
            uint64_t v10 = v8 + 0x4ull;
            uint v11 = vi_sload(v10, 0xCu);
            uint64_t v12 = v8 + 0x8ull;
            uint v13 = vi_sload(v12, 0xCu);
            uint64_t v14 = v8 + 0xCull;
            uint v15 = vi_sload(v14, 0xCu);
            // 0x14
            uint v16 = (v3 & 0xFFFFFFu);
            uint v17 = v16 * 0x1Cu;
            uint v18 = v17 + 0xCu;
            // 0x1c
            uint v19 = (0x7Cu & v18);
            uint v20 = (vi_active(v4) ? v19 : v18);
            // 0x28
            uint64_t v21 = uint64_t(v7);
            uint64_t v22 = uint64_t(v2);
            uint64_t v23 = v22 * v21;
            uint64_t v24 = (uint64_t(v3) | (uint64_t(0u) << 32));
            uint64_t v25 = v23 + v24;
            uint v26 = uint(v25);
            uint v27 = uint(v25 >> 32);
            // 0x30
            uint v28 = (vi_active(v4) ? 0x0u : v27);
            // 0x34
            uint64_t v29 = (uint64_t(v26) | (uint64_t(v28) << 32));
            uint64_t v30 = (v29 << 0x2u);
            uint v31 = uint(v30);
            uint v32 = uint(v30 >> 32);
            // 0x3c
            uint v33 = (v26 << 0x1u);
            uint v34 = v33 + v26;
            uint v35 = (vi_active(v4) ? v34 : v26);
            // 0x44
            uint64_t v36 = (uint64_t(v35) | (uint64_t(v28) << 32));
            uint64_t v37 = (v36 << 0x2u);
            uint v38 = uint(v37);
            uint v39 = (vi_active(v4) ? v38 : v35);
            uint v40 = uint(v37 >> 32);
            uint v41 = (vi_active(v4) ? v40 : v28);
            // 0x4c
            uint v42 = v9 + v31;
            uint v43 = (vi_active(v4) ? v42 : v31);
            uint v44 = (v42 < v9 ? 1u : 0u);
            uint v45 = WaveActiveBallot(vi_active(v4) && v44 != 0u).x;
            // 0x54
            uint64_t v46 = uint64_t(v11);
            uint64_t v47 = uint64_t(v32);
            uint v48 = ((v45 >> WaveGetLaneIndex()) & 1u);
            uint64_t v49 = uint64_t(v48);
            uint64_t v50 = v46 + v47;
            uint64_t v51 = v50 + v49;
            uint v52 = uint(v51);
            uint v53 = (vi_active(v4) ? v52 : v32);
            // 0x58
            uint v54 = v13 + v39;
            v55 = (vi_active(v4) ? v54 : v39) ^ VI_SALT(55u);
            uint v56 = (v54 < v13 ? 1u : 0u);
            uint v57 = WaveActiveBallot(vi_active(v4) && v56 != 0u).x;
            // 0x60
            uint64_t v58 = (uint64_t(v43) | (uint64_t(v53) << 32));
            uint v59 = vi_gload(v58, 4u, v4, 0x60u);
            v60 = (vi_active(v4) ? v59 : v43) ^ VI_SALT(60u);
            // 0x68
            uint v61 = (0x1Fu & v3);
            uint v62 = (vi_active(v4) ? v61 : v53);
            // 0x6c
            uint64_t v63 = uint64_t(v15);
            uint64_t v64 = uint64_t(v41);
            uint v65 = ((v57 >> WaveGetLaneIndex()) & 1u);
            uint64_t v66 = uint64_t(v65);
            uint64_t v67 = v63 + v64;
            uint64_t v68 = v67 + v66;
            uint v69 = uint(v68);
            v70 = (vi_active(v4) ? v69 : v41) ^ VI_SALT(70u);
            // 0x70
            uint v71 = (v62 << 0x2u);
            // 0x74
            uint v72 = (0x7Cu ^ v71);
            uint v73 = (vi_active(v4) ? v72 : v71);
            // 0x80
            uint v74 = v60 + v62;
            uint v75 = (vi_active(v4) ? v74 : v62);
            // 0x84
            uint v76 = vi_bpermute(v20, v60, v4);
            uint v77 = (vi_active(v4) ? v76 : v20);
            // 0x8c
            uint v78 = vi_bpermute(v73, v75, v4);
            uint v79 = (vi_active(v4) ? v78 : v73);
            // 0x94
            uint v80 = (0x1u & v3);
            uint v81 = (vi_active(v4) ? v80 : v75);
            // 0x98
            uint v82 = (0x0u == v81 ? 1u : 0u);
            uint v83 = WaveActiveBallot(vi_active(v4) && v82 != 0u).x;
            // 0x9c
            v84 = (vi_active(v4) ? 0xFFFFFFFFu : v81) ^ VI_SALT(84u);
            // 0xa4
            uint64_t v85 = (uint64_t(v55) | (uint64_t(v70) << 32));
            vi_gstore(v85, v77, 4u, v4, 0xA4u);
            uint64_t v86 = v85 + 0x4ull;
            vi_gstore(v86, v79, 4u, v4, 0xA4u);
            // 0xac
            v87 = (v83 & v4) ^ VI_SALT(87u);
            // 0xb0
            uint v88 = (v87 == 0x0u ? 1u : 0u);
            if (v88 != 0u) {
              v98 = v84 ^ VI_SALT(98u);
              vi_block = 2u;
            } else {
              vi_block = 1u;
            }
            break;
          }
          case 1u: {  // bb1 [0xb4, 0xd4)
            // 0xb4
            uint v89 = (v3 << 0x2u);
            uint v90 = v89 + 0x8u;
            uint v91 = (vi_active(v87) ? v90 : v3);
            // 0xbc
            uint v92 = (0xA5A5A5A5u ^ v60);
            uint v93 = (vi_active(v87) ? v92 : v60);
            // 0xc4
            uint v94 = (0x78u & v91);
            uint v95 = (vi_active(v87) ? v94 : v91);
            // 0xcc
            uint v96 = vi_bpermute(v95, v93, v87);
            uint v97 = (vi_active(v87) ? v96 : v84);
            v98 = v97 ^ VI_SALT(98u);
            vi_block = 2u;
            break;
          }
          case 2u: {  // bb2 [0xd4, 0xe8)
            // 0xd4
            uint v99 = (v87 | v4);
            // 0xdc
            uint64_t v100 = (uint64_t(v55) | (uint64_t(v70) << 32));
            uint64_t v101 = v100 + 0x8ull;
            vi_gstore(v101, v98, 4u, v99, 0xDCu);
            vi_state = VI_ENDED;
            break;
          }
          default:
            vi_state = VI_ENDED;
            break;
        }
        if (vi_state == VI_ENDED) break;
        if (++vi_steps > vi_launch.max_steps) {
          vi_fault_at(6u, 0u, VI_NO_LANE, vi_block);
          vi_state = VI_ENDED;
          break;
        }
        if (vi_state != VI_RUN) break;
      }
    }
    if (vi_state != VI_ENDED && WaveIsFirstLane()) {
      InterlockedOr(vi_sched[vi_phase % 3u], vi_state == VI_AT_SYNC ? 3u : 1u);
    }
    AllMemoryBarrierWithGroupSync();
    const uint vi_phase_state = vi_sched[vi_phase % 3u];  // the same value in every thread of the group
    if (vi_index == 0u) vi_sched[(vi_phase + 2u) % 3u] = 0u;  // read last phase, next written 2 phases on
    vi_phase += 1u;
    if ((vi_phase_state & 1u) == 0u) return;  // every wave has ended
    if (vi_state == VI_AT_SYNC || (vi_state == VI_AT_BARRIER && (vi_phase_state & 2u) == 0u)) {
      vi_state = VI_RUN;
    }
  }
}
