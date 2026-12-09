
k06_divergent_if.o:	file format elf64-amdgpu

Disassembly of section .text:

0000000000000000 <k06_divergent_if>:
	s_load_dwordx2 s[0:1], s[4:5], 0x18                        // 000000000000: F4040002 FA000018
	s_waitcnt lgkmcnt(0)                                       // 000000000008: BF8CC07F
	v_mad_u64_u32 v[0:1], null, s6, s1, v[0:1]                 // 00000000000C: D5767D00 04000206
	v_cmp_gt_u32_e32 vcc_lo, s0, v0                            // 000000000014: 7D880000
	s_and_saveexec_b32 s0, vcc_lo                              // 000000000018: BE803C6A
	s_cbranch_execz 53                                         // 00000000001C: BF880035 <k06_divergent_if+0xf4>
	s_load_dwordx4 s[0:3], s[4:5], null                        // 000000000020: F4080002 FA000000
	v_mov_b32_e32 v1, 0                                        // 000000000028: 7E020280
	s_load_dwordx2 s[4:5], s[4:5], 0x10                        // 00000000002C: F4040102 FA000010
	v_lshlrev_b64 v[0:1], 2, v[0:1]                            // 000000000034: D6FF0000 00020082
	s_waitcnt lgkmcnt(0)                                       // 00000000003C: BF8CC07F
	v_add_co_u32 v2, vcc_lo, s0, v0                            // 000000000040: D70F6A02 00020000
	v_add_co_ci_u32_e32 v3, vcc_lo, s1, v1, vcc_lo             // 000000000048: 50060201
	s_mov_b32 s0, exec_lo                                      // 00000000004C: BE80037E
	global_load_dword v3, v[2:3], off                          // 000000000050: DC308000 037D0002
	s_waitcnt vmcnt(0)                                         // 000000000058: BF8C3F70
	v_and_b32_e32 v4, 3, v3                                    // 00000000005C: 36080683
	v_cmpx_lt_i32_e32 0, v4                                    // 000000000060: 7D220880
	s_xor_b32 s0, exec_lo, s0                                  // 000000000064: 8900007E
	s_cbranch_execz 21                                         // 000000000068: BF880015 <k06_divergent_if+0xc0>
	s_mov_b32 s1, exec_lo                                      // 00000000006C: BE81037E
	v_cmpx_ne_u32_e32 1, v4                                    // 000000000070: 7DAA0881
	s_xor_b32 s1, exec_lo, s1                                  // 000000000074: 8901017E
	s_cbranch_execz 11                                         // 000000000078: BF88000B <k06_divergent_if+0xa8>
	v_lshrrev_b32_e32 v2, 6, v3                                // 00000000007C: 2C040686
	v_lshrrev_b32_e32 v3, 1, v3                                // 000000000080: 2C060681
	v_and_b32_e32 v2, 60, v2                                   // 000000000084: 360404BC
	global_load_dword v2, v2, s[2:3] offset:64                 // 000000000088: DC308040 02020002
	s_waitcnt vmcnt(0)                                         // 000000000090: BF8C3F70
	v_xor_b32_e32 v2, v2, v3                                   // 000000000094: 3A040702
	v_and_b32_e32 v3, 1, v2                                    // 000000000098: 36060481
	v_add_nc_u32_e32 v4, 7, v2                                 // 00000000009C: 4A080487
	v_cmp_eq_u32_e32 vcc_lo, 0, v3                             // 0000000000A0: 7D840680
	v_cndmask_b32_e32 v2, v4, v2, vcc_lo                       // 0000000000A4: 02040504
	s_andn2_saveexec_b32 s1, s1                                // 0000000000A8: BE813F01
	v_xor_b32_e32 v2, 0x5a5a5a5a, v3                           // 0000000000AC: 3A0406FF 5A5A5A5A
	v_lshl_add_u32 v2, v2, 1, v2                               // 0000000000B4: D7460002 04090302
	s_or_b32 exec_lo, exec_lo, s1                              // 0000000000BC: 887E017E
	s_andn2_saveexec_b32 s0, s0                                // 0000000000C0: BE803F00
	s_cbranch_execz 5                                          // 0000000000C4: BF880005 <k06_divergent_if+0xdc>
	v_and_b32_e32 v2, 60, v3                                   // 0000000000C8: 360406BC
	global_load_dword v2, v2, s[2:3]                           // 0000000000CC: DC308000 02020002
	s_waitcnt vmcnt(0)                                         // 0000000000D4: BF8C3F70
	v_add_nc_u32_e32 v2, v2, v3                                // 0000000000D8: 4A040702
	s_or_b32 exec_lo, exec_lo, s0                              // 0000000000DC: 887E007E
	v_add_co_u32 v0, vcc_lo, s4, v0                            // 0000000000E0: D70F6A00 00020004
	v_add_co_ci_u32_e32 v1, vcc_lo, s5, v1, vcc_lo             // 0000000000E8: 50020205
	global_store_dword v[0:1], v2, off                         // 0000000000EC: DC708000 007D0200
	s_endpgm                                                   // 0000000000F4: BF810000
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
