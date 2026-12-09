
k10_wave_builtins.o:	file format elf64-amdgpu

Disassembly of section .text:

0000000000000000 <k10_wave_builtins>:
	s_clause 0x1                                               // 000000000000: BFA10001
	s_load_dword s7, s[4:5], 0x10                              // 000000000004: F40001C2 FA000010
	s_load_dwordx4 s[0:3], s[4:5], null                        // 00000000000C: F4080002 FA000000
	s_waitcnt lgkmcnt(0)                                       // 000000000014: BF8CC07F
	v_mad_u64_u32 v[1:2], null, s6, s7, v[0:1]                 // 000000000018: D5767D01 04000E06
	v_mov_b32_e32 v2, 0                                        // 000000000020: 7E040280
	v_lshlrev_b64 v[3:4], 2, v[1:2]                            // 000000000024: D6FF0003 00020282
	v_lshlrev_b32_e32 v1, 2, v1                                // 00000000002C: 34020282
	v_lshlrev_b64 v[1:2], 2, v[1:2]                            // 000000000030: D6FF0001 00020282
	v_add_co_u32 v3, vcc_lo, s0, v3                            // 000000000038: D70F6A03 00020600
	v_add_co_ci_u32_e32 v4, vcc_lo, s1, v4, vcc_lo             // 000000000040: 50080801
	v_add_co_u32 v1, s0, s2, v1                                // 000000000044: D70F0001 00020202
	global_load_dword v3, v[3:4], off                          // 00000000004C: DC308000 037D0003
	v_add_co_ci_u32_e64 v2, s0, s3, v2, s0                     // 000000000054: D5280002 00020403
	s_waitcnt vmcnt(0)                                         // 00000000005C: BF8C3F70
	v_and_b32_e32 v4, 1, v3                                    // 000000000060: 36080681
	v_readfirstlane_b32 s1, v3                                 // 000000000064: 7E020503
	v_and_b32_e32 v5, 4, v3                                    // 000000000068: 360A0684
	v_cmp_ne_u32_e32 vcc_lo, 0, v4                             // 00000000006C: 7D8A0880
	v_mov_b32_e32 v6, s1                                       // 000000000070: 7E0C0201
	v_cmp_ne_u32_e64 s0, 0, v5                                 // 000000000074: D4C50000 00020A80
	v_mov_b32_e32 v4, -1                                       // 00000000007C: 7E0802C1
	v_mov_b32_e32 v5, -1                                       // 000000000080: 7E0A02C1
	v_mov_b32_e32 v7, vcc_lo                                   // 000000000084: 7E0E026A
	global_store_dwordx2 v[1:2], v[6:7], off                   // 000000000088: DC748000 007D0601
	s_and_saveexec_b32 s1, s0                                  // 000000000090: BE813C00
	v_bfe_u32 v5, v3, 3, 1                                     // 000000000094: D5480005 02050703
	v_cmp_ne_u32_e64 s0, 0, v5                                 // 00000000009C: D4C50000 00020A80
	v_mov_b32_e32 v5, s0                                       // 0000000000A4: 7E0A0200
	s_or_b32 exec_lo, exec_lo, s1                              // 0000000000A8: 887E017E
	v_and_b32_e32 v3, 2, v3                                    // 0000000000AC: 36060682
	s_mov_b32 s0, exec_lo                                      // 0000000000B0: BE80037E
	global_store_dword v[1:2], v5, off offset:8                // 0000000000B4: DC708008 007D0501
	v_cmpx_ne_u32_e32 0, v3                                    // 0000000000BC: 7DAA0680
	s_cbranch_execz 2                                          // 0000000000C0: BF880002 <k10_wave_builtins+0xcc>
	v_readfirstlane_b32 s1, v0                                 // 0000000000C4: 7E020500
	v_mov_b32_e32 v4, s1                                       // 0000000000C8: 7E080201
	s_or_b32 exec_lo, exec_lo, s0                              // 0000000000CC: 887E007E
	global_store_dword v[1:2], v4, off offset:12               // 0000000000D0: DC70800C 007D0401
	s_endpgm                                                   // 0000000000D8: BF810000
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
