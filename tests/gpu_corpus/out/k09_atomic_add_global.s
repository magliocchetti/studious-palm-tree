
k09_atomic_add_global.o:	file format elf64-amdgpu

Disassembly of section .text:

0000000000000000 <k09_atomic_add_global>:
	s_load_dwordx2 s[0:1], s[4:5], 0x10                        // 000000000000: F4040002 FA000010
	s_waitcnt lgkmcnt(0)                                       // 000000000008: BF8CC07F
	v_mad_u64_u32 v[0:1], null, s6, s1, v[0:1]                 // 00000000000C: D5767D00 04000206
	v_cmp_gt_u32_e32 vcc_lo, s0, v0                            // 000000000014: 7D880000
	s_and_saveexec_b32 s0, vcc_lo                              // 000000000018: BE803C6A
	s_cbranch_execz 18                                         // 00000000001C: BF880012 <k09_atomic_add_global+0x68>
	s_load_dwordx4 s[0:3], s[4:5], null                        // 000000000020: F4080002 FA000000
	v_mov_b32_e32 v1, 0                                        // 000000000028: 7E020280
	v_lshlrev_b64 v[0:1], 2, v[0:1]                            // 00000000002C: D6FF0000 00020082
	s_waitcnt lgkmcnt(0)                                       // 000000000034: BF8CC07F
	v_add_co_u32 v0, vcc_lo, s0, v0                            // 000000000038: D70F6A00 00020000
	v_add_co_ci_u32_e32 v1, vcc_lo, s1, v1, vcc_lo             // 000000000040: 50020201
	global_load_dword v0, v[0:1], off                          // 000000000044: DC308000 007D0000
	s_waitcnt vmcnt(0)                                         // 00000000004C: BF8C3F70
	v_and_b32_e32 v1, 15, v0                                   // 000000000050: 3602008F
	v_lshrrev_b32_e32 v0, 28, v0                               // 000000000054: 2C00009C
	v_lshlrev_b32_e32 v1, 2, v1                                // 000000000058: 34020282
	v_add_nc_u32_e32 v0, 1, v0                                 // 00000000005C: 4A000081
	global_atomic_add v1, v0, s[2:3]                           // 000000000060: DCC88000 00020001
	s_endpgm                                                   // 000000000068: BF810000
	s_code_end                                                 // 00000000006C: BF9F0000
	s_code_end                                                 // 000000000070: BF9F0000
	s_code_end                                                 // 000000000074: BF9F0000
	s_code_end                                                 // 000000000078: BF9F0000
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
