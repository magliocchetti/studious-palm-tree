
k13_multi_dim.o:	file format elf64-amdgpu

Disassembly of section .text:

0000000000000000 <k13_multi_dim>:
	s_load_dwordx4 s[8:11], s[4:5], 0x10                       // 000000000000: F4080202 FA000010
	s_waitcnt lgkmcnt(0)                                       // 000000000008: BF8CC07F
	v_mad_u64_u32 v[2:3], null, s6, s10, v[0:1]                // 00000000000C: D5767D02 04001406
	v_mad_u64_u32 v[0:1], null, s7, s11, v[1:2]                // 000000000014: D5767D00 04041607
	v_cmp_gt_u32_e32 vcc_lo, s8, v2                            // 00000000001C: 7D880408
	v_cmp_gt_u32_e64 s0, s9, v0                                // 000000000020: D4C40000 00020009
	s_and_b32 s0, vcc_lo, s0                                   // 000000000028: 8700006A
	s_and_saveexec_b32 s1, s0                                  // 00000000002C: BE813C00
	s_cbranch_execz 27                                         // 000000000030: BF88001B <k13_multi_dim+0xa0>
	s_load_dwordx4 s[0:3], s[4:5], null                        // 000000000034: F4080002 FA000000
	v_mad_u64_u32 v[3:4], null, v0, s8, v[2:3]                 // 00000000003C: D5767D03 04081100
	v_mov_b32_e32 v4, 0                                        // 000000000044: 7E080280
	v_lshlrev_b64 v[5:6], 2, v[3:4]                            // 000000000048: D6FF0005 00020682
	s_waitcnt lgkmcnt(0)                                       // 000000000050: BF8CC07F
	v_add_co_u32 v5, vcc_lo, s0, v5                            // 000000000054: D70F6A05 00020A00
	v_add_co_ci_u32_e32 v6, vcc_lo, s1, v6, vcc_lo             // 00000000005C: 500C0C01
	global_load_dword v3, v[5:6], off                          // 000000000060: DC308000 037D0005
	v_mad_u64_u32 v[5:6], null, v2, s9, v[0:1]                 // 000000000068: D5767D05 04001302
	v_mov_b32_e32 v6, v4                                       // 000000000070: 7E0C0304
	v_lshlrev_b32_e32 v4, 16, v2                               // 000000000074: 34080490
	v_lshlrev_b64 v[1:2], 2, v[5:6]                            // 000000000078: D6FF0001 00020A82
	s_waitcnt vmcnt(0)                                         // 000000000080: BF8C3F70
	v_add3_u32 v3, v0, v4, v3                                  // 000000000084: D76D0003 040E0900
	v_add_co_u32 v0, vcc_lo, s2, v1                            // 00000000008C: D70F6A00 00020202
	v_add_co_ci_u32_e32 v1, vcc_lo, s3, v2, vcc_lo             // 000000000094: 50020403
	global_store_dword v[0:1], v3, off                         // 000000000098: DC708000 007D0300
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
