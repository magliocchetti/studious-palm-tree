
k14_f16_convert.o:	file format elf64-amdgpu

Disassembly of section .text:

0000000000000000 <k14_f16_convert>:
	s_load_dwordx2 s[0:1], s[4:5], 0x20                        // 000000000000: F4040002 FA000020
	s_waitcnt lgkmcnt(0)                                       // 000000000008: BF8CC07F
	v_mad_u64_u32 v[0:1], null, s6, s1, v[0:1]                 // 00000000000C: D5767D00 04000206
	v_cmp_gt_u32_e32 vcc_lo, s0, v0                            // 000000000014: 7D880000
	s_and_saveexec_b32 s0, vcc_lo                              // 000000000018: BE803C6A
	s_cbranch_execz 32                                         // 00000000001C: BF880020 <k14_f16_convert+0xa0>
	s_load_dwordx8 s[0:7], s[4:5], null                        // 000000000020: F40C0002 FA000000
	v_mov_b32_e32 v1, 0                                        // 000000000028: 7E020280
	v_lshlrev_b64 v[2:3], 2, v[0:1]                            // 00000000002C: D6FF0002 00020082
	v_lshlrev_b64 v[0:1], 1, v[0:1]                            // 000000000034: D6FF0000 00020081
	s_waitcnt lgkmcnt(0)                                       // 00000000003C: BF8CC07F
	v_add_co_u32 v4, vcc_lo, s0, v2                            // 000000000040: D70F6A04 00020400
	v_add_co_ci_u32_e32 v5, vcc_lo, s1, v3, vcc_lo             // 000000000048: 500A0601
	global_load_dword v6, v[4:5], off                          // 00000000004C: DC308000 067D0004
	v_add_co_u32 v4, vcc_lo, s2, v0                            // 000000000054: D70F6A04 00020002
	v_add_co_ci_u32_e32 v5, vcc_lo, s3, v1, vcc_lo             // 00000000005C: 500A0203
	v_add_co_u32 v2, vcc_lo, s4, v2                            // 000000000060: D70F6A02 00020404
	v_add_co_ci_u32_e32 v3, vcc_lo, s5, v3, vcc_lo             // 000000000068: 50060605
	v_add_co_u32 v0, vcc_lo, s6, v0                            // 00000000006C: D70F6A00 00020006
	v_add_co_ci_u32_e32 v1, vcc_lo, s7, v1, vcc_lo             // 000000000074: 50020207
	s_waitcnt vmcnt(0)                                         // 000000000078: BF8C3F70
	v_cvt_f16_f32_e32 v6, v6                                   // 00000000007C: 7E0C1506
	v_cvt_f32_f16_e32 v7, v6                                   // 000000000080: 7E0E1706
	v_mul_f16_e32 v8, v6, v6                                   // 000000000084: 6A100D06
	global_store_short v[4:5], v6, off                         // 000000000088: DC688000 007D0604
	global_store_dword v[2:3], v7, off                         // 000000000090: DC708000 007D0702
	global_store_short v[0:1], v8, off                         // 000000000098: DC688000 007D0800
	s_endpgm                                                   // 0000000000A0: BF810000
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
