/* C interface of the C++ larp-pe, for the Rust crate's `cpp` feature
 * (crates/larp-pe/src/cpp.rs), which builds a larp.exe that reads images
 * with the C++ code.
 *
 * Each call returns one buffer that the caller frees with larp_pe_free. Its
 * format (all integers little-endian, a string is a u32 length and UTF-8 bytes):
 *
 *   u8 status: 0 ok, 1 unsupported, 2 malformed; on an error, the detail string
 *   image:   u16 machine, u16 characteristics, u32 timestamp, u16 subsystem,
 *            u16 dll_characteristics, u64 image_base, u32 size_of_image,
 *            u32 entry_rva, u64 stack_reserve, u64 stack_commit,
 *            u32 n, n x section { string name, u32 rva, u32 virtual_size,
 *                                 u32 file_offset, u32 file_size, u32 characteristics },
 *            imports, delay imports: u32 n, n x { string dll, u32 n, n x entry },
 *              entry: u8 0 + u16 hint + string name, or u8 1 + u16 ordinal; u32 iat_slot_rva
 *            u32 n, n x export { u8 has name [string], u16 ordinal, u8 has rva [u32],
 *                                u8 has forward [string] },
 *            u8 has tls [u32 directory_rva, u64 callbacks_va, u32 n, n x u32],
 *            u8 has_relocations, u8 has_exception_table, u8 has_load_config,
 *            u8 has codeview [string pdb_path, 16 bytes guid, u32 age]
 *   implib:  u32 n, n x { string dll, symbol as in an entry, u8 kind (0 code, 1 data, 2 const) },
 *            u64 other_members
 */
#ifndef LARP_PE_CAPI_H
#define LARP_PE_CAPI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct larp_pe_buffer {
    uint8_t* data;
    size_t len;
} larp_pe_buffer;

larp_pe_buffer larp_pe_parse_image(const uint8_t* data, size_t len);
larp_pe_buffer larp_pe_parse_import_library(const uint8_t* data, size_t len);
void larp_pe_free(larp_pe_buffer buffer);

#ifdef __cplusplus
}
#endif

#endif
