// k04_f32_alu: RDNA2 gfx1030 wave32 kernel translated by vi_gpu_xlat (b2_backend). Generated; do not edit.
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

// FLOAT_DENORM_MODE_32 = 3 (COMPUTE_PGM_RSRC1 17:16): 0 flush in+out, 1 out, 2 in, 3 none.
static const bool VI_FLUSH_IN32 = false;
static const bool VI_FLUSH_OUT32 = false;
uint vi_flush32(uint b) { return (b & 0x7F800000u) == 0u ? b & 0x80000000u : b; }
uint vi_f32_in(uint b) { return VI_FLUSH_IN32 ? vi_flush32(b) : b; }
uint vi_f32_out(uint b) { return VI_FLUSH_OUT32 ? vi_flush32(b) : b; }
static const bool VI_IEEE = true;  // COMPUTE_PGM_RSRC1 ENABLE_IEEE_MODE (bit 23)

bool vi_is_nan32(uint b) { return (b & 0x7F800000u) == 0x7F800000u && (b & 0x7FFFFFu) != 0u; }
// A NaN result is the first NaN operand, quieted, else the default NaN (B2 NaN rule, ir.h).
uint vi_nan32(uint r, uint a, uint b, uint c) {
  if (!vi_is_nan32(r)) return r;
  if (vi_is_nan32(a)) return a | 0x400000u;
  if (vi_is_nan32(b)) return b | 0x400000u;
  if (vi_is_nan32(c)) return c | 0x400000u;
  return 0xFFC00000u;
}

uint vi_fsub(uint a, uint b) {
  a = vi_f32_in(a);
  b = vi_f32_in(b);
  precise float r = asfloat(a) - asfloat(b);
  return vi_f32_out(vi_nan32(asuint(r), a, b, 0u));
}

uint vi_fmul(uint a, uint b) {
  a = vi_f32_in(a);
  b = vi_f32_in(b);
  precise float r = asfloat(a) * asfloat(b);
  return vi_f32_out(vi_nan32(asuint(r), a, b, 0u));
}

uint vi_ffloor(uint a) {
  a = vi_f32_in(a);
  precise float r = floor(asfloat(a));
  return vi_f32_out(vi_nan32(asuint(r), a, 0u, 0u));
}

// Total order of non-NaN binary32 bits as unsigned keys (the zero pair is decided before the keys are compared).
uint vi_order32(uint b) { return (b & 0x80000000u) != 0u ? ~b : b | 0x80000000u; }
// V_MIN_F32 / V_MAX_F32 pseudo-code (RDNA2 ISA guide §12.7, p.132-133), as the B2 interpreter runs it.
uint vi_fminmax(uint a, uint b, bool is_max) {
  a = vi_f32_in(a);
  b = vi_f32_in(b);
  uint r;
  if (VI_IEEE && vi_is_nan32(a) && (a & 0x400000u) == 0u) r = a | 0x400000u;
  else if (VI_IEEE && vi_is_nan32(b) && (b & 0x400000u) == 0u) r = b | 0x400000u;
  else if (vi_is_nan32(a)) r = b;
  else if (vi_is_nan32(b)) r = a;
  else if (a == 0x00000000u && b == 0x80000000u) r = is_max ? a : b;
  else if (a == 0x80000000u && b == 0x00000000u) r = is_max ? b : a;
  else if (is_max) r = (VI_IEEE ? vi_order32(a) >= vi_order32(b) : vi_order32(a) > vi_order32(b)) ? a : b;
  else r = vi_order32(a) < vi_order32(b) ? a : b;
  return vi_f32_out(r);
}

// Fused f32 multiply-add, correctly rounded. HLSL has no f32 fma (fma() is binary64 only, mad() may be unfused):
// the product is exact in binary64 (24 + 24 significand bits); the binary64 sum is made round-to-odd with its exact
// TwoSum error term (Knuth, TAOCP vol. 2, 4.2.2); rounding a round-to-odd binary64 value to binary32 is correctly
// rounded because 53 >= 24 + 2 (Boldo and Melquiond, "Emulation of FMA and correctly rounded sums: proved
// algorithms using rounding to odd", IEEE Trans. Computers 57(4), 2008).
uint vi_fma(uint a, uint b, uint c) {
  a = vi_f32_in(a);
  b = vi_f32_in(b);
  c = vi_f32_in(c);
  precise double x = double(asfloat(a)) * double(asfloat(b));
  precise double y = double(asfloat(c));
  precise double s = x + y;
  precise double t = s - x;
  precise double e = (x - (s - t)) + (y - t);
  uint lo;
  uint hi;
  asuint(s, lo, hi);
  if ((hi & 0x7FF00000u) != 0x7FF00000u && e != 0.0 && (lo & 1u) == 0u) {
    uint64_t bits = (uint64_t(hi) << 32) | lo;
    bits += (e > 0.0) == (s > 0.0) ? 1ull : 0xFFFFFFFFFFFFFFFFull;  // one binary64 ulp toward x + y
    s = asdouble(uint(bits), uint(bits >> 32));
  }
  precise float r = float(s);
  return vi_f32_out(vi_nan32(asuint(r), a, b, c));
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
  uint v0 = 0u, v1 = 0u, v16 = 0u, v17 = 0u, v20 = 0u;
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
          case 0u: {  // bb0 [0x0, 0x20)
            // 0x0
            v0 = vi_launch.kernarg_base_lo ^ VI_SALT(0u);
            v1 = vi_launch.kernarg_base_hi ^ VI_SALT(1u);
            uint v2 = vi_group.x;
            uint v3 = vi_local.x;
            uint v4 = vi_launch_exec;
            uint64_t v5 = (uint64_t(v0) | (uint64_t(v1) << 32));
            uint64_t v6 = v5 + 0x20ull;
            uint v7 = vi_sload(v6, 0x0u);
            uint64_t v8 = v6 + 0x4ull;
            uint v9 = vi_sload(v8, 0x0u);
            // 0xc
            uint64_t v10 = uint64_t(v9);
            uint64_t v11 = uint64_t(v2);
            uint64_t v12 = v11 * v10;
            uint64_t v13 = (uint64_t(v3) | (uint64_t(0u) << 32));
            uint64_t v14 = v12 + v13;
            uint v15 = uint(v14);
            v16 = (vi_active(v4) ? v15 : v3) ^ VI_SALT(16u);
            v17 = uint(v14 >> 32) ^ VI_SALT(17u);
            // 0x14
            uint v18 = (v7 > v16 ? 1u : 0u);
            uint v19 = WaveActiveBallot(vi_active(v4) && v18 != 0u).x;
            // 0x18
            v20 = (v19 & v4) ^ VI_SALT(20u);
            // 0x1c
            uint v21 = (v20 == 0x0u ? 1u : 0u);
            vi_block = v21 != 0u ? 2u : 1u;
            break;
          }
          case 1u: {  // bb1 [0x20, 0xe4)
            // 0x20
            uint64_t v22 = (uint64_t(v0) | (uint64_t(v1) << 32));
            uint v23 = vi_sload(v22, 0x20u);
            uint64_t v24 = v22 + 0x4ull;
            uint v25 = vi_sload(v24, 0x20u);
            uint64_t v26 = v22 + 0x8ull;
            uint v27 = vi_sload(v26, 0x20u);
            uint64_t v28 = v22 + 0xCull;
            uint v29 = vi_sload(v28, 0x20u);
            uint64_t v30 = v22 + 0x10ull;
            uint v31 = vi_sload(v30, 0x20u);
            uint64_t v32 = v22 + 0x14ull;
            uint v33 = vi_sload(v32, 0x20u);
            uint64_t v34 = v22 + 0x18ull;
            uint v35 = vi_sload(v34, 0x20u);
            uint64_t v36 = v22 + 0x1Cull;
            uint v37 = vi_sload(v36, 0x20u);
            // 0x28
            uint v38 = (vi_active(v20) ? 0x0u : v17);
            // 0x2c
            uint64_t v39 = (uint64_t(v16) | (uint64_t(v38) << 32));
            uint64_t v40 = (v39 << 0x2u);
            uint v41 = uint(v40);
            uint v42 = uint(v40 >> 32);
            // 0x34
            uint v43 = (v16 << 0x3u);
            uint v44 = (vi_active(v20) ? v43 : v16);
            // 0x38
            uint64_t v45 = (uint64_t(v44) | (uint64_t(v38) << 32));
            uint64_t v46 = (v45 << 0x2u);
            uint v47 = uint(v46);
            uint v48 = (vi_active(v20) ? v47 : v44);
            uint v49 = uint(v46 >> 32);
            uint v50 = (vi_active(v20) ? v49 : v38);
            // 0x44
            uint v51 = v23 + v41;
            uint v52 = (v51 < v23 ? 1u : 0u);
            uint v53 = WaveActiveBallot(vi_active(v20) && v52 != 0u).x;
            // 0x4c
            uint64_t v54 = uint64_t(v25);
            uint64_t v55 = uint64_t(v42);
            uint v56 = ((v53 >> WaveGetLaneIndex()) & 1u);
            uint64_t v57 = uint64_t(v56);
            uint64_t v58 = v54 + v55;
            uint64_t v59 = v58 + v57;
            uint v60 = uint(v59);
            // 0x50
            uint v61 = v27 + v41;
            uint v62 = (v61 < v27 ? 1u : 0u);
            uint v63 = WaveActiveBallot(vi_active(v20) && v62 != 0u).x;
            // 0x58
            uint64_t v64 = uint64_t(v29);
            uint64_t v65 = uint64_t(v42);
            uint v66 = ((v63 >> WaveGetLaneIndex()) & 1u);
            uint64_t v67 = uint64_t(v66);
            uint64_t v68 = v64 + v65;
            uint64_t v69 = v68 + v67;
            uint v70 = uint(v69);
            // 0x5c
            uint v71 = v31 + v41;
            uint v72 = (vi_active(v20) ? v71 : v41);
            uint v73 = (v71 < v31 ? 1u : 0u);
            uint v74 = WaveActiveBallot(vi_active(v20) && v73 != 0u).x;
            // 0x64
            uint64_t v75 = uint64_t(v33);
            uint64_t v76 = uint64_t(v42);
            uint v77 = ((v74 >> WaveGetLaneIndex()) & 1u);
            uint64_t v78 = uint64_t(v77);
            uint64_t v79 = v75 + v76;
            uint64_t v80 = v79 + v78;
            uint v81 = uint(v80);
            uint v82 = (vi_active(v20) ? v81 : v42);
            // 0x68
            uint64_t v83 = (uint64_t(v51) | (uint64_t(v60) << 32));
            uint v84 = vi_gload(v83, 4u, v20, 0x68u);
            // 0x70
            uint64_t v85 = (uint64_t(v61) | (uint64_t(v70) << 32));
            uint v86 = vi_gload(v85, 4u, v20, 0x70u);
            // 0x78
            uint64_t v87 = (uint64_t(v72) | (uint64_t(v82) << 32));
            uint v88 = vi_gload(v87, 4u, v20, 0x78u);
            uint v89 = (vi_active(v20) ? v88 : v72);
            // 0x80
            uint v90 = v35 + v48;
            uint v91 = (v90 < v35 ? 1u : 0u);
            uint v92 = WaveActiveBallot(vi_active(v20) && v91 != 0u).x;
            // 0x88
            uint64_t v93 = uint64_t(v37);
            uint64_t v94 = uint64_t(v50);
            uint v95 = ((v92 >> WaveGetLaneIndex()) & 1u);
            uint64_t v96 = uint64_t(v95);
            uint64_t v97 = v93 + v94;
            uint64_t v98 = v97 + v96;
            uint v99 = uint(v98);
            // 0x90
            uint v100 = v84;
            uint v101 = v84;
            uint v102 = vi_fminmax(v101, v100, true);
            uint v103 = v102;
            uint v104 = (vi_active(v20) ? v103 : v61);
            // 0x98
            uint v105 = v86;
            uint v106 = v86;
            uint v107 = vi_fminmax(v106, v105, true);
            uint v108 = v107;
            uint v109 = (vi_active(v20) ? v108 : v82);
            // 0x9c
            uint v110 = v84;
            uint v111 = vi_fmul(0x40800000u, v110);
            uint v112 = v111;
            uint v113 = (vi_active(v20) ? v112 : v70);
            // 0xa4
            uint v114 = v89;
            uint v115 = v86;
            uint v116 = (v115 & 0x7FFFFFFFu);
            uint v117 = v84;
            uint v118 = (v117 & 0x7FFFFFFFu);
            uint v119 = vi_fma(v118, v116, v114);
            uint v120 = v119;
            uint v121 = (vi_active(v20) ? v120 : v51);
            // 0xac
            uint v122 = (0x7FFFFFFFu & v84);
            uint v123 = (vi_active(v20) ? v122 : v48);
            // 0xb4
            uint v124 = (0x7FFFFFFFu & v89);
            uint v125 = (0x80000000u & v84);
            uint v126 = (v124 | v125);
            uint v127 = (vi_active(v20) ? v126 : v50);
            // 0xc0
            uint v128 = v109;
            uint v129 = v104;
            uint v130 = vi_fminmax(v129, v128, false);
            uint v131 = v130;
            uint v132 = (vi_active(v20) ? v131 : v60);
            // 0xc4
            uint v133 = v109;
            uint v134 = v104;
            uint v135 = vi_fminmax(v134, v133, true);
            uint v136 = v135;
            uint v137 = (vi_active(v20) ? v136 : v104);
            // 0xc8
            uint v138 = v113;
            uint v139 = vi_ffloor(v138);
            uint v140 = v139;
            uint v141 = (vi_active(v20) ? v140 : v113);
            // 0xcc
            uint v142 = v86;
            uint v143 = v84;
            uint v144 = vi_fmul(v143, v142);
            uint v145 = v144;
            uint v146 = (vi_active(v20) ? v145 : v89);
            // 0xd0
            uint v147 = v86;
            uint v148 = v84;
            uint v149 = vi_fsub(v148, v147);
            uint v150 = v149;
            uint v151 = (vi_active(v20) ? v150 : v109);
            // 0xd4
            uint64_t v152 = (uint64_t(v90) | (uint64_t(v99) << 32));
            vi_gstore(v152, v121, 4u, v20, 0xD4u);
            uint64_t v153 = v152 + 0x4ull;
            vi_gstore(v153, v132, 4u, v20, 0xD4u);
            uint64_t v154 = v152 + 0x8ull;
            vi_gstore(v154, v137, 4u, v20, 0xD4u);
            uint64_t v155 = v152 + 0xCull;
            vi_gstore(v155, v141, 4u, v20, 0xD4u);
            // 0xdc
            uint64_t v156 = (uint64_t(v90) | (uint64_t(v99) << 32));
            uint64_t v157 = v156 + 0x10ull;
            vi_gstore(v157, v123, 4u, v20, 0xDCu);
            uint64_t v158 = v157 + 0x4ull;
            vi_gstore(v158, v127, 4u, v20, 0xDCu);
            uint64_t v159 = v157 + 0x8ull;
            vi_gstore(v159, v146, 4u, v20, 0xDCu);
            uint64_t v160 = v157 + 0xCull;
            vi_gstore(v160, v151, 4u, v20, 0xDCu);
            vi_block = 2u;
            break;
          }
          case 2u: {  // bb2 [0xe4, 0xe8)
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
