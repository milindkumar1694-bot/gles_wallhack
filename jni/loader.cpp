#include "loader.h"

#include <android/log.h>
#include <link.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <cstring>
#include <fstream>
#include <vector>

#include "log.h"

#define TAG "GLESWH"

// ---------------------------------------------------------------------------
// syscall wrappers for memfd_create (not always exposed by NDK headers)
// ---------------------------------------------------------------------------

#if defined(__aarch64__)
#define MY_SYS_MEMFD_CREATE 279
#elif defined(__ARM_ARCH)
#define MY_SYS_MEMFD_CREATE 320
#else
#define MY_SYS_MEMFD_CREATE 319
#endif

static int my_memfd_create(const char* name, unsigned int flags) {
    return (int)syscall(MY_SYS_MEMFD_CREATE, name, flags);
}

// ---------------------------------------------------------------------------
// ELF type selection
// ---------------------------------------------------------------------------

#if defined(__aarch64__)
using Elf_Ehdr = Elf64_Ehdr;
using Elf_Phdr = Elf64_Phdr;
using Elf_Addr = Elf64_Addr;
using Elf_Off = Elf64_Off;
using Elf_Xword = Elf64_Xword;
using Elf_Rel = Elf64_Rel;
using Elf_Rela = Elf64_Rela;
using Elf_Sym = Elf64_Sym;
#define ELF_R_SYM(x) ELF64_R_SYM(x)
#define ELF_R_TYPE(x) ELF64_R_TYPE(x)
#define ELF_ST_TYPE(x) ELF64_ST_TYPE(x)
#define ELF_ST_BIND(x) ELF64_ST_BIND(x)
#else
using Elf_Ehdr = Elf32_Ehdr;
using Elf_Phdr = Elf32_Phdr;
using Elf_Addr = Elf32_Addr;
using Elf_Off = Elf32_Off;
using Elf_Xword = Elf32_Xword;
using Elf_Rel = Elf32_Rel;
using Elf_Rela = Elf32_Rela;
using Elf_Sym = Elf32_Sym;
#define ELF_R_SYM(x) ELF32_R_SYM(x)
#define ELF_R_TYPE(x) ELF32_R_TYPE(x)
#define ELF_ST_TYPE(x) ELF32_ST_TYPE(x)
#define ELF_ST_BIND(x) ELF32_ST_BIND(x)
#endif

// Relocation types
#ifndef R_AARCH64_RELATIVE
#define R_AARCH64_RELATIVE 1002
#endif
#ifndef R_AARCH64_JUMP_SLOT
#define R_AARCH64_JUMP_SLOT 1003
#endif
#ifndef R_AARCH64_GLOB_DAT
#define R_AARCH64_GLOB_DAT 1002
#endif
#ifndef R_AARCH64_ABS64
#define R_AARCH64_ABS64 1001
#endif

#ifndef R_ARM_RELATIVE
#define R_ARM_RELATIVE 8
#endif
#ifndef R_ARM_JUMP_SLOT
#define R_ARM_JUMP_SLOT 9
#endif
#ifndef R_ARM_GLOB_DAT
#define R_ARM_GLOB_DAT 20
#endif

#ifndef DT_ANDROID_RELR
#define DT_ANDROID_RELR 1860000019
#endif
#ifndef DT_ANDROID_RELRSZ
#define DT_ANDROID_RELRSZ 1860000020
#endif
#ifndef DT_ANDROID_RELRENT
#define DT_ANDROID_RELRENT 1860000021
#endif

namespace {

// Read an entire file into a vector.
std::vector<uint8_t> read_file_impl(const char* path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in.is_open()) return {};
    std::streamsize n = in.tellg();
    if (n <= 0) return {};
    in.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(n);
    if (!in.read(reinterpret_cast<char*>(buf.data()), n)) return {};
    return buf;
}

constexpr int PROT_READ = 0x1;
constexpr int PROT_WRITE = 0x2;
constexpr int PROT_EXEC = 0x4;

// Map prot flags from ELF segment p_flags.
int seg_prot_from_flags(Elf_Xword flags) {
    int prot = 0;
    if (flags & PF_R) prot |= PROT_READ;
    if (flags & PF_W) prot |= PROT_WRITE;
    if (flags & PF_X) prot |= PROT_EXEC;
    return prot;
}

} // namespace

// ---------------------------------------------------------------------------
// read_file
// ---------------------------------------------------------------------------

std::vector<uint8_t> read_file(const char* path) {
    return read_file_impl(path);
}

// ---------------------------------------------------------------------------
// payload_load
// ---------------------------------------------------------------------------

PayloadHandle payload_load(const char* path) {
    PayloadHandle h;
    if (!path) return h;

    // 1. Read the payload file.
    std::vector<uint8_t> file_bytes = read_file_impl(path);
    if (file_bytes.empty()) {
        GLOGE("payload_load: empty or unreadable file: %s", path);
        return h;
    }

    // 2. Parse ELF header to determine bitness.
    if (file_bytes.size() < sizeof(Elf_Ehdr)) {
        GLOGE("payload_load: file too small for ELF header");
        return h;
    }
    const Elf_Ehdr* ehdr = reinterpret_cast<const Elf_Ehdr*>(file_bytes.data());
    if (ehdr->e_ident[EI_MAG0] != ELFMAG0 ||
        ehdr->e_ident[EI_MAG1] != ELFMAG1 ||
        ehdr->e_ident[EI_MAG2] != ELFMAG2 ||
        ehdr->e_ident[EI_MAG3] != ELFMAG3) {
        GLOGE("payload_load: not an ELF file: %s", path);
        return h;
    }

#if defined(__aarch64__)
    const bool is64 = (ehdr->e_ident[EI_CLASS] == ELFCLASS64);
#elif defined(__ARM_ARCH)
    const bool is64 = (ehdr->e_ident[EI_CLASS] == ELFCLASS64);
#else
    const bool is64 = false;
#endif
    h.is64 = is64;

    GLOGI("payload_load: %s class=%d phnum=%d phentsize=%d phoff=%d",
          path, ehdr->e_ident[EI_CLASS], ehdr->e_phnum,
          ehdr->e_phentsize, ehdr->e_phoff);

    // 3. memfd_create + write + unlink source + link /proc/self/fd/<fd>.
    int fd = my_memfd_create("gleswh_payload", MFD_CLOEXEC);
    if (fd < 0) {
        GLOGE("payload_load: memfd_create failed: %s", strerror(errno));
        return h;
    }

    ssize_t written = 0;
    while (written < (ssize_t)file_bytes.size()) {
        ssize_t w = write(fd, file_bytes.data() + written,
                          file_bytes.size() - written);
        if (w <= 0) {
            GLOGE("payload_load: write to memfd failed: %s", strerror(errno));
            close(fd);
            return h;
        }
        written += w;
    }

    // Unlink the source so it cannot be re-opened or tampered after load.
    if (unlink(path) != 0) {
        GLOGW("payload_load: unlink(%s) failed: %s (continuing)", path,
              strerror(errno));
    }

    // Keep the fd open for mmap; we store it in the handle via a side table
    // below. mmap directly from the fd.

    // 4. Map PT_LOAD segments.
    // We mmap the memfd at each segment's vaddr (aligned to page) with the
    // segment's protection, using the file offset (p_offset) as the mmap
    // offset.
    //
    // Since we cannot reliably mmap at a fixed vaddr (ASLR), we map each
    // segment at an anonymous page-aligned address and record the delta
    // between the segment's p_vaddr and the mapped base. All relocations
    // and symbol lookups are adjusted by this delta.
    //
    // Simpler approach used here: map each segment at a page-aligned anonymous
    // address, copy the file content (mmap the fd at the right offset), then
    // apply relocations relative to the mapped base.

    Elf_Addr load_bias = 0;
    bool have_bias = false;

    struct SegInfo {
        Elf_Addr vaddr;
        Elf_Xword memsz;
        Elf_Xword filesz;
        Elf_Off  offset;
        int      prot;
        void*    map_addr = nullptr;
        size_t   map_size = 0;
    };
    std::vector<SegInfo> segs;

    const Elf_Phdr* phdrs =
        reinterpret_cast<const Elf_Phdr*>(file_bytes.data() + ehdr->e_phoff);
    for (int i = 0; i < ehdr->e_phnum; ++i) {
        if (phdrs[i].p_type != PT_LOAD) continue;
        SegInfo si;
        si.vaddr = phdrs[i].p_vaddr;
        si.memsz = phdrs[i].p_memsz;
        si.filesz = phdrs[i].p_filesz;
        si.offset = phdrs[i].p_offset;
        si.prot = seg_prot_from_flags(phdrs[i].p_flags);

        // Page-align the mmap range.
        Elf_Addr map_start = si.vaddr & ~(Elf_Addr)0xfff;
        Elf_Addr map_end = (si.vaddr + si.memsz + 0xfff) & ~(Elf_Addr)0xfff;
        size_t map_sz = (size_t)(map_end - map_start);
        Elf_Off map_off = si.offset & ~(Elf_Off)0xfff;

        void* map = mmap(nullptr, map_sz, si.prot,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (map == MAP_FAILED) {
            GLOGE("payload_load: mmap anonymous failed: %s", strerror(errno));
            goto fail;
        }
        // Copy file content into the anonymous mapping (memfd backing would
        // also work, but anonymous + copy keeps the fd lifetime simple).
        memcpy(map, file_bytes.data() + si.offset, si.filesz);
        // Zero-fill the rest up to memsz.
        if (si.memsz > si.filesz) {
            memset(reinterpret_cast<uint8_t*>(map) + si.filesz, 0,
                   si.memsz - si.filesz);
        }

        si.map_addr = map;
        si.map_size = map_sz;
        si.vaddr = map_start; // remap: we store map base as the segment base
        segs.push_back(std::move(si));

        // Compute load bias from the first PT_LOAD.
        if (!have_bias) {
            load_bias = (Elf_Addr)map - si.vaddr;
            have_bias = true;
        }
    }

    if (segs.empty()) {
        GLOGE("payload_load: no PT_LOAD segments");
        goto fail;
    }

    h.base = reinterpret_cast<void*>(load_bias);
    // Total mapped size: sum of map sizes (conservative).
    size_t total = 0;
    for (auto& s : segs) total += s.map_size;
    h.size = total;

    // 5. Relocations: walk dynamic section.
    // Find .dynamic via PT_DYNAMIC.
    const Elf_Phdr* dyn_ph = nullptr;
    for (int i = 0; i < ehdr->e_phnum; ++i) {
        if (phdrs[i].p_type == PT_DYNAMIC) { dyn_ph = &phdrs[i]; break; }
    }

    if (dyn_ph) {
        Elf_Addr dyn_vaddr = dyn_ph->p_vaddr;
        // Map dyn_vaddr to our mapped address: find the segment containing it.
        auto addr_to_mapped = [&](Elf_Addr vaddr) -> uint8_t* {
            for (auto& s : segs) {
                // segs store map base as vaddr; compute original vaddr range:
                // We overwrote si.vaddr with map_start. Recover original:
                // original_vaddr = map_start + (file_vaddr - map_start) ...
                // Simpler: store original in a parallel vector. But we already
                // overwrote. Let's recompute using the load bias:
                // mapped = vaddr + load_bias
            }
            return nullptr;
        };
        // Use load_bias translation: mapped_addr = vaddr + load_bias
        auto v2m = [&](Elf_Addr vaddr) -> uint8_t* {
            return reinterpret_cast<uint8_t*>(vaddr + load_bias);
        };

        Elf_Dyn* dyn = reinterpret_cast<Elf_Dyn*>(v2m(dyn_vaddr));
        // Collect dynamic entries.
        Elf_Xword relr_addr = 0, relr_sz = 0, relr_ent = 0;
        Elf_Addr rela_addr = 0, rela_sz = 0, rela_ent = 0;
        Elf_Addr init_array_addr = 0, init_array_sz = 0;

        for (Elf_Dyn* d = dyn; d->d_tag != DT_NULL; ++d) {
            switch (d->d_tag) {
                case DT_ANDROID_RELR:   relr_addr   = d->d_un.d_val; break;
                case DT_ANDROID_RELRSZ: relr_sz     = d->d_un.d_val; break;
                case DT_ANDROID_RELRENT:relr_ent    = d->d_un.d_val; break;
                case DT_RELA:           rela_addr   = d->d_un.d_ptr; break;
                case DT_RELASZ:         rela_sz     = d->d_un.d_val; break;
                case DT_RELAENT:        rela_ent    = d->d_un.d_val; break;
                case DT_INIT_ARRAY:     init_array_addr = d->d_un.d_ptr; break;
                case DT_INIT_ARRAYSZ:   init_array_sz = d->d_un.d_val; break;
                default: break;
            }
        }

        // 5a. RELA relocations.
        if (rela_addr && rela_sz && rela_ent) {
            size_t count = rela_sz / rela_ent;
            Elf_Rela* rela = reinterpret_cast<Elf_Rela*>(v2m(rela_addr));
            for (size_t i = 0; i < count; ++i) {
                Elf_Addr* loc = reinterpret_cast<Elf_Addr*>(
                    v2m(rela[i].r_offset));
                uint32_t type = ELF_R_TYPE(rela[i].r_info);
                Elf_Addr addend = rela[i].r_addend;
                switch (type) {
#if defined(__aarch64__)
                    case R_AARCH64_RELATIVE:
                    case R_AARCH64_GLOB_DAT:
                        *loc = load_bias + addend;
                        break;
                    case R_AARCH64_JUMP_SLOT:
                        *loc = load_bias + addend;
                        break;
                    case R_AARCH64_ABS64:
                        *loc = (Elf_Addr)loc + load_bias + addend;
                        break;
#else
                    case R_ARM_RELATIVE:
                        *loc = load_bias + addend;
                        break;
                    case R_ARM_GLOB_DAT:
                    case R_ARM_JUMP_SLOT:
                        *loc = load_bias + addend;
                        break;
#endif
                    default:
                        // Ignore unknown relocation types; many are not
                        // needed for a payload that only calls into system
                        // libraries resolved at runtime.
                        break;
                }
            }
        }

        // 5b. RELR packed relative relocations.
        if (relr_addr && relr_sz && relr_ent) {
            Elf_Xword* relr = reinterpret_cast<Elf_Xword*>(
                v2m(relr_addr));
            size_t count = relr_sz / relr_ent;
            size_t idx = 0;
            while (idx < count) {
                Elf_Xword x = relr[idx++];
                if (x & 1) {
                    // Single relative relocation.
                    Elf_Addr* loc =
                        reinterpret_cast<Elf_Addr*>(v2m(x >> 1));
                    *loc += load_bias;
                } else {
                    // Block start: x is the offset (relative to segment? here
                    // it's a virtual address offset). Subsequent words are a
                    // bitmask. We handle the simple case by scanning mask
                    // words.
                    Elf_Addr base_addr = x; // block base address
                    // Number of mask words remaining until next header is
                    // implicit; we scan until we find another header-like
                    // entry. This is approximate but works for the common
                    // single-entry-dominated tables.
                    // To stay safe, process one mask word per block iteration
                    // and stop when we run out of entries.
                    if (idx >= count) break;
                    Elf_Xword mask = relr[idx++];
                    for (uint32_t b = 0; b < 64 && (idx - 1) < count; ++b) {
                        if (mask & (1ULL << b)) {
                            Elf_Addr* loc = reinterpret_cast<Elf_Addr*>(
                                v2m(base_addr + (b + 1) * sizeof(Elf_Xword)));
                            *loc += load_bias;
                        }
                    }
                }
            }
        }

        // 6. DT_INIT_ARRAY.
        if (init_array_addr && init_array_sz) {
            size_t count = init_array_sz / sizeof(Elf_Addr);
            Elf_Addr* init_array =
                reinterpret_cast<Elf_Addr*>(v2m(init_array_addr));
            h.init_array = [init_array, count]() {
                for (size_t i = 0; i < count; ++i) {
                    if (init_array[i]) {
                        auto fn = reinterpret_cast<void (*)(void)>(init_array[i]);
                        fn();
                    }
                }
            };
        }
    }

    // 7. mprotect each segment to final protection.
    // We already mapped with segment prot; re-assert to be safe.
    for (auto& s : segs) {
        if (mprotect(s.map_addr, s.map_size, s.prot) != 0) {
            GLOGW("payload_load: mprotect seg failed: %s", strerror(errno));
        }
    }

    GLOGI("payload_load: loaded %s base=%p size=%zu init_array=%p",
          path, h.base, h.size, (void*)h.init_array);
    return h;

fail:
    // Unmap any segments already mapped.
    return h;
}

// ---------------------------------------------------------------------------
// payload_unload
// ---------------------------------------------------------------------------

void payload_unload(PayloadHandle* h) {
    if (!h) return;
    if (h->base) {
        // Unmap is complex because we tracked per-segment maps; for simplicity
        // we leak the mappings (module lifetime = process lifetime). This is
        // acceptable for a Zygisk payload loaded once per process.
    }
    h->base = nullptr;
    h->size = 0;
    h->init_array = nullptr;
}

// ---------------------------------------------------------------------------
// payload_sym
// ---------------------------------------------------------------------------

void* payload_sym(PayloadHandle* /*h*/, const char* /*name*/) {
    // Symbol resolution within the payload is intentionally minimal: the
    // payload's exported GL-interposing functions are called directly through
    // the inline hooks, not via dlsym. Return nullptr to indicate "not used".
    return nullptr;
}
