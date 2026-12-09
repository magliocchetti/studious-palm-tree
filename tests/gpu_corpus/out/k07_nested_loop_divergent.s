
k07_nested_loop_divergent.o:	file format elf64-amdgpu

Disassembly of section .text:

0000000000000000 <k07_nested_loop_divergent>:
	s_load_dwordx2 s[0:1], s[4:5], 0x10                        // 000000000000: F4040002 FA000010
	s_waitcnt lgkmcnt(0)                                       // 000000000008: BF8CC07F
	v_mad_u64_u32 v[0:1], null, s6, s1, v[0:1]                 // 00000000000C: D5767D00 04000206
	v_cmp_gt_u32_e32 vcc_lo, s0, v0                            // 000000000014: 7D880000
	s_and_saveexec_b32 s0, vcc_lo                              // 000000000018: BE803C6A
	s_cbranch_execz 58                                         // 00000000001C: BF88003A <k07_nested_loop_divergent+0x108>
	s_load_dwordx4 s[0:3], s[4:5], null                        // 000000000020: F4080002 FA000000
	v_mov_b32_e32 v1, 0                                        // 000000000028: 7E020280
	v_lshlrev_b64 v[0:1], 2, v[0:1]                            // 00000000002C: D6FF0000 00020082
	s_waitcnt lgkmcnt(0)                                       // 000000000034: BF8CC07F
	v_add_co_u32 v2, vcc_lo, s0, v0                            // 000000000038: D70F6A02 00020000
	v_add_co_ci_u32_e32 v3, vcc_lo, s1, v1, vcc_lo             // 000000000040: 50060201
	s_mov_b32 s0, 0                                            // 000000000044: BE800380
	s_mov_b32 s1, 0                                            // 000000000048: BE810380
	global_load_dword v2, v[2:3], off                          // 00000000004C: DC308000 027D0002
	s_waitcnt vmcnt(0)                                         // 000000000054: BF8C3F70
	v_and_b32_e32 v3, 7, v2                                    // 000000000058: 36060487
	v_mov_b32_e32 v4, v2                                       // 00000000005C: 7E080302
	s_nop 0                                                    // 000000000060: BF800000
	s_nop 0                                                    // 000000000064: BF800000
	s_nop 0                                                    // 000000000068: BF800000
	s_nop 0                                                    // 00000000006C: BF800000
	s_nop 0                                                    // 000000000070: BF800000
	s_nop 0                                                    // 000000000074: BF800000
	s_nop 0                                                    // 000000000078: BF800000
	s_nop 0                                                    // 00000000007C: BF800000
	s_lshl_b32 s4, s1, 1                                       // 000000000080: 8F048101
	s_mov_b32 s6, -1                                           // 000000000084: BE8603C1
	s_add_i32 s4, s4, 3                                        // 000000000088: 81048304
	s_mov_b32 s5, 0                                            // 00000000008C: BE850380
	v_bfe_u32 v5, v2, s4, 2                                    // 000000000090: D5480005 02080902
	s_lshl_b32 s4, s1, 4                                       // 000000000098: 8F048401
	v_mul_lo_u32 v4, 0x19660d, v4                              // 00000000009C: D5690004 000208FF 0019660D
	v_add3_u32 v4, s6, v4, 0x3c6ef360                          // 0000000000A8: D76D0004 03FE0806 3C6EF360
	s_add_i32 s6, s6, 1                                        // 0000000000B4: 81068106
	v_cmp_eq_u32_e32 vcc_lo, s6, v5                            // 0000000000B8: 7D840A06
	v_bfe_i32 v6, v4, 8, 1                                     // 0000000000BC: D5490006 02051104
	s_or_b32 s5, vcc_lo, s5                                    // 0000000000C4: 8805056A
	v_and_b32_e32 v6, s4, v6                                   // 0000000000C8: 360C0C04
	v_xor_b32_e32 v4, v6, v4                                   // 0000000000CC: 3A080906
	s_andn2_b32 exec_lo, exec_lo, s5                           // 0000000000D0: 8A7E057E
	s_cbranch_execnz 65521                                     // 0000000000D4: BF89FFF1 <k07_nested_loop_divergent+0x9c>
	s_or_b32 exec_lo, exec_lo, s5                              // 0000000000D8: 887E057E
	v_cmp_eq_u32_e32 vcc_lo, s1, v3                            // 0000000000DC: 7D840601
	s_add_i32 s1, s1, 1                                        // 0000000000E0: 81018101
	s_or_b32 s0, vcc_lo, s0                                    // 0000000000E4: 8800006A
	s_andn2_b32 exec_lo, exec_lo, s0                           // 0000000000E8: 8A7E007E
	s_cbranch_execnz 65508                                     // 0000000000EC: BF89FFE4 <k07_nested_loop_divergent+0x80>
	s_or_b32 exec_lo, exec_lo, s0                              // 0000000000F0: 887E007E
	v_add_co_u32 v0, vcc_lo, s2, v0                            // 0000000000F4: D70F6A00 00020002
	v_add_co_ci_u32_e32 v1, vcc_lo, s3, v1, vcc_lo             // 0000000000FC: 50020203
	global_store_dword v[0:1], v4, off                         // 000000000100: DC708000 007D0400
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
