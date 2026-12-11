#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Opaque handle to a loaded payload ELF. The caller casts the return value to
// a function pointer of the desired signature after resolving symbols via the
// returned symbol table (dlsym on libEGL/libGLESv2 is still used for GL
// entry points; the payload itself is resolved through our custom linker).
struct PayloadHandle {
    void* base = nullptr;          // mmap'd ELF load base
    size_t size = 0;               // total mapped size
    bool is64 = false;
    void (*init_array)(void) = nullptr; // DT_INIT_ARRAY entry, if any
};

// Load a payload ELF (arm64-v8a.so or armeabi-v7a.so) from `path` into the
// current process using a custom ELF linker (not android_dlopen_ext).
//
// Steps:
//   1. Read file bytes.
//   2. memfd_create(MFD_CLOEXEC), write bytes, ftruncate.
//   3. unlink(source path) so the file cannot be re-opened/tampered.
//   4. linkat /proc/self/fd/<fd> -> a temporary path (optional, keeps fd
//      alive via a named reference).
//   5. close the memfd (the link keeps the object alive).
//   6. Parse ELF header (32 or 64 bit).
//   7. mmap each PT_LOAD segment with the segment's prot/flags.
//   8. Apply RELA relocations (and RELR packed relative relocations if
//      DT_ANDROID_RELR is present).
//   9. Run DT_INIT_ARRAY.
//  10. mprotect each segment to its final protection (R for .rodata, RX for
//      .text, RW for .data/.bss).
//
// Returns a PayloadHandle on success, with base == nullptr on failure.
// The caller must check base != nullptr before using.
PayloadHandle payload_load(const char* path);

// Release all resources associated with a PayloadHandle.
void payload_unload(PayloadHandle* h);

// Look up a symbol by name within the loaded payload. Returns nullptr if not
// found. (Simple: walks .dynsym / .symtab string table.)
void* payload_sym(PayloadHandle* h, const char* name);

// Read the entire file at `path` into a freshly allocated buffer. Returns
// nullptr on failure; *out_size is set on success.
std::vector<uint8_t> read_file(const char* path);
