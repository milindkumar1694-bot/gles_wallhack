#include "plt_hook.h"

#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_set>

#include "log.h"

namespace {

#if defined(__LP64__)
using Elf_Phdr = Elf64_Phdr;
using Elf_Dyn  = Elf64_Dyn;
using Elf_Sym  = Elf64_Sym;
using Elf_Rel  = Elf64_Rel;
using Elf_Rela = Elf64_Rela;
using Elf_Addr = Elf64_Addr;
using Elf_Xword = Elf64_Xword;
#define ELF_R_SYM(x)  ELF64_R_SYM(x)
#define ELF_R_TYPE(x) ELF64_R_TYPE(x)
#else
using Elf_Phdr = Elf32_Phdr;
using Elf_Dyn  = Elf32_Dyn;
using Elf_Sym  = Elf32_Sym;
using Elf_Rel  = Elf32_Rel;
using Elf_Rela = Elf32_Rela;
using Elf_Addr = Elf32_Addr;
using Elf_Xword = Elf32_Xword;
#define ELF_R_SYM(x)  ELF32_R_SYM(x)
#define ELF_R_TYPE(x) ELF32_R_TYPE(x)
#endif

static bool is_got_reloc_type(uint32_t r_type) {
#if defined(__aarch64__)
    return r_type == R_AARCH64_JUMP_SLOT ||
           r_type == R_AARCH64_GLOB_DAT ||
           r_type == R_AARCH64_ABS64;
#elif defined(__arm__)
    return r_type == R_ARM_JUMP_SLOT ||
           r_type == R_ARM_GLOB_DAT ||
           r_type == R_ARM_ABS32;
#else
    (void)r_type;
    return false;
#endif
}

static bool is_in_loaded_segments(const struct dl_phdr_info* info, Elf_Addr addr) {
    for (ElfW(Half) i = 0; i < info->dlpi_phnum; ++i) {
        const Elf_Phdr& ph = info->dlpi_phdr[i];
        if (ph.p_type != PT_LOAD) continue;
        const Elf_Addr seg_start = info->dlpi_addr + ph.p_vaddr;
        const Elf_Addr seg_end = seg_start + ph.p_memsz;
        if (addr >= seg_start && addr < seg_end) {
            return true;
        }
    }
    return false;
}

static bool should_skip_elf(const struct dl_phdr_info* info, Elf_Addr self_addr) {
    if (is_in_loaded_segments(info, self_addr)) {
        return true;
    }
    const char* name = info->dlpi_name;
    if (!name || name[0] == '\0') return true;
    if (name[0] == '[') return true; // [vdso], etc.

    const char* base = strrchr(name, '/');
    base = base ? (base + 1) : name;

    static const char* kSkip[] = {
        "linker",
        "linker64",
        "libc.so",
        "libm.so",
        "libdl.so",
        "liblog.so",
        "libz.so",
        "libc++.so",
        "libc++_shared.so",
        "libGLESv1_CM.so",
        "libGLESv2.so",
        "libGLESv3.so",
        "libGLES_mali.so",
        nullptr
    };
    for (int i = 0; kSkip[i]; ++i) {
        if (strcmp(base, kSkip[i]) == 0) return true;
    }
    return false;
}

static Elf_Addr resolve_dyn_ptr(const struct dl_phdr_info* info, Elf_Addr raw_ptr) {
    if (raw_ptr == 0) return 0;
    if (info->dlpi_addr == 0) return raw_ptr;
    if (is_in_loaded_segments(info, raw_ptr)) return raw_ptr;
    return info->dlpi_addr + raw_ptr;
}

static void patch_got_slot(Elf_Addr* slot, void* new_func, void** old_func,
                           Elf_Addr relro_start, Elf_Addr relro_end,
                           uintptr_t page_size) {
    const uintptr_t addr = reinterpret_cast<uintptr_t>(slot);
    const uintptr_t page_start = addr & ~(page_size - 1);
    const size_t span = (addr + sizeof(Elf_Addr) > page_start + page_size)
                            ? (page_size * 2)
                            : page_size;

    if (mprotect(reinterpret_cast<void*>(page_start), span, PROT_READ | PROT_WRITE) != 0) {
        return;
    }

    const Elf_Addr cur = *slot;
    const Elf_Addr target = static_cast<Elf_Addr>(reinterpret_cast<uintptr_t>(new_func));
    if (cur != target) {
        if (old_func && *old_func == nullptr && cur != 0) {
            *old_func = reinterpret_cast<void*>(static_cast<uintptr_t>(cur));
        }
        *slot = target;
    }

    if (relro_start < relro_end &&
        addr >= static_cast<uintptr_t>(relro_start) &&
        addr < static_cast<uintptr_t>(relro_end)) {
        mprotect(reinterpret_cast<void*>(page_start), span, PROT_READ);
    }
}

struct ScanCtx {
    const PltHookTarget* targets;
    size_t count;
    Elf_Addr self_addr;
    uintptr_t page_size;
    std::unordered_set<Elf_Addr>* patched_bases;
};

static const PltHookTarget* find_target(const char* sym_name,
                                        const PltHookTarget* targets,
                                        size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(sym_name, targets[i].symbol) == 0) {
            return &targets[i];
        }
    }
    return nullptr;
}

static int phdr_callback(struct dl_phdr_info* info, size_t /*size*/, void* data) {
    auto* ctx = static_cast<ScanCtx*>(data);
    if (!info || !info->dlpi_phdr) return 0;
    if (should_skip_elf(info, ctx->self_addr)) return 0;

    if (ctx->patched_bases->find(info->dlpi_addr) != ctx->patched_bases->end()) {
        return 0;
    }
    ctx->patched_bases->insert(info->dlpi_addr);

    const Elf_Phdr* dyn_ph = nullptr;
    Elf_Addr relro_start = 0;
    Elf_Addr relro_end = 0;

    for (ElfW(Half) i = 0; i < info->dlpi_phnum; ++i) {
        const Elf_Phdr& ph = info->dlpi_phdr[i];
        if (ph.p_type == PT_DYNAMIC) {
            dyn_ph = &ph;
        } else if (ph.p_type == PT_GNU_RELRO) {
            relro_start = info->dlpi_addr + ph.p_vaddr;
            relro_end = relro_start + ph.p_memsz;
        }
    }
    if (!dyn_ph) return 0;

    const Elf_Dyn* dyn = reinterpret_cast<const Elf_Dyn*>(
        info->dlpi_addr + dyn_ph->p_vaddr);

    Elf_Addr strtab_raw = 0;
    Elf_Xword strsz = 0;
    Elf_Addr symtab_raw = 0;
    Elf_Addr jmprel_raw = 0;
    Elf_Xword pltrelsz = 0;
    Elf_Xword pltrel_type = 0;
    Elf_Addr rela_raw = 0;
    Elf_Xword relasz = 0;
    Elf_Addr rel_raw = 0;
    Elf_Xword relsz = 0;

    for (const Elf_Dyn* d = dyn; d->d_tag != DT_NULL; ++d) {
        switch (d->d_tag) {
            case DT_STRTAB:   strtab_raw = d->d_un.d_ptr; break;
            case DT_STRSZ:    strsz = d->d_un.d_val; break;
            case DT_SYMTAB:   symtab_raw = d->d_un.d_ptr; break;
            case DT_JMPREL:   jmprel_raw = d->d_un.d_ptr; break;
            case DT_PLTRELSZ: pltrelsz = d->d_un.d_val; break;
            case DT_PLTREL:   pltrel_type = d->d_un.d_val; break;
            case DT_RELA:     rela_raw = d->d_un.d_ptr; break;
            case DT_RELASZ:   relasz = d->d_un.d_val; break;
            case DT_REL:      rel_raw = d->d_un.d_ptr; break;
            case DT_RELSZ:    relsz = d->d_un.d_val; break;
            default: break;
        }
    }

    const char* strtab = reinterpret_cast<const char*>(resolve_dyn_ptr(info, strtab_raw));
    const Elf_Sym* symtab = reinterpret_cast<const Elf_Sym*>(resolve_dyn_ptr(info, symtab_raw));
    if (!strtab || !symtab || strsz == 0) return 0;

    auto process_rel = [&](Elf_Addr r_offset, Elf_Xword r_info) {
        const uint32_t r_type = static_cast<uint32_t>(ELF_R_TYPE(r_info));
        if (!is_got_reloc_type(r_type)) return;
        const uint32_t sym_idx = static_cast<uint32_t>(ELF_R_SYM(r_info));
        if (sym_idx == 0) return;

        const Elf_Sym& sym = symtab[sym_idx];
        if (sym.st_name == 0 || sym.st_name >= strsz) return;

        const char* sym_name = strtab + sym.st_name;
        const PltHookTarget* hit = find_target(sym_name, ctx->targets, ctx->count);
        if (!hit) return;

        Elf_Addr* slot = reinterpret_cast<Elf_Addr*>(info->dlpi_addr + r_offset);
        if (!is_in_loaded_segments(info, reinterpret_cast<Elf_Addr>(slot))) return;

        patch_got_slot(slot, hit->new_func, hit->old_func,
                       relro_start, relro_end, ctx->page_size);
    };

    if (jmprel_raw && pltrelsz) {
        const Elf_Addr jmprel = resolve_dyn_ptr(info, jmprel_raw);
        if (pltrel_type == DT_RELA) {
            const auto* entries = reinterpret_cast<const Elf_Rela*>(jmprel);
            const size_t n = static_cast<size_t>(pltrelsz / sizeof(Elf_Rela));
            for (size_t i = 0; i < n; ++i) {
                process_rel(entries[i].r_offset, entries[i].r_info);
            }
        } else if (pltrel_type == DT_REL) {
            const auto* entries = reinterpret_cast<const Elf_Rel*>(jmprel);
            const size_t n = static_cast<size_t>(pltrelsz / sizeof(Elf_Rel));
            for (size_t i = 0; i < n; ++i) {
                process_rel(entries[i].r_offset, entries[i].r_info);
            }
        }
    }

    if (rela_raw && relasz) {
        const auto* entries = reinterpret_cast<const Elf_Rela*>(resolve_dyn_ptr(info, rela_raw));
        const size_t n = static_cast<size_t>(relasz / sizeof(Elf_Rela));
        for (size_t i = 0; i < n; ++i) {
            process_rel(entries[i].r_offset, entries[i].r_info);
        }
    }

    if (rel_raw && relsz) {
        const auto* entries = reinterpret_cast<const Elf_Rel*>(resolve_dyn_ptr(info, rel_raw));
        const size_t n = static_cast<size_t>(relsz / sizeof(Elf_Rel));
        for (size_t i = 0; i < n; ++i) {
            process_rel(entries[i].r_offset, entries[i].r_info);
        }
    }

    return 0;
}

} // namespace

void plt_hook_scan_loaded(const PltHookTarget* targets, size_t count) {
    if (!targets || count == 0) return;

    static std::mutex g_scan_mutex;
    static std::unordered_set<Elf_Addr> g_patched_bases;
    static const uintptr_t kPageSize = static_cast<uintptr_t>(sysconf(_SC_PAGESIZE));

    const Elf_Addr self_addr = static_cast<Elf_Addr>(
        reinterpret_cast<uintptr_t>(&plt_hook_scan_loaded));

    std::lock_guard<std::mutex> lk(g_scan_mutex);
    ScanCtx ctx{targets, count, self_addr, kPageSize, &g_patched_bases};
    dl_iterate_phdr(phdr_callback, &ctx);
}
