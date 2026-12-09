
k04_f32_alu.o:	file format elf64-amdgpu

Disassembly of section .text:

0000000000000000 <k04_f32_alu>:
	s_load_dwordx2 s[0:1], s[4:5], 0x20                        // 000000000000: F4040002 FA000020
	s_waitcnt lgkmcnt(0)                                       // 000000000008: BF8CC07F
	v_mad_u64_u32 v[0:1], null, s6, s1, v[0:1]                 // 00000000000C: D5767D00 04000206
	v_cmp_gt_u32_e32 vcc_lo, s0, v0                            // 000000000014: 7D880000
	s_and_saveexec_b32 s0, vcc_lo                              // 000000000018: BE803C6A
	s_cbranch_execz 49                                         // 00000000001C: BF880031 <k04_f32_alu+0xe4>
	s_load_dwordx8 s[0:7], s[4:5], null                        // 000000000020: F40C0002 FA000000
	v_mov_b32_e32 v1, 0                                        // 000000000028: 7E020280
	v_lshlrev_b64 v[2:3], 2, v[0:1]                            // 00000000002C: D6FF0002 00020082
	v_lshlrev_b32_e32 v0, 3, v0                                // 000000000034: 34000083
	v_lshlrev_b64 v[0:1], 2, v[0:1]                            // 000000000038: D6FF0000 00020082
	s_waitcnt lgkmcnt(0)                                       // 000000000040: BF8CC07F
	v_add_co_u32 v4, vcc_lo, s0, v2                            // 000000000044: D70F6A04 00020400
	v_add_co_ci_u32_e32 v5, vcc_lo, s1, v3, vcc_lo             // 00000000004C: 500A0601
	v_add_co_u32 v6, vcc_lo, s2, v2                            // 000000000050: D70F6A06 00020402
	v_add_co_ci_u32_e32 v7, vcc_lo, s3, v3, vcc_lo             // 000000000058: 500E0603
	v_add_co_u32 v2, vcc_lo, s4, v2                            // 00000000005C: D70F6A02 00020404
	v_add_co_ci_u32_e32 v3, vcc_lo, s5, v3, vcc_lo             // 000000000064: 50060605
	global_load_dword v10, v[4:5], off                         // 000000000068: DC308000 0A7D0004
	global_load_dword v11, v[6:7], off                         // 000000000070: DC308000 0B7D0006
	global_load_dword v2, v[2:3], off                          // 000000000078: DC308000 027D0002
	v_add_co_u32 v8, vcc_lo, s6, v0                            // 000000000080: D70F6A08 00020006
	v_add_co_ci_u32_e32 v9, vcc_lo, s7, v1, vcc_lo             // 000000000088: 50120207
	s_waitcnt vmcnt(2)                                         // 00000000008C: BF8C3F72
	v_max_f32_e32 v6, v10, v10                                 // 000000000090: 200C150A
	s_waitcnt vmcnt(1)                                         // 000000000094: BF8C3F71
	v_max_f32_e32 v3, v11, v11                                 // 000000000098: 2006170B
	v_mul_f32_e32 v7, 4.0, v10                                 // 00000000009C: 100E14F6
	s_waitcnt vmcnt(0)                                         // 0000000000A0: BF8C3F70
	v_fma_f32 v4, |v10|, |v11|, v2                             // 0000000000A4: D54B0304 040A170A
	v_and_b32_e32 v0, 0x7fffffff, v10                          // 0000000000AC: 360014FF 7FFFFFFF
	v_bfi_b32 v1, 0x7fffffff, v2, v10                          // 0000000000B4: D54A0001 042A04FF 7FFFFFFF
	v_min_f32_e32 v5, v6, v3                                   // 0000000000C0: 1E0A0706
	v_max_f32_e32 v6, v6, v3                                   // 0000000000C4: 200C0706
	v_floor_f32_e32 v7, v7                                     // 0000000000C8: 7E0E4907
	v_mul_f32_e32 v2, v10, v11                                 // 0000000000CC: 1004170A
	v_sub_f32_e32 v3, v10, v11                                 // 0000000000D0: 0806170A
	global_store_dwordx4 v[8:9], v[4:7], off                   // 0000000000D4: DC788000 007D0408
	global_store_dwordx4 v[8:9], v[0:3], off offset:16         // 0000000000DC: DC788010 007D0008
	s_endpgm                                                   // 0000000000E4: BF810000
	s_code_end                                                 // 0000000000E8: BF9F0000
	s_code_end                                                 // 0000000000EC: BF9F0000
	s_code_end                                                 // 0000000000F0: BF9F0000
	s_code_end                                                 // 0000000000F4: BF9F0000
	s_code_end                                                 // 0000000000F8: BF9F0000
	s_code_end                                                 // 0000000000FC: BF9F0000
	s_code_end                                                 // 000000000100: BF9F0000
	s_code_end                                                 // 000000000104: BF9F0000
	s_code_end                                                 // 000000000108: BF9F0000
	s_code_end                                                 // 00000000010C: BF9F0000
	s_code_end                                                 // 000000000110: BF9F0000
	s_code_end                                                 // 000000000114: BF9F0000
	s_code_end                                                 // 000000000118: BF9F0000
	s_code_end                                                 // 00000000011C: BF9F0000
	s_code_end                                                 // 000000000120: BF9F0000
	s_code_end                                                 // 000000000124: BF9F0000
	s_code_end                                                 // 000000000128: BF9F0000
	s_code_end                                                 // 00000000012C: BF9F0000
	s_code_end                                                 // 000000000130: BF9F0000
	s_code_end                                                 // 000000000134: BF9F0000
	s_code_end                                                 // 000000000138: BF9F0000
	s_code_end                                                 // 00000000013C: BF9F0000
	s_code_end                                                 // 000000000140: BF9F0000
	s_code_end                                                 // 000000000144: BF9F0000
	s_code_end                                                 // 000000000148: BF9F0000
	s_code_end                                                 // 00000000014C: BF9F0000
	s_code_end                                                 // 000000000150: BF9F0000
	s_code_end                                                 // 000000000154: BF9F0000
	s_code_end                                                 // 000000000158: BF9F0000
	s_code_end                                                 // 00000000015C: BF9F0000
	s_code_end                                                 // 000000000160: BF9F0000
	s_code_end                                                 // 000000000164: BF9F0000
	s_code_end                                                 // 000000000168: BF9F0000
	s_code_end                                                 // 00000000016C: BF9F0000
	s_code_end                                                 // 000000000170: BF9F0000
	s_code_end                                                 // 000000000174: BF9F0000
	s_code_end                                                 // 000000000178: BF9F0000
	s_code_end                                                 // 00000000017C: BF9F0000
	s_code_end                                                 // 000000000180: BF9F0000
	s_code_end                                                 // 000000000184: BF9F0000
	s_code_end                                                 // 000000000188: BF9F0000
	s_code_end                                                 // 00000000018C: BF9F0000
	s_code_end                                                 // 000000000190: BF9F0000
	s_code_end                                                 // 000000000194: BF9F0000
	s_code_end                                                 // 000000000198: BF9F0000
	s_code_end                                                 // 00000000019C: BF9F0000
	s_code_end                                                 // 0000000001A0: BF9F0000
	s_code_end                                                 // 0000000001A4: BF9F0000
	s_code_end                                                 // 0000000001A8: BF9F0000
	s_code_end                                                 // 0000000001AC: BF9F0000
	s_code_end                                                 // 0000000001B0: BF9F0000
	s_code_end                                                 // 0000000001B4: BF9F0000
	s_code_end                                                 // 0000000001B8: BF9F0000
	s_code_end                                                 // 0000000001BC: BF9F0000
