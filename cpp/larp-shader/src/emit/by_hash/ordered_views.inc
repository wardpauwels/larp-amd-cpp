// The entries of `by_hash::ORDERED_VIEWS`: data only, read by the code there (which says what
// an entry means); not part of the translator's identity (`crate::sources`): each
// program's cache key takes what applies to it (`crate::emit::rules_for`).
// (Converted from the Rust crate's data file of the same name.)
const std::vector<std::uint64_t> ORDERED_VIEWS = {
    // PS_PedTexturedCutOutTint_Zero, ten builds: the console's rasterizer-ordered views
    // (primitive-ordered pixel shading; the entries of `by_hash::CODE` for the same ten say
    // how the program enters its ordered section, and that their replacement leaves it
    // unordered). The section loads three image descriptors from the table, at 0x1e60,
    // 0x1e00 and 0x1de0 (into s[12:19], s[28:35], s[20:27]; 0x2de0-0x2df8 in the builds of
    // 12,544 bytes of code, 0x3038-0x3050 in those of 13,120), reads each at the pixel
    // (image_load glc dlc), and on two ways stores to them (three image_stores, or two)
    // before MSG_ORDERED_PS_DONE. No other instruction loads those three table offsets, and
    // these loads and stores are the program's only accesses that write or read glc: every
    // other image the program reads is translated as a read-only view. So the program's UAVs
    // are those three views, and each is declared rasterizer ordered: the host then orders
    // overlapping fragments' accesses to them in primitive order, as the console's wait does.
    0x8c5a'e9ea'0f21'58eb,
    0xa766'19e2'dcb4'5652,
    0xaafc'f40b'30b9'df18,
    0xc1da'cd75'698a'5db8,
    0xc94f'f217'93ff'd81e,
    0xf029'6ce9'fbe4'81cb,
    0x09ce'e52e'3ebb'df51,
    0x1b1b'ee1a'b00a'82b5,
    0x5ac9'e776'9a54'e90c,
    0xbb3f'113d'13bd'2788,
};
