// The entries of `by_hash::DEFRAG_SCAN`: data only, read by the code there (which says what
// an entry means); not part of the translator's identity (`crate::sources`): each
// program's cache key takes what applies to it (`crate::emit::rules_for`).
// (Converted from the Rust crate's data file of the same name.)
const std::vector<std::uint32_t> DEFRAG_SCAN = {
        // v24 = capacity, v25 = tag size, v4 = unit shift (read at 0xbc-0xc4)
        0xBF8C'C07F, // 0cc s_waitcnt 0xc07f
        0x7D84'0080, // 0d0 v_cmp_eq_u32 vcc, 0, v0
        0xBE82'246A, // 0d4 s_and_saveexec_b64 s2, vcc
        0xBF88'002B, // 0d8 s_cbranch_execz FEND
        0x7E16'0280, // 0dc v_mov_b32 v11, 0
        0xD8D8'0014, // 0e0 ds_read_b32 v5, [v11 + 20]
        0x0500'000B,
        0xD8D8'0010, // 0e8 ds_read_b32 v10, [v11 + 16]
        0x0A00'000B,
        0xD8D8'0004, // 0f0 ds_read_b32 v8, [v11 + 4]
        0x0800'000B,
        0xBF8C'C07F, // 0f8 s_waitcnt 0xc07f
        0x7D84'0AC1, // 0fc v_cmp_eq_u32 vcc, -1, v5
        0xBF87'0021, // 100 s_cbranch_vccnz FEND
        0x7E12'0280, // 104 FOUTER: v_mov_b32 v9, 0
        0xE030'1000, // 108 FINNER: buffer_load_dword v6, [s8.. + v5]
        0x8002'0605,
        0xBF8C'3F70, // 110 s_waitcnt 0x3f70
        0x3618'0CFF, // 114 v_and_b32 v12, lit(0xffffff), v6
        0x00FF'FFFF,
        0x3418'1904, // 11c v_lshlrev_b32 v12, v4, v12
        0xD76D'0007, // 120 v_add3_u32 v7, v5, v25, v12
        0x0432'3305,
        0x3618'0CFF, // 128 v_and_b32 v12, lit(0xfffffe), v6
        0x00FF'FFFE,
        0x7D02'0CC1, // 130 v_cmp_lt_i32 vcc, -1, v6
        0xBF86'000A, // 134 s_cbranch_vccz FNEXT
        0x7D82'1881, // 138 v_cmp_lt_u32 vcc, 1, v12
        0xBF86'0008, // 13c s_cbranch_vccz FNEXT
        0x7D82'3108, // 140 v_cmp_lt_u32 vcc, v8, v24
        0xBF86'0005, // 144 s_cbranch_vccz FFULL
        0x3418'1082, // 148 v_lshlrev_b32 v12, 2, v8
        0x4A18'18FF, // 14c v_add_nc_u32 v12, lit(0x2024), v12
        0x0000'2024,
        0xD83C'1000, // 154 ds_write2st64_b32 [v12 + 0*256], v6, [v12 + 16*256], v7
        0x0007'060C,
        0x4A10'1081, // 15c FFULL: v_add_nc_u32 v8, 1, v8
        0x4A0A'3307, // 160 FNEXT: v_add_nc_u32 v5, v7, v25
        0x7D88'1505, // 164 v_cmp_gt_u32 vcc, v5, v10
        0xBF87'0005, // 168 s_cbranch_vccnz FDONE
        0x4A12'1281, // 16c v_add_nc_u32 v9, 1, v9
        0x7D88'12C0, // 170 v_cmp_gt_u32 vcc, 64, v9
        0xBF87'FFE4, // 174 s_cbranch_vccnz FINNER
        0x7D82'3108, // 178 v_cmp_lt_u32 vcc, v8, v24
        0xBF87'FFE1, // 17c s_cbranch_vccnz FOUTER
        0xD834'0004, // 180 FDONE: ds_write_b32 [v11 + 4], v8
        0x0000'080B,
        0xBEFE'0402, // 188 FEND: s_mov_b64 exec, s2
        0x7D84'00C0, // 18c v_cmp_eq_u32 vcc, 64, v0
        0xBE82'246A, // 190 s_and_saveexec_b64 s2, vcc
        0xBF88'0026, // 194 s_cbranch_execz BEND
        0x7E16'0280, // 198 v_mov_b32 v11, 0
        0xD8D8'0010, // 19c ds_read_b32 v5, [v11 + 16]
        0x0500'000B,
        0xD8D8'0014, // 1a4 ds_read_b32 v10, [v11 + 20]
        0x0A00'000B,
        0xD8D8'0000, // 1ac ds_read_b32 v8, [v11 + 0]
        0x0800'000B,
        0xBF8C'C07F, // 1b4 s_waitcnt 0xc07f
        0x7D84'0AC1, // 1b8 v_cmp_eq_u32 vcc, -1, v5
        0xBF87'001C, // 1bc s_cbranch_vccnz BEND
        0x7E12'0280, // 1c0 BOUTER: v_mov_b32 v9, 0
        0xE030'1000, // 1c4 BINNER: buffer_load_dword v6, [s8.. + v5]
        0x8002'0605,
        0xBF8C'3F70, // 1cc s_waitcnt 0x3f70
        0x3618'0CFF, // 1d0 v_and_b32 v12, lit(0xffffff), v6
        0x00FF'FFFF,
        0x3418'1904, // 1d8 v_lshlrev_b32 v12, v4, v12
        0x4C0E'3305, // 1dc v_sub_nc_u32 v7, v5, v25
        0x4C0E'1907, // 1e0 v_sub_nc_u32 v7, v7, v12
        0x7D08'0C80, // 1e4 v_cmp_gt_i32 vcc, 0, v6
        0xBF86'0007, // 1e8 s_cbranch_vccz BNEXT
        0x7D82'3108, // 1ec v_cmp_lt_u32 vcc, v8, v24
        0xBF86'0004, // 1f0 s_cbranch_vccz BFULL
        0x3418'1082, // 1f4 v_lshlrev_b32 v12, 2, v8
        0x4A18'18A4, // 1f8 v_add_nc_u32 v12, 36, v12
        0xD83C'1000, // 1fc ds_write2st64_b32 [v12 + 0*256], v6, [v12 + 16*256], v7
        0x0007'060C,
        0x4A10'1081, // 204 BFULL: v_add_nc_u32 v8, 1, v8
        0x4C0A'3307, // 208 BNEXT: v_sub_nc_u32 v5, v7, v25
        0x7D02'1505, // 20c v_cmp_lt_i32 vcc, v5, v10
        0xBF87'0005, // 210 s_cbranch_vccnz BDONE
        0x4A12'1281, // 214 v_add_nc_u32 v9, 1, v9
        0x7D88'12C0, // 218 v_cmp_gt_u32 vcc, 64, v9
        0xBF87'FFE9, // 21c s_cbranch_vccnz BINNER
        0x7D82'3108, // 220 v_cmp_lt_u32 vcc, v8, v24
        0xBF87'FFE6, // 224 s_cbranch_vccnz BOUTER
        0xD834'0000, // 228 BDONE: ds_write_b32 [v11 + 0], v8
        0x0000'080B,
        0xBEFE'0402, // 230 BEND: s_mov_b64 exec, s2
        0xBF82'00E9, // 234 s_branch AFTER
};
