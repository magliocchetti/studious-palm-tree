// k08_lds_reduce: RDNA2 gfx1030 wave32 kernel translated by vi_gpu_xlat (b2_backend). Generated; do not edit.
// Work-group 64x1x1 = 64 work-items in 2 wave(s) of 32; LDS 512 bytes; cs_6_6; f32 denormals: preserve.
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
static const uint VI_LDS_BYTES = 512u;
groupshared uint vi_lds[128];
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

bool vi_lds_ok(uint addr, uint pc) {
  if ((addr & 3u) != 0u) {
    vi_fault_at(4u, pc, WaveGetLaneIndex(), addr);
    return false;
  }
  if (addr >= VI_LDS_BYTES || VI_LDS_BYTES - addr < 4u) {
    vi_fault_at(5u, pc, WaveGetLaneIndex(), addr);
    return false;
  }
  return true;
}
uint vi_lds_load(uint addr, uint exec, uint pc) {
  if (!vi_active(exec) || !vi_lds_ok(addr, pc)) return 0u;
  return vi_lds[addr >> 2];
}
void vi_lds_store(uint addr, uint v, uint exec, uint pc) {
  if (vi_active(exec) && vi_lds_ok(addr, pc)) vi_lds[addr >> 2] = v;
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
  for (uint i = vi_index; i < 128u; i += 64u) vi_lds[i] = 0u;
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
  uint v2 = 0u, v3 = 0u, v4 = 0u, v9 = 0u, v11 = 0u, v13 = 0u, v15 = 0u, v17 = 0u;
  uint v23 = 0u, v25 = 0u, v27 = 0u, v51 = 0u, v52 = 0u, v53 = 0u, v54 = 0u, v56 = 0u;
  uint v58 = 0u, v60 = 0u, v62 = 0u, v67 = 0u, v71 = 0u, v72 = 0u, v73 = 0u, v74 = 0u;
  uint v76 = 0u, v78 = 0u, v82 = 0u, v87 = 0u, v91 = 0u, v92 = 0u, v93 = 0u, v94 = 0u;
  uint v96 = 0u, v98 = 0u, v102 = 0u, v107 = 0u, v111 = 0u, v112 = 0u, v113 = 0u, v114 = 0u;
  uint v116 = 0u, v118 = 0u, v122 = 0u, v127 = 0u, v131 = 0u, v132 = 0u, v133 = 0u, v134 = 0u;
  uint v136 = 0u, v138 = 0u, v142 = 0u, v147 = 0u, v151 = 0u, v152 = 0u, v153 = 0u, v154 = 0u;
  uint v156 = 0u, v158 = 0u, v162 = 0u, v171 = 0u, v172 = 0u, v173 = 0u, v175 = 0u, v177 = 0u;
  uint v179 = 0u, v188 = 0u, v189 = 0u, v190 = 0u, v191 = 0u;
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
          case 0u: {  // bb0 [0x0, 0x34)
            // 0x0
            uint v0 = vi_launch.kernarg_base_lo;
            uint v1 = vi_launch.kernarg_base_hi;
            v2 = vi_group.x ^ VI_SALT(2u);
            v3 = vi_local.x ^ VI_SALT(3u);
            v4 = vi_launch_exec ^ VI_SALT(4u);
            // 0x4
            uint64_t v5 = (uint64_t(v0) | (uint64_t(v1) << 32));
            uint64_t v6 = v5 + 0x10ull;
            uint v7 = vi_sload(v6, 0x4u);
            uint64_t v8 = v6 + 0x4ull;
            v9 = vi_sload(v8, 0x4u) ^ VI_SALT(9u);
            // 0xc
            uint64_t v10 = (uint64_t(v0) | (uint64_t(v1) << 32));
            v11 = vi_sload(v10, 0xCu) ^ VI_SALT(11u);
            uint64_t v12 = v10 + 0x4ull;
            v13 = vi_sload(v12, 0xCu) ^ VI_SALT(13u);
            uint64_t v14 = v10 + 0x8ull;
            v15 = vi_sload(v14, 0xCu) ^ VI_SALT(15u);
            uint64_t v16 = v10 + 0xCull;
            v17 = vi_sload(v16, 0xCu) ^ VI_SALT(17u);
            // 0x1c
            uint64_t v18 = uint64_t(v9);
            uint64_t v19 = uint64_t(v2);
            uint64_t v20 = v19 * v18;
            uint64_t v21 = (uint64_t(v3) | (uint64_t(0u) << 32));
            uint64_t v22 = v20 + v21;
            v23 = uint(v22) ^ VI_SALT(23u);
            uint v24 = uint(v22 >> 32);
            // 0x24
            v25 = (vi_active(v4) ? 0x0u : v24) ^ VI_SALT(25u);
            // 0x28
            uint v26 = (v7 > v23 ? 1u : 0u);
            v27 = (WaveActiveBallot(vi_active(v4) && v26 != 0u).x) ^ VI_SALT(27u);
            // 0x30
            uint v28 = (v27 == 0x0u ? 1u : 0u);
            if (v28 != 0u) {
              v51 = v23 ^ VI_SALT(51u);
              v52 = v25 ^ VI_SALT(52u);
              vi_block = 2u;
            } else {
              vi_block = 1u;
            }
            break;
          }
          case 1u: {  // bb1 [0x34, 0x54)
            // 0x34
            uint v29 = (vi_active(v27) ? 0x0u : v25);
            // 0x38
            uint64_t v30 = (uint64_t(v23) | (uint64_t(v29) << 32));
            uint64_t v31 = (v30 << 0x2u);
            uint v32 = uint(v31);
            uint v33 = (vi_active(v27) ? v32 : v23);
            uint v34 = uint(v31 >> 32);
            uint v35 = (vi_active(v27) ? v34 : v29);
            // 0x40
            uint v36 = v11 + v33;
            uint v37 = (vi_active(v27) ? v36 : v33);
            uint v38 = (v36 < v11 ? 1u : 0u);
            uint v39 = WaveActiveBallot(vi_active(v27) && v38 != 0u).x;
            // 0x48
            uint64_t v40 = uint64_t(v13);
            uint64_t v41 = uint64_t(v35);
            uint v42 = ((v39 >> WaveGetLaneIndex()) & 1u);
            uint64_t v43 = uint64_t(v42);
            uint64_t v44 = v40 + v41;
            uint64_t v45 = v44 + v43;
            uint v46 = uint(v45);
            uint v47 = (vi_active(v27) ? v46 : v35);
            // 0x4c
            uint64_t v48 = (uint64_t(v37) | (uint64_t(v47) << 32));
            uint v49 = vi_gload(v48, 4u, v27, 0x4Cu);
            uint v50 = (vi_active(v27) ? v49 : v47);
            v51 = v37 ^ VI_SALT(51u);
            v52 = v50 ^ VI_SALT(52u);
            vi_block = 2u;
            break;
          }
          case 2u: {  // bb2 [0x54, 0x94)
            // 0x54
            v53 = (v27 | v4) ^ VI_SALT(53u);
            // 0x58
            v54 = (0x40u | v3) ^ VI_SALT(54u);
            // 0x5c
            uint v55 = (0x40u > v3 ? 1u : 0u);
            v56 = (WaveActiveBallot(vi_active(v53) && v55 != 0u).x) ^ VI_SALT(56u);
            // 0x60
            uint v57 = (v3 << 0x2u);
            v58 = (vi_active(v53) ? v57 : v51) ^ VI_SALT(58u);
            // 0x64
            uint v59 = (v9 > v54 ? 1u : 0u);
            v60 = (WaveActiveBallot(vi_active(v53) && v59 != 0u).x) ^ VI_SALT(60u);
            // 0x70
            vi_lds_store(v58, v52, v53, 0x70u);
            // 0x7c
            vi_block = 19u;
            vi_state = VI_AT_BARRIER;
            break;
          }
          case 19u: {  // bb2, after s_barrier at 0x7c
            // 0x80
            uint v61 = (v56 & v60);
            // 0x8c
            v62 = (v61 & v53) ^ VI_SALT(62u);
            // 0x90
            uint v63 = (v62 == 0x0u ? 1u : 0u);
            if (v63 != 0u) {
              v72 = v52 ^ VI_SALT(72u);
              v73 = v54 ^ VI_SALT(73u);
              vi_block = 4u;
            } else {
              vi_block = 3u;
            }
            break;
          }
          case 3u: {  // bb3 [0x94, 0xb8)
            // 0x94
            uint v64 = (v54 << 0x2u);
            uint v65 = (vi_active(v62) ? v64 : v52);
            // 0x98
            uint v66 = vi_lds_load(v58, v62, 0x98u);
            v67 = (vi_active(v62) ? v66 : v54) ^ VI_SALT(67u);
            // 0xa0
            uint v68 = vi_lds_load(v65, v62, 0xA0u);
            uint v69 = (vi_active(v62) ? v68 : v65);
            // 0xac
            uint v70 = v69 + v67;
            v71 = (vi_active(v62) ? v70 : v69) ^ VI_SALT(71u);
            vi_block = 20u;
            vi_state = VI_AT_SYNC;
            break;
          }
          case 20u: {  // bb3, after the LDS sync point before 0xb0
            // 0xb0
            vi_lds_store(v58, v71, v62, 0xB0u);
            v72 = v71 ^ VI_SALT(72u);
            v73 = v67 ^ VI_SALT(73u);
            vi_block = 4u;
            break;
          }
          case 4u: {  // bb4 [0xb8, 0xe8)
            // 0xb8
            v74 = (v62 | v53) ^ VI_SALT(74u);
            // 0xbc
            uint v75 = (0x20u | v3);
            v76 = (vi_active(v74) ? v75 : v72) ^ VI_SALT(76u);
            // 0xc0
            uint v77 = (0x20u > v3 ? 1u : 0u);
            v78 = (WaveActiveBallot(vi_active(v74) && v77 != 0u).x) ^ VI_SALT(78u);
            // 0xc8
            vi_block = 21u;
            vi_state = VI_AT_BARRIER;
            break;
          }
          case 21u: {  // bb4, after s_barrier at 0xc8
            // 0xd4
            uint v79 = (v9 > v76 ? 1u : 0u);
            uint v80 = WaveActiveBallot(vi_active(v74) && v79 != 0u).x;
            // 0xdc
            uint v81 = (v78 & v80);
            // 0xe0
            v82 = (v81 & v74) ^ VI_SALT(82u);
            // 0xe4
            uint v83 = (v82 == 0x0u ? 1u : 0u);
            if (v83 != 0u) {
              v92 = v76 ^ VI_SALT(92u);
              v93 = v73 ^ VI_SALT(93u);
              vi_block = 6u;
            } else {
              vi_block = 5u;
            }
            break;
          }
          case 5u: {  // bb5 [0xe8, 0x10c)
            // 0xe8
            uint v84 = (v76 << 0x2u);
            uint v85 = (vi_active(v82) ? v84 : v76);
            // 0xec
            uint v86 = vi_lds_load(v58, v82, 0xECu);
            v87 = (vi_active(v82) ? v86 : v73) ^ VI_SALT(87u);
            // 0xf4
            uint v88 = vi_lds_load(v85, v82, 0xF4u);
            uint v89 = (vi_active(v82) ? v88 : v85);
            // 0x100
            uint v90 = v89 + v87;
            v91 = (vi_active(v82) ? v90 : v89) ^ VI_SALT(91u);
            vi_block = 22u;
            vi_state = VI_AT_SYNC;
            break;
          }
          case 22u: {  // bb5, after the LDS sync point before 0x104
            // 0x104
            vi_lds_store(v58, v91, v82, 0x104u);
            v92 = v91 ^ VI_SALT(92u);
            v93 = v87 ^ VI_SALT(93u);
            vi_block = 6u;
            break;
          }
          case 6u: {  // bb6 [0x10c, 0x13c)
            // 0x10c
            v94 = (v82 | v74) ^ VI_SALT(94u);
            // 0x110
            uint v95 = (0x10u | v3);
            v96 = (vi_active(v94) ? v95 : v92) ^ VI_SALT(96u);
            // 0x114
            uint v97 = (0x10u > v3 ? 1u : 0u);
            v98 = (WaveActiveBallot(vi_active(v94) && v97 != 0u).x) ^ VI_SALT(98u);
            // 0x11c
            vi_block = 23u;
            vi_state = VI_AT_BARRIER;
            break;
          }
          case 23u: {  // bb6, after s_barrier at 0x11c
            // 0x128
            uint v99 = (v9 > v96 ? 1u : 0u);
            uint v100 = WaveActiveBallot(vi_active(v94) && v99 != 0u).x;
            // 0x130
            uint v101 = (v98 & v100);
            // 0x134
            v102 = (v101 & v94) ^ VI_SALT(102u);
            // 0x138
            uint v103 = (v102 == 0x0u ? 1u : 0u);
            if (v103 != 0u) {
              v112 = v96 ^ VI_SALT(112u);
              v113 = v93 ^ VI_SALT(113u);
              vi_block = 8u;
            } else {
              vi_block = 7u;
            }
            break;
          }
          case 7u: {  // bb7 [0x13c, 0x160)
            // 0x13c
            uint v104 = (v96 << 0x2u);
            uint v105 = (vi_active(v102) ? v104 : v96);
            // 0x140
            uint v106 = vi_lds_load(v58, v102, 0x140u);
            v107 = (vi_active(v102) ? v106 : v93) ^ VI_SALT(107u);
            // 0x148
            uint v108 = vi_lds_load(v105, v102, 0x148u);
            uint v109 = (vi_active(v102) ? v108 : v105);
            // 0x154
            uint v110 = v109 + v107;
            v111 = (vi_active(v102) ? v110 : v109) ^ VI_SALT(111u);
            vi_block = 24u;
            vi_state = VI_AT_SYNC;
            break;
          }
          case 24u: {  // bb7, after the LDS sync point before 0x158
            // 0x158
            vi_lds_store(v58, v111, v102, 0x158u);
            v112 = v111 ^ VI_SALT(112u);
            v113 = v107 ^ VI_SALT(113u);
            vi_block = 8u;
            break;
          }
          case 8u: {  // bb8 [0x160, 0x190)
            // 0x160
            v114 = (v102 | v94) ^ VI_SALT(114u);
            // 0x164
            uint v115 = (0x8u | v3);
            v116 = (vi_active(v114) ? v115 : v112) ^ VI_SALT(116u);
            // 0x168
            uint v117 = (0x8u > v3 ? 1u : 0u);
            v118 = (WaveActiveBallot(vi_active(v114) && v117 != 0u).x) ^ VI_SALT(118u);
            // 0x170
            vi_block = 25u;
            vi_state = VI_AT_BARRIER;
            break;
          }
          case 25u: {  // bb8, after s_barrier at 0x170
            // 0x17c
            uint v119 = (v9 > v116 ? 1u : 0u);
            uint v120 = WaveActiveBallot(vi_active(v114) && v119 != 0u).x;
            // 0x184
            uint v121 = (v118 & v120);
            // 0x188
            v122 = (v121 & v114) ^ VI_SALT(122u);
            // 0x18c
            uint v123 = (v122 == 0x0u ? 1u : 0u);
            if (v123 != 0u) {
              v132 = v116 ^ VI_SALT(132u);
              v133 = v113 ^ VI_SALT(133u);
              vi_block = 10u;
            } else {
              vi_block = 9u;
            }
            break;
          }
          case 9u: {  // bb9 [0x190, 0x1b4)
            // 0x190
            uint v124 = (v116 << 0x2u);
            uint v125 = (vi_active(v122) ? v124 : v116);
            // 0x194
            uint v126 = vi_lds_load(v58, v122, 0x194u);
            v127 = (vi_active(v122) ? v126 : v113) ^ VI_SALT(127u);
            // 0x19c
            uint v128 = vi_lds_load(v125, v122, 0x19Cu);
            uint v129 = (vi_active(v122) ? v128 : v125);
            // 0x1a8
            uint v130 = v129 + v127;
            v131 = (vi_active(v122) ? v130 : v129) ^ VI_SALT(131u);
            vi_block = 26u;
            vi_state = VI_AT_SYNC;
            break;
          }
          case 26u: {  // bb9, after the LDS sync point before 0x1ac
            // 0x1ac
            vi_lds_store(v58, v131, v122, 0x1ACu);
            v132 = v131 ^ VI_SALT(132u);
            v133 = v127 ^ VI_SALT(133u);
            vi_block = 10u;
            break;
          }
          case 10u: {  // bb10 [0x1b4, 0x1e4)
            // 0x1b4
            v134 = (v122 | v114) ^ VI_SALT(134u);
            // 0x1b8
            uint v135 = (0x4u | v3);
            v136 = (vi_active(v134) ? v135 : v132) ^ VI_SALT(136u);
            // 0x1bc
            uint v137 = (0x4u > v3 ? 1u : 0u);
            v138 = (WaveActiveBallot(vi_active(v134) && v137 != 0u).x) ^ VI_SALT(138u);
            // 0x1c4
            vi_block = 27u;
            vi_state = VI_AT_BARRIER;
            break;
          }
          case 27u: {  // bb10, after s_barrier at 0x1c4
            // 0x1d0
            uint v139 = (v9 > v136 ? 1u : 0u);
            uint v140 = WaveActiveBallot(vi_active(v134) && v139 != 0u).x;
            // 0x1d8
            uint v141 = (v138 & v140);
            // 0x1dc
            v142 = (v141 & v134) ^ VI_SALT(142u);
            // 0x1e0
            uint v143 = (v142 == 0x0u ? 1u : 0u);
            if (v143 != 0u) {
              v152 = v136 ^ VI_SALT(152u);
              v153 = v133 ^ VI_SALT(153u);
              vi_block = 12u;
            } else {
              vi_block = 11u;
            }
            break;
          }
          case 11u: {  // bb11 [0x1e4, 0x208)
            // 0x1e4
            uint v144 = (v136 << 0x2u);
            uint v145 = (vi_active(v142) ? v144 : v136);
            // 0x1e8
            uint v146 = vi_lds_load(v58, v142, 0x1E8u);
            v147 = (vi_active(v142) ? v146 : v133) ^ VI_SALT(147u);
            // 0x1f0
            uint v148 = vi_lds_load(v145, v142, 0x1F0u);
            uint v149 = (vi_active(v142) ? v148 : v145);
            // 0x1fc
            uint v150 = v149 + v147;
            v151 = (vi_active(v142) ? v150 : v149) ^ VI_SALT(151u);
            vi_block = 28u;
            vi_state = VI_AT_SYNC;
            break;
          }
          case 28u: {  // bb11, after the LDS sync point before 0x200
            // 0x200
            vi_lds_store(v58, v151, v142, 0x200u);
            v152 = v151 ^ VI_SALT(152u);
            v153 = v147 ^ VI_SALT(153u);
            vi_block = 12u;
            break;
          }
          case 12u: {  // bb12 [0x208, 0x238)
            // 0x208
            v154 = (v142 | v134) ^ VI_SALT(154u);
            // 0x20c
            uint v155 = (0x2u | v3);
            v156 = (vi_active(v154) ? v155 : v152) ^ VI_SALT(156u);
            // 0x210
            uint v157 = (0x2u > v3 ? 1u : 0u);
            v158 = (WaveActiveBallot(vi_active(v154) && v157 != 0u).x) ^ VI_SALT(158u);
            // 0x218
            vi_block = 29u;
            vi_state = VI_AT_BARRIER;
            break;
          }
          case 29u: {  // bb12, after s_barrier at 0x218
            // 0x224
            uint v159 = (v9 > v156 ? 1u : 0u);
            uint v160 = WaveActiveBallot(vi_active(v154) && v159 != 0u).x;
            // 0x22c
            uint v161 = (v158 & v160);
            // 0x230
            v162 = (v161 & v154) ^ VI_SALT(162u);
            // 0x234
            uint v163 = (v162 == 0x0u ? 1u : 0u);
            if (v163 != 0u) {
              v172 = v156 ^ VI_SALT(172u);
              vi_block = 14u;
            } else {
              vi_block = 13u;
            }
            break;
          }
          case 13u: {  // bb13 [0x238, 0x25c)
            // 0x238
            uint v164 = (v156 << 0x2u);
            uint v165 = (vi_active(v162) ? v164 : v156);
            // 0x23c
            uint v166 = vi_lds_load(v58, v162, 0x23Cu);
            uint v167 = (vi_active(v162) ? v166 : v153);
            // 0x244
            uint v168 = vi_lds_load(v165, v162, 0x244u);
            uint v169 = (vi_active(v162) ? v168 : v165);
            // 0x250
            uint v170 = v169 + v167;
            v171 = (vi_active(v162) ? v170 : v169) ^ VI_SALT(171u);
            vi_block = 30u;
            vi_state = VI_AT_SYNC;
            break;
          }
          case 30u: {  // bb13, after the LDS sync point before 0x254
            // 0x254
            vi_lds_store(v58, v171, v162, 0x254u);
            v172 = v171 ^ VI_SALT(172u);
            vi_block = 14u;
            break;
          }
          case 14u: {  // bb14 [0x25c, 0x288)
            // 0x25c
            v173 = (v162 | v154) ^ VI_SALT(173u);
            // 0x260
            uint v174 = (0x0u == v3 ? 1u : 0u);
            v175 = (WaveActiveBallot(vi_active(v173) && v174 != 0u).x) ^ VI_SALT(175u);
            // 0x264
            uint v176 = (v9 > 0x1u ? 1u : 0u);
            // 0x26c
            v177 = (v176 != 0u ? 0xFFFFFFFFu : 0x0u) ^ VI_SALT(177u);
            // 0x270
            vi_block = 31u;
            vi_state = VI_AT_BARRIER;
            break;
          }
          case 31u: {  // bb14, after s_barrier at 0x270
            // 0x274
            uint v178 = (v175 & v177);
            // 0x280
            v179 = (v178 & v173) ^ VI_SALT(179u);
            // 0x284
            uint v180 = (v179 == 0x0u ? 1u : 0u);
            if (v180 != 0u) {
              v189 = v3 ^ VI_SALT(189u);
              vi_block = 16u;
            } else {
              vi_block = 15u;
            }
            break;
          }
          case 15u: {  // bb15 [0x288, 0x2ac)
            // 0x288
            uint v181 = (vi_active(v179) ? 0x0u : v3);
            // 0x28c
            uint v182 = vi_lds_load(v58, v179, 0x28Cu);
            uint v183 = (vi_active(v179) ? v182 : v172);
            // 0x294
            uint v184 = v181 + 0x4u;
            uint v185 = vi_lds_load(v184, v179, 0x294u);
            uint v186 = (vi_active(v179) ? v185 : v181);
            // 0x2a0
            uint v187 = v186 + v183;
            v188 = (vi_active(v179) ? v187 : v186) ^ VI_SALT(188u);
            vi_block = 32u;
            vi_state = VI_AT_SYNC;
            break;
          }
          case 32u: {  // bb15, after the LDS sync point before 0x2a4
            // 0x2a4
            vi_lds_store(v58, v188, v179, 0x2A4u);
            v189 = v188 ^ VI_SALT(189u);
            vi_block = 16u;
            break;
          }
          case 16u: {  // bb16 [0x2ac, 0x2c8)
            // 0x2ac
            v190 = (v179 | v173) ^ VI_SALT(190u);
            // 0x2b4
            vi_block = 33u;
            vi_state = VI_AT_BARRIER;
            break;
          }
          case 33u: {  // bb16, after s_barrier at 0x2b4
            // 0x2c0
            v191 = (v175 & v190) ^ VI_SALT(191u);
            // 0x2c4
            uint v192 = (v191 == 0x0u ? 1u : 0u);
            vi_block = v192 != 0u ? 18u : 17u;
            break;
          }
          case 17u: {  // bb17 [0x2c8, 0x2f0)
            // 0x2c8
            uint v193 = (vi_active(v191) ? 0x0u : v189);
            // 0x2d0
            uint64_t v194 = (uint64_t(v2) | (uint64_t(0x0u) << 32));
            uint64_t v195 = (v194 << 0x2u);
            uint v196 = uint(v195);
            uint v197 = uint(v195 >> 32);
            // 0x2d4
            uint64_t v198 = uint64_t(v196);
            uint64_t v199 = uint64_t(v15);
            uint64_t v200 = v199 + v198;
            uint v201 = uint(v200);
            uint v202 = uint(v200 >> 32);
            uint v203 = (v202 != 0x0u ? 1u : 0u);
            // 0x2d8
            uint v204 = vi_lds_load(v193, v191, 0x2D8u);
            uint v205 = (vi_active(v191) ? v204 : v58);
            // 0x2e0
            uint64_t v206 = uint64_t(v197);
            uint64_t v207 = uint64_t(v17);
            uint64_t v208 = v207 + v206;
            uint64_t v209 = uint64_t(v203);
            uint64_t v210 = v208 + v209;
            uint v211 = uint(v210);
            // 0x2e8
            uint64_t v212 = uint64_t(v193);
            uint64_t v213 = (uint64_t(v201) | (uint64_t(v211) << 32));
            uint64_t v214 = v213 + v212;
            vi_gstore(v214, v205, 4u, v191, 0x2E8u);
            vi_block = 18u;
            break;
          }
          case 18u: {  // bb18 [0x2f0, 0x2f4)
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
