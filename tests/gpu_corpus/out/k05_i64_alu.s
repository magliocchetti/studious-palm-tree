
k05_i64_alu.o:	file format elf64-amdgpu

Disassembly of section .text:

0000000000000000 <k05_i64_alu>:
	s_load_dwordx2 s[0:1], s[4:5], 0x18                        // 000000000000: F4040002 FA000018
	s_waitcnt lgkmcnt(0)                                       // 000000000008: BF8CC07F
	v_mad_u64_u32 v[0:1], null, s6, s1, v[0:1]                 // 00000000000C: D5767D00 04000206
	v_cmp_gt_u32_e32 vcc_lo, s0, v0                            // 000000000014: 7D880000
	s_and_saveexec_b32 s0, vcc_lo                              // 000000000018: BE803C6A
	s_cbranch_execz 58                                         // 00000000001C: BF88003A <k05_i64_alu+0x108>
	s_load_dwordx4 s[0:3], s[4:5], null                        // 000000000020: F4080002 FA000000
	v_mov_b32_e32 v1, 0                                        // 000000000028: 7E020280
	s_load_dwordx2 s[4:5], s[4:5], 0x10                        // 00000000002C: F4040102 FA000010
	v_lshlrev_b64 v[2:3], 3, v[0:1]                            // 000000000034: D6FF0002 00020083
	v_lshlrev_b32_e32 v0, 3, v0                                // 00000000003C: 34000083
	v_lshlrev_b64 v[0:1], 3, v[0:1]                            // 000000000040: D6FF0000 00020083
	s_waitcnt lgkmcnt(0)                                       // 000000000048: BF8CC07F
	v_add_co_u32 v4, vcc_lo, s0, v2                            // 00000000004C: D70F6A04 00020400
	v_add_co_ci_u32_e32 v5, vcc_lo, s1, v3, vcc_lo             // 000000000054: 500A0601
	v_add_co_u32 v2, vcc_lo, s2, v2                            // 000000000058: D70F6A02 00020402
	v_add_co_ci_u32_e32 v3, vcc_lo, s3, v3, vcc_lo             // 000000000060: 50060603
	v_add_co_u32 v18, vcc_lo, s4, v0                           // 000000000064: D70F6A12 00020004
	global_load_dwordx2 v[14:15], v[4:5], off                  // 00000000006C: DC348000 0E7D0004
	global_load_dwordx2 v[16:17], v[2:3], off                  // 000000000074: DC348000 107D0002
	v_add_co_ci_u32_e32 v19, vcc_lo, s5, v1, vcc_lo            // 00000000007C: 50260205
	s_waitcnt vmcnt(0)                                         // 000000000080: BF8C3F70
	v_add_co_u32 v0, vcc_lo, v16, v14                          // 000000000084: D70F6A00 00021D10
	v_add_co_ci_u32_e32 v1, vcc_lo, v17, v15, vcc_lo           // 00000000008C: 50021F11
	v_sub_co_u32 v2, vcc_lo, v14, v16                          // 000000000090: D7106A02 0002210E
	v_mul_lo_u32 v20, v17, v14                                 // 000000000098: D5690014 00021D11
	v_mul_lo_u32 v21, v16, v15                                 // 0000000000A0: D5690015 00021F10
	v_mad_u64_u32 v[4:5], null, v16, v14, 0                    // 0000000000A8: D5767D04 02021D10
	v_sub_co_ci_u32_e32 v3, vcc_lo, v15, v17, vcc_lo           // 0000000000B0: 5206230F
	v_cmp_lt_i64_e32 vcc_lo, v[14:15], v[16:17]                // 0000000000B4: 7D42210E
	v_lshlrev_b64 v[8:9], v16, v[14:15]                        // 0000000000B8: D6FF0008 00021D10
	v_lshrrev_b64 v[10:11], v16, v[14:15]                      // 0000000000C0: D700000A 00021D10
	v_xor_b32_e32 v7, v17, v15                                 // 0000000000C8: 3A0E1F11
	v_xor_b32_e32 v6, v16, v14                                 // 0000000000CC: 3A0C1D10
	v_ashrrev_i64 v[12:13], v16, v[14:15]                      // 0000000000D0: D701000C 00021D10
	v_add3_u32 v5, v5, v21, v20                                // 0000000000D8: D76D0005 04522B05
	v_cndmask_b32_e32 v15, v17, v15, vcc_lo                    // 0000000000E0: 021E1F11
	v_cndmask_b32_e32 v14, v16, v14, vcc_lo                    // 0000000000E4: 021C1D10
	global_store_dwordx4 v[18:19], v[0:3], off                 // 0000000000E8: DC788000 007D0012
	global_store_dwordx4 v[18:19], v[8:11], off offset:32      // 0000000000F0: DC788020 007D0812
	global_store_dwordx4 v[18:19], v[4:7], off offset:16       // 0000000000F8: DC788010 007D0412
	global_store_dwordx4 v[18:19], v[12:15], off offset:48     // 000000000100: DC788030 007D0C12
	s_endpgm                                                   // 000000000108: BF810000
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
	s_code_end                                                 // 0000000001C0: BF9F0000
	s_code_end                                                 // 0000000001C4: BF9F0000
	s_code_end                                                 // 0000000001C8: BF9F0000
	s_code_end                                                 // 0000000001CC: BF9F0000
	s_code_end                                                 // 0000000001D0: BF9F0000
	s_code_end                                                 // 0000000001D4: BF9F0000
	s_code_end                                                 // 0000000001D8: BF9F0000
	s_code_end                                                 // 0000000001DC: BF9F0000
	s_code_end                                                 // 0000000001E0: BF9F0000
	s_code_end                                                 // 0000000001E4: BF9F0000
	s_code_end                                                 // 0000000001E8: BF9F0000
	s_code_end                                                 // 0000000001EC: BF9F0000
	s_code_end                                                 // 0000000001F0: BF9F0000
	s_code_end                                                 // 0000000001F4: BF9F0000
	s_code_end                                                 // 0000000001F8: BF9F0000
	s_code_end                                                 // 0000000001FC: BF9F0000
