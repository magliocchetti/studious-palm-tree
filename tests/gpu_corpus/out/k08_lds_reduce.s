
k08_lds_reduce.o:	file format elf64-amdgpu

Disassembly of section .text:

0000000000000000 <k08_lds_reduce>:
	s_clause 0x1                                               // 000000000000: BFA10001
	s_load_dwordx2 s[8:9], s[4:5], 0x10                        // 000000000004: F4040202 FA000010
	s_load_dwordx4 s[0:3], s[4:5], null                        // 00000000000C: F4080002 FA000000
	s_mov_b32 s4, exec_lo                                      // 000000000014: BE84037E
	s_waitcnt lgkmcnt(0)                                       // 000000000018: BF8CC07F
	v_mad_u64_u32 v[1:2], null, s6, s9, v[0:1]                 // 00000000001C: D5767D01 04001206
	v_mov_b32_e32 v2, 0                                        // 000000000024: 7E040280
	v_cmpx_gt_u32_e64 s8, v1                                   // 000000000028: D4D4007E 00020208
	s_cbranch_execz 8                                          // 000000000030: BF880008 <k08_lds_reduce+0x54>
	v_mov_b32_e32 v2, 0                                        // 000000000034: 7E040280
	v_lshlrev_b64 v[1:2], 2, v[1:2]                            // 000000000038: D6FF0001 00020282
	v_add_co_u32 v1, vcc_lo, s0, v1                            // 000000000040: D70F6A01 00020200
	v_add_co_ci_u32_e32 v2, vcc_lo, s1, v2, vcc_lo             // 000000000048: 50040401
	global_load_dword v2, v[1:2], off                          // 00000000004C: DC308000 027D0001
	s_or_b32 exec_lo, exec_lo, s4                              // 000000000054: 887E047E
	v_or_b32_e32 v3, 64, v0                                    // 000000000058: 380600C0
	v_cmp_gt_u32_e32 vcc_lo, 64, v0                            // 00000000005C: 7D8800C0
	v_lshlrev_b32_e32 v1, 2, v0                                // 000000000060: 34020082
	v_cmp_gt_u32_e64 s0, s9, v3                                // 000000000064: D4C40000 00020609
	s_waitcnt vmcnt(0)                                         // 00000000006C: BF8C3F70
	ds_write_b32 v1, v2                                        // 000000000070: D8340000 00000201
	s_waitcnt lgkmcnt(0)                                       // 000000000078: BF8CC07F
	s_barrier                                                  // 00000000007C: BF8A0000
	s_and_b32 s1, vcc_lo, s0                                   // 000000000080: 8701006A
	buffer_gl0_inv                                             // 000000000084: E1C40000 00000000
	s_and_saveexec_b32 s0, s1                                  // 00000000008C: BE803C01
	s_cbranch_execz 9                                          // 000000000090: BF880009 <k08_lds_reduce+0xb8>
	v_lshlrev_b32_e32 v2, 2, v3                                // 000000000094: 34040682
	ds_read_b32 v3, v1                                         // 000000000098: D8D80000 03000001
	ds_read_b32 v2, v2                                         // 0000000000A0: D8D80000 02000002
	s_waitcnt lgkmcnt(0)                                       // 0000000000A8: BF8CC07F
	v_add_nc_u32_e32 v2, v2, v3                                // 0000000000AC: 4A040702
	ds_write_b32 v1, v2                                        // 0000000000B0: D8340000 00000201
	s_or_b32 exec_lo, exec_lo, s0                              // 0000000000B8: 887E007E
	v_or_b32_e32 v2, 32, v0                                    // 0000000000BC: 380400A0
	v_cmp_gt_u32_e32 vcc_lo, 32, v0                            // 0000000000C0: 7D8800A0
	s_waitcnt lgkmcnt(0)                                       // 0000000000C4: BF8CC07F
	s_barrier                                                  // 0000000000C8: BF8A0000
	buffer_gl0_inv                                             // 0000000000CC: E1C40000 00000000
	v_cmp_gt_u32_e64 s0, s9, v2                                // 0000000000D4: D4C40000 00020409
	s_and_b32 s1, vcc_lo, s0                                   // 0000000000DC: 8701006A
	s_and_saveexec_b32 s0, s1                                  // 0000000000E0: BE803C01
	s_cbranch_execz 9                                          // 0000000000E4: BF880009 <k08_lds_reduce+0x10c>
	v_lshlrev_b32_e32 v2, 2, v2                                // 0000000000E8: 34040482
	ds_read_b32 v3, v1                                         // 0000000000EC: D8D80000 03000001
	ds_read_b32 v2, v2                                         // 0000000000F4: D8D80000 02000002
	s_waitcnt lgkmcnt(0)                                       // 0000000000FC: BF8CC07F
	v_add_nc_u32_e32 v2, v2, v3                                // 000000000100: 4A040702
	ds_write_b32 v1, v2                                        // 000000000104: D8340000 00000201
	s_or_b32 exec_lo, exec_lo, s0                              // 00000000010C: 887E007E
	v_or_b32_e32 v2, 16, v0                                    // 000000000110: 38040090
	v_cmp_gt_u32_e32 vcc_lo, 16, v0                            // 000000000114: 7D880090
	s_waitcnt lgkmcnt(0)                                       // 000000000118: BF8CC07F
	s_barrier                                                  // 00000000011C: BF8A0000
	buffer_gl0_inv                                             // 000000000120: E1C40000 00000000
	v_cmp_gt_u32_e64 s0, s9, v2                                // 000000000128: D4C40000 00020409
	s_and_b32 s1, vcc_lo, s0                                   // 000000000130: 8701006A
	s_and_saveexec_b32 s0, s1                                  // 000000000134: BE803C01
	s_cbranch_execz 9                                          // 000000000138: BF880009 <k08_lds_reduce+0x160>
	v_lshlrev_b32_e32 v2, 2, v2                                // 00000000013C: 34040482
	ds_read_b32 v3, v1                                         // 000000000140: D8D80000 03000001
	ds_read_b32 v2, v2                                         // 000000000148: D8D80000 02000002
	s_waitcnt lgkmcnt(0)                                       // 000000000150: BF8CC07F
	v_add_nc_u32_e32 v2, v2, v3                                // 000000000154: 4A040702
	ds_write_b32 v1, v2                                        // 000000000158: D8340000 00000201
	s_or_b32 exec_lo, exec_lo, s0                              // 000000000160: 887E007E
	v_or_b32_e32 v2, 8, v0                                     // 000000000164: 38040088
	v_cmp_gt_u32_e32 vcc_lo, 8, v0                             // 000000000168: 7D880088
	s_waitcnt lgkmcnt(0)                                       // 00000000016C: BF8CC07F
	s_barrier                                                  // 000000000170: BF8A0000
	buffer_gl0_inv                                             // 000000000174: E1C40000 00000000
	v_cmp_gt_u32_e64 s0, s9, v2                                // 00000000017C: D4C40000 00020409
	s_and_b32 s1, vcc_lo, s0                                   // 000000000184: 8701006A
	s_and_saveexec_b32 s0, s1                                  // 000000000188: BE803C01
	s_cbranch_execz 9                                          // 00000000018C: BF880009 <k08_lds_reduce+0x1b4>
	v_lshlrev_b32_e32 v2, 2, v2                                // 000000000190: 34040482
	ds_read_b32 v3, v1                                         // 000000000194: D8D80000 03000001
	ds_read_b32 v2, v2                                         // 00000000019C: D8D80000 02000002
	s_waitcnt lgkmcnt(0)                                       // 0000000001A4: BF8CC07F
	v_add_nc_u32_e32 v2, v2, v3                                // 0000000001A8: 4A040702
	ds_write_b32 v1, v2                                        // 0000000001AC: D8340000 00000201
	s_or_b32 exec_lo, exec_lo, s0                              // 0000000001B4: 887E007E
	v_or_b32_e32 v2, 4, v0                                     // 0000000001B8: 38040084
	v_cmp_gt_u32_e32 vcc_lo, 4, v0                             // 0000000001BC: 7D880084
	s_waitcnt lgkmcnt(0)                                       // 0000000001C0: BF8CC07F
	s_barrier                                                  // 0000000001C4: BF8A0000
	buffer_gl0_inv                                             // 0000000001C8: E1C40000 00000000
	v_cmp_gt_u32_e64 s0, s9, v2                                // 0000000001D0: D4C40000 00020409
	s_and_b32 s1, vcc_lo, s0                                   // 0000000001D8: 8701006A
	s_and_saveexec_b32 s0, s1                                  // 0000000001DC: BE803C01
	s_cbranch_execz 9                                          // 0000000001E0: BF880009 <k08_lds_reduce+0x208>
	v_lshlrev_b32_e32 v2, 2, v2                                // 0000000001E4: 34040482
	ds_read_b32 v3, v1                                         // 0000000001E8: D8D80000 03000001
	ds_read_b32 v2, v2                                         // 0000000001F0: D8D80000 02000002
	s_waitcnt lgkmcnt(0)                                       // 0000000001F8: BF8CC07F
	v_add_nc_u32_e32 v2, v2, v3                                // 0000000001FC: 4A040702
	ds_write_b32 v1, v2                                        // 000000000200: D8340000 00000201
	s_or_b32 exec_lo, exec_lo, s0                              // 000000000208: 887E007E
	v_or_b32_e32 v2, 2, v0                                     // 00000000020C: 38040082
	v_cmp_gt_u32_e32 vcc_lo, 2, v0                             // 000000000210: 7D880082
	s_waitcnt lgkmcnt(0)                                       // 000000000214: BF8CC07F
	s_barrier                                                  // 000000000218: BF8A0000
	buffer_gl0_inv                                             // 00000000021C: E1C40000 00000000
	v_cmp_gt_u32_e64 s0, s9, v2                                // 000000000224: D4C40000 00020409
	s_and_b32 s1, vcc_lo, s0                                   // 00000000022C: 8701006A
	s_and_saveexec_b32 s0, s1                                  // 000000000230: BE803C01
	s_cbranch_execz 9                                          // 000000000234: BF880009 <k08_lds_reduce+0x25c>
	v_lshlrev_b32_e32 v2, 2, v2                                // 000000000238: 34040482
	ds_read_b32 v3, v1                                         // 00000000023C: D8D80000 03000001
	ds_read_b32 v2, v2                                         // 000000000244: D8D80000 02000002
	s_waitcnt lgkmcnt(0)                                       // 00000000024C: BF8CC07F
	v_add_nc_u32_e32 v2, v2, v3                                // 000000000250: 4A040702
	ds_write_b32 v1, v2                                        // 000000000254: D8340000 00000201
	s_or_b32 exec_lo, exec_lo, s0                              // 00000000025C: 887E007E
	v_cmp_eq_u32_e32 vcc_lo, 0, v0                             // 000000000260: 7D840080
	s_cmp_gt_u32 s9, 1                                         // 000000000264: BF088109
	s_waitcnt lgkmcnt(0)                                       // 000000000268: BF8CC07F
	s_cselect_b32 s0, -1, 0                                    // 00000000026C: 850080C1
	s_barrier                                                  // 000000000270: BF8A0000
	s_and_b32 s1, vcc_lo, s0                                   // 000000000274: 8701006A
	buffer_gl0_inv                                             // 000000000278: E1C40000 00000000
	s_and_saveexec_b32 s0, s1                                  // 000000000280: BE803C01
	s_cbranch_execz 9                                          // 000000000284: BF880009 <k08_lds_reduce+0x2ac>
	v_mov_b32_e32 v0, 0                                        // 000000000288: 7E000280
	ds_read_b32 v2, v1                                         // 00000000028C: D8D80000 02000001
	ds_read_b32 v0, v0 offset:4                                // 000000000294: D8D80004 00000000
	s_waitcnt lgkmcnt(0)                                       // 00000000029C: BF8CC07F
	v_add_nc_u32_e32 v0, v0, v2                                // 0000000002A0: 4A000500
	ds_write_b32 v1, v0                                        // 0000000002A4: D8340000 00000001
	s_or_b32 exec_lo, exec_lo, s0                              // 0000000002AC: 887E007E
	s_waitcnt lgkmcnt(0)                                       // 0000000002B0: BF8CC07F
	s_barrier                                                  // 0000000002B4: BF8A0000
	buffer_gl0_inv                                             // 0000000002B8: E1C40000 00000000
	s_and_saveexec_b32 s0, vcc_lo                              // 0000000002C0: BE803C6A
	s_cbranch_execz 10                                         // 0000000002C4: BF88000A <k08_lds_reduce+0x2f0>
	v_mov_b32_e32 v0, 0                                        // 0000000002C8: 7E000280
	s_mov_b32 s7, 0                                            // 0000000002CC: BE870380
	s_lshl_b64 s[0:1], s[6:7], 2                               // 0000000002D0: 8F808206
	s_add_u32 s0, s2, s0                                       // 0000000002D4: 80000002
	ds_read_b32 v1, v0                                         // 0000000002D8: D8D80000 01000000
	s_addc_u32 s1, s3, s1                                      // 0000000002E0: 82010103
	s_waitcnt lgkmcnt(0)                                       // 0000000002E4: BF8CC07F
	global_store_dword v0, v1, s[0:1]                          // 0000000002E8: DC708000 00000100
	s_endpgm                                                   // 0000000002F0: BF810000
	s_code_end                                                 // 0000000002F4: BF9F0000
	s_code_end                                                 // 0000000002F8: BF9F0000
	s_code_end                                                 // 0000000002FC: BF9F0000
	s_code_end                                                 // 000000000300: BF9F0000
	s_code_end                                                 // 000000000304: BF9F0000
	s_code_end                                                 // 000000000308: BF9F0000
	s_code_end                                                 // 00000000030C: BF9F0000
	s_code_end                                                 // 000000000310: BF9F0000
	s_code_end                                                 // 000000000314: BF9F0000
	s_code_end                                                 // 000000000318: BF9F0000
	s_code_end                                                 // 00000000031C: BF9F0000
	s_code_end                                                 // 000000000320: BF9F0000
	s_code_end                                                 // 000000000324: BF9F0000
	s_code_end                                                 // 000000000328: BF9F0000
	s_code_end                                                 // 00000000032C: BF9F0000
	s_code_end                                                 // 000000000330: BF9F0000
	s_code_end                                                 // 000000000334: BF9F0000
	s_code_end                                                 // 000000000338: BF9F0000
	s_code_end                                                 // 00000000033C: BF9F0000
	s_code_end                                                 // 000000000340: BF9F0000
	s_code_end                                                 // 000000000344: BF9F0000
	s_code_end                                                 // 000000000348: BF9F0000
	s_code_end                                                 // 00000000034C: BF9F0000
	s_code_end                                                 // 000000000350: BF9F0000
	s_code_end                                                 // 000000000354: BF9F0000
	s_code_end                                                 // 000000000358: BF9F0000
	s_code_end                                                 // 00000000035C: BF9F0000
	s_code_end                                                 // 000000000360: BF9F0000
	s_code_end                                                 // 000000000364: BF9F0000
	s_code_end                                                 // 000000000368: BF9F0000
	s_code_end                                                 // 00000000036C: BF9F0000
	s_code_end                                                 // 000000000370: BF9F0000
	s_code_end                                                 // 000000000374: BF9F0000
	s_code_end                                                 // 000000000378: BF9F0000
	s_code_end                                                 // 00000000037C: BF9F0000
	s_code_end                                                 // 000000000380: BF9F0000
	s_code_end                                                 // 000000000384: BF9F0000
	s_code_end                                                 // 000000000388: BF9F0000
	s_code_end                                                 // 00000000038C: BF9F0000
	s_code_end                                                 // 000000000390: BF9F0000
	s_code_end                                                 // 000000000394: BF9F0000
	s_code_end                                                 // 000000000398: BF9F0000
	s_code_end                                                 // 00000000039C: BF9F0000
	s_code_end                                                 // 0000000003A0: BF9F0000
	s_code_end                                                 // 0000000003A4: BF9F0000
	s_code_end                                                 // 0000000003A8: BF9F0000
	s_code_end                                                 // 0000000003AC: BF9F0000
	s_code_end                                                 // 0000000003B0: BF9F0000
	s_code_end                                                 // 0000000003B4: BF9F0000
	s_code_end                                                 // 0000000003B8: BF9F0000
	s_code_end                                                 // 0000000003BC: BF9F0000
