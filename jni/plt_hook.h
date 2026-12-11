#pragma once

#include <cstddef>

struct PltHookTarget {
    const char* symbol;
    void* new_func;
    void** old_func; // optional; updated only if currently null
};

// Scan all currently loaded ELFs via dl_iterate_phdr and patch any newly
// loaded library's GOT/PLT slots matching `targets`. Skips our own module,
// linker/vdso, and core C/dl runtime libraries. Thread-safe and idempotent
// per loaded ELF base address.
void plt_hook_scan_loaded(const PltHookTarget* targets, size_t count);
