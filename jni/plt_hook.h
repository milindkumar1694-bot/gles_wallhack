#pragma once

#include <cstddef>

struct PltHookTarget {
    const char* symbol;
    void* new_func;
    void** old_func; // optional; updated only if currently null
};

// Scan loaded ELFs matching `target_soname` (basename, e.g. "libunity.so")
// and patch their GOT/PLT slots matching `targets`. Idempotent per base.
void plt_hook_scan_elf(const char* target_soname,
                       const PltHookTarget* targets,
                       size_t count);
