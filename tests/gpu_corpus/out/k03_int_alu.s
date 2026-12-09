
k03_int_alu.o:	file format elf64-amdgpu

Disassembly of section .text:

0000000000000000 <k03_int_alu>:
	s_load_dwordx2 s[0:1], s[4:5], 0x18                        // 000000000000: F4040002 FA000018
	s_waitcnt lgkmcnt(0)                                       // 000000000008: BF8CC07F
	v_mad_u64_u32 v[0:1], null, s6, s1, v[0:1]                 // 00000000000C: D5767D00 04000206
	v_cmp_gt_u32_e32 vcc_lo, s0, v0                            // 000000000014: 7D880000
	s_and_saveexec_b32 s0, vcc_lo                              // 000000000018: BE803C6A
	s_cbranch_execz 59                                         // 00000000001C: BF88003B <k03_int_alu+0x10c>
	s_load_dwordx4 s[0:3], s[4:5], null                        // 000000000020: F4080002 FA000000
	v_mov_b32_e32 v1, 0                                        // 000000000028: 7E020280
	s_load_dwordx2 s[4:5], s[4:5], 0x10                        // 00000000002C: F4040102 FA000010
	v_lshlrev_b64 v[2:3], 2, v[0:1]                            // 000000000034: D6FF0002 00020082
	v_lshlrev_b32_e32 v0, 4, v0                                // 00000000003C: 34000084
	v_lshlrev_b64 v[0:1], 2, v[0:1]                            // 000000000040: D6FF0000 00020082
	s_waitcnt lgkmcnt(0)                                       // 000000000048: BF8CC07F
	v_add_co_u32 v4, vcc_lo, s2, v2                            // 00000000004C: D70F6A04 00020402
	v_add_co_ci_u32_e32 v5, vcc_lo, s3, v3, vcc_lo             // 000000000054: 500A0603
	v_add_co_u32 v2, vcc_lo, s0, v2                            // 000000000058: D70F6A02 00020400
	v_add_co_ci_u32_e32 v3, vcc_lo, s1, v3, vcc_lo             // 000000000060: 50060601
	v_add_co_u32 v16, vcc_lo, s4, v0                           // 000000000064: D70F6A10 00020004
	global_load_dword v14, v[4:5], off                         // 00000000006C: DC308000 0E7D0004
	global_load_dword v15, v[2:3], off                         // 000000000074: DC308000 0F7D0002
	v_add_co_ci_u32_e32 v17, vcc_lo, s5, v1, vcc_lo            // 00000000007C: 50220205
	s_waitcnt vmcnt(1)                                         // 000000000080: BF8C3F71
	v_and_b32_e32 v11, 15, v14                                 // 000000000084: 36161C8F
	v_bfe_u32 v12, v14, 4, 4                                   // 000000000088: D548000C 0211090E
	s_waitcnt vmcnt(0)                                         // 000000000090: BF8C3F70
	v_mul_lo_u32 v2, v14, v15                                  // 000000000094: D5690002 00021F0E
	v_mul_hi_u32 v3, v14, v15                                  // 00000000009C: D56A0003 00021F0E
	v_mul_hi_i32 v4, v14, v15                                  // 0000000000A4: D56C0004 00021F0E
	v_lshrrev_b32_e32 v18, v11, v15                            // 0000000000AC: 2C241F0B
	v_lshl_add_u32 v19, 2, v12, -1                             // 0000000000B0: D7460013 03061882
	v_add_nc_u32_e32 v0, v14, v15                              // 0000000000B8: 4A001F0E
	v_sub_nc_u32_e32 v1, v15, v14                              // 0000000000BC: 4C021D0F
	v_lshlrev_b32_e32 v5, v14, v15                             // 0000000000C0: 340A1F0E
	v_lshrrev_b32_e32 v6, v14, v15                             // 0000000000C4: 2C0C1F0E
	v_ashrrev_i32_e32 v7, v14, v15                             // 0000000000C8: 300E1F0E
	v_and_b32_e32 v8, v14, v15                                 // 0000000000CC: 36101F0E
	v_or_b32_e32 v9, v14, v15                                  // 0000000000D0: 38121F0E
	v_xor_b32_e32 v10, v14, v15                                // 0000000000D4: 3A141F0E
	v_min_u32_e32 v11, v15, v14                                // 0000000000D8: 26161D0F
	v_max_u32_e32 v12, v15, v14                                // 0000000000DC: 28181D0F
	v_min_i32_e32 v13, v15, v14                                // 0000000000E0: 221A1D0F
	v_max_i32_e32 v14, v15, v14                                // 0000000000E4: 241C1D0F
	v_and_b32_e32 v15, v19, v18                                // 0000000000E8: 361E2513
	global_store_dwordx4 v[16:17], v[0:3], off                 // 0000000000EC: DC788000 007D0010
	global_store_dwordx4 v[16:17], v[4:7], off offset:16       // 0000000000F4: DC788010 007D0410
	global_store_dwordx4 v[16:17], v[8:11], off offset:32      // 0000000000FC: DC788020 007D0810
	global_store_dwordx4 v[16:17], v[12:15], off offset:48     // 000000000104: DC788030 007D0C10
	s_endpgm                                                   // 00000000010C: BF810000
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
