
k11_bpermute.o:	file format elf64-amdgpu

Disassembly of section .text:

0000000000000000 <k11_bpermute>:
	s_clause 0x1                                               // 000000000000: BFA10001
	s_load_dword s7, s[4:5], 0x10                              // 000000000004: F40001C2 FA000010
	s_load_dwordx4 s[0:3], s[4:5], null                        // 00000000000C: F4080002 FA000000
	v_mad_u32_u24 v5, v0, 28, 12                               // 000000000014: D5430005 02313900
	v_and_b32_e32 v5, 0x7c, v5                                 // 00000000001C: 360A0AFF 0000007C
	s_waitcnt lgkmcnt(0)                                       // 000000000024: BF8CC07F
	v_mad_u64_u32 v[1:2], null, s6, s7, v[0:1]                 // 000000000028: D5767D01 04000E06
	v_mov_b32_e32 v2, 0                                        // 000000000030: 7E040280
	v_lshlrev_b64 v[3:4], 2, v[1:2]                            // 000000000034: D6FF0003 00020282
	v_lshl_add_u32 v1, v1, 1, v1                               // 00000000003C: D7460001 04050301
	v_lshlrev_b64 v[1:2], 2, v[1:2]                            // 000000000044: D6FF0001 00020282
	v_add_co_u32 v3, vcc_lo, s0, v3                            // 00000000004C: D70F6A03 00020600
	v_add_co_ci_u32_e32 v4, vcc_lo, s1, v4, vcc_lo             // 000000000054: 50080801
	v_add_co_u32 v1, vcc_lo, s2, v1                            // 000000000058: D70F6A01 00020202
	global_load_dword v3, v[3:4], off                          // 000000000060: DC308000 037D0003
	v_and_b32_e32 v4, 31, v0                                   // 000000000068: 3608009F
	v_add_co_ci_u32_e32 v2, vcc_lo, s3, v2, vcc_lo             // 00000000006C: 50040403
	v_lshlrev_b32_e32 v6, 2, v4                                // 000000000070: 340C0882
	v_xor_b32_e32 v6, 0x7c, v6                                 // 000000000074: 3A0C0CFF 0000007C
	s_waitcnt vmcnt(0)                                         // 00000000007C: BF8C3F70
	v_add_nc_u32_e32 v4, v3, v4                                // 000000000080: 4A080903
	ds_bpermute_b32 v5, v5, v3                                 // 000000000084: DACC0000 05000305
	ds_bpermute_b32 v6, v6, v4                                 // 00000000008C: DACC0000 06000406
	v_and_b32_e32 v4, 1, v0                                    // 000000000094: 36080081
	v_cmp_eq_u32_e32 vcc_lo, 0, v4                             // 000000000098: 7D840880
	v_mov_b32_e32 v4, -1                                       // 00000000009C: 7E0802C1
	s_waitcnt lgkmcnt(0)                                       // 0000000000A0: BF8CC07F
	global_store_dwordx2 v[1:2], v[5:6], off                   // 0000000000A4: DC748000 007D0501
	s_and_saveexec_b32 s0, vcc_lo                              // 0000000000AC: BE803C6A
	s_cbranch_execz 8                                          // 0000000000B0: BF880008 <k11_bpermute+0xd4>
	v_lshl_add_u32 v0, v0, 2, 8                                // 0000000000B4: D7460000 02210500
	v_xor_b32_e32 v3, 0xa5a5a5a5, v3                           // 0000000000BC: 3A0606FF A5A5A5A5
	v_and_b32_e32 v0, 0x78, v0                                 // 0000000000C4: 360000FF 00000078
	ds_bpermute_b32 v4, v0, v3                                 // 0000000000CC: DACC0000 04000300
	s_or_b32 exec_lo, exec_lo, s0                              // 0000000000D4: 887E007E
	s_waitcnt lgkmcnt(0)                                       // 0000000000D8: BF8CC07F
	global_store_dword v[1:2], v4, off offset:8                // 0000000000DC: DC708008 007D0401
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
