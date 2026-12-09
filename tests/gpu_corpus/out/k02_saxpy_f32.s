
k02_saxpy_f32.o:	file format elf64-amdgpu

Disassembly of section .text:

0000000000000000 <k02_saxpy_f32>:
	s_load_dwordx4 s[0:3], s[4:5], 0x10                        // 000000000000: F4080002 FA000010
	s_waitcnt lgkmcnt(0)                                       // 000000000008: BF8CC07F
	v_mad_u64_u32 v[0:1], null, s6, s2, v[0:1]                 // 00000000000C: D5767D00 04000406
	v_cmp_gt_u32_e32 vcc_lo, s1, v0                            // 000000000014: 7D880001
	s_and_saveexec_b32 s1, vcc_lo                              // 000000000018: BE813C6A
	s_cbranch_execz 22                                         // 00000000001C: BF880016 <k02_saxpy_f32+0x78>
	s_load_dwordx4 s[4:7], s[4:5], null                        // 000000000020: F4080102 FA000000
	v_mov_b32_e32 v1, 0                                        // 000000000028: 7E020280
	v_lshlrev_b64 v[0:1], 2, v[0:1]                            // 00000000002C: D6FF0000 00020082
	s_waitcnt lgkmcnt(0)                                       // 000000000034: BF8CC07F
	v_add_co_u32 v2, vcc_lo, s4, v0                            // 000000000038: D70F6A02 00020004
	v_add_co_ci_u32_e32 v3, vcc_lo, s5, v1, vcc_lo             // 000000000040: 50060205
	v_add_co_u32 v0, vcc_lo, s6, v0                            // 000000000044: D70F6A00 00020006
	v_add_co_ci_u32_e32 v1, vcc_lo, s7, v1, vcc_lo             // 00000000004C: 50020207
	global_load_dword v2, v[2:3], off                          // 000000000050: DC308000 027D0002
	global_load_dword v3, v[0:1], off                          // 000000000058: DC308000 037D0000
	s_waitcnt vmcnt(1)                                         // 000000000060: BF8C3F71
	v_mul_f32_e32 v2, s0, v2                                   // 000000000064: 10040400
	s_waitcnt vmcnt(0)                                         // 000000000068: BF8C3F70
	v_add_f32_e32 v2, v2, v3                                   // 00000000006C: 06040702
	global_store_dword v[0:1], v2, off                         // 000000000070: DC708000 007D0200
	s_endpgm                                                   // 000000000078: BF810000
	s_code_end                                                 // 00000000007C: BF9F0000
	s_code_end                                                 // 000000000080: BF9F0000
	s_code_end                                                 // 000000000084: BF9F0000
	s_code_end                                                 // 000000000088: BF9F0000
	s_code_end                                                 // 00000000008C: BF9F0000
	s_code_end                                                 // 000000000090: BF9F0000
	s_code_end                                                 // 000000000094: BF9F0000
	s_code_end                                                 // 000000000098: BF9F0000
	s_code_end                                                 // 00000000009C: BF9F0000
	s_code_end                                                 // 0000000000A0: BF9F0000
	s_code_end                                                 // 0000000000A4: BF9F0000
	s_code_end                                                 // 0000000000A8: BF9F0000
	s_code_end                                                 // 0000000000AC: BF9F0000
	s_code_end                                                 // 0000000000B0: BF9F0000
	s_code_end                                                 // 0000000000B4: BF9F0000
	s_code_end                                                 // 0000000000B8: BF9F0000
	s_code_end                                                 // 0000000000BC: BF9F0000
	s_code_end                                                 // 0000000000C0: BF9F0000
	s_code_end                                                 // 0000000000C4: BF9F0000
	s_code_end                                                 // 0000000000C8: BF9F0000
	s_code_end                                                 // 0000000000CC: BF9F0000
	s_code_end                                                 // 0000000000D0: BF9F0000
	s_code_end                                                 // 0000000000D4: BF9F0000
	s_code_end                                                 // 0000000000D8: BF9F0000
	s_code_end                                                 // 0000000000DC: BF9F0000
	s_code_end                                                 // 0000000000E0: BF9F0000
	s_code_end                                                 // 0000000000E4: BF9F0000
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
