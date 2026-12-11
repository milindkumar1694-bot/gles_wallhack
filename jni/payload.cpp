#include "payload.h"

#include <dlfcn.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <GLES3/gl3.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "egl_hook.h"
#include "log.h"
#include "resolver_hook.h"
#include "sig.h"

namespace {

// ---------------------------------------------------------------------------
// Original GL function pointers (resolved via dlsym/eglGetProcAddress)
// ---------------------------------------------------------------------------
using PFN_glDrawElements = void (*)(GLenum, GLsizei, GLenum, const void*);
using PFN_glDrawArrays = void (*)(GLenum, GLint, GLsizei);
using PFN_glDrawElementsInstanced = void (*)(GLenum, GLsizei, GLenum, const void*, GLsizei);
using PFN_glDepthFunc = void (*)(GLenum);
using PFN_glDepthRangef = void (*)(GLfloat, GLfloat);
using PFN_glDepthMask = void (*)(GLboolean);
using PFN_glShaderSource = void (*)(GLuint, GLsizei, const GLchar* const*, const GLint*);
using PFN_glCreateShader = GLuint (*)(GLenum);
using PFN_glAttachShader = void (*)(GLuint, GLuint);
using PFN_glLinkProgram = void (*)(GLuint);
using PFN_glUseProgram = void (*)(GLuint);
using PFN_glDeleteShader = void (*)(GLuint);
using PFN_glDeleteProgram = void (*)(GLuint);
using PFN_glBindBuffer = void (*)(GLenum, GLuint);
using PFN_glVertexAttribPointer = void (*)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void*);
using PFN_glBindVertexBuffer = void (*)(GLuint, GLuint, GLintptr, GLsizei);

std::atomic<void*> g_orig_glDrawElements{nullptr};
std::atomic<void*> g_orig_glDrawArrays{nullptr};
std::atomic<void*> g_orig_glDrawElementsInstanced{nullptr};
std::atomic<void*> g_orig_glDepthFunc{nullptr};
std::atomic<void*> g_orig_glDepthRangef{nullptr};
std::atomic<void*> g_orig_glDepthMask{nullptr};
std::atomic<void*> g_orig_glShaderSource{nullptr};
std::atomic<void*> g_orig_glCreateShader{nullptr};
std::atomic<void*> g_orig_glAttachShader{nullptr};
std::atomic<void*> g_orig_glLinkProgram{nullptr};
std::atomic<void*> g_orig_glUseProgram{nullptr};
std::atomic<void*> g_orig_glDeleteShader{nullptr};
std::atomic<void*> g_orig_glDeleteProgram{nullptr};
std::atomic<void*> g_orig_glBindBuffer{nullptr};
std::atomic<void*> g_orig_glVertexAttribPointer{nullptr};
std::atomic<void*> g_orig_glBindVertexBuffer{nullptr};

void set_orig_once(std::atomic<void*>& slot, void* fn, void* self_hook) {
    if (!fn || fn == self_hook) return;
    void* expected = nullptr;
    slot.compare_exchange_strong(expected, fn, std::memory_order_release);
}

template <typename Fn>
Fn get_orig(std::atomic<void*>& slot, const char* name, void* self_hook) {
    void* p = slot.load(std::memory_order_acquire);
    if (!p) {
        static std::atomic<void*> g_gles_handle{nullptr};
        void* resolved = ::dlsym(RTLD_DEFAULT, name);
        if (!resolved || resolved == self_hook) {
            void* gles = g_gles_handle.load(std::memory_order_acquire);
            if (!gles) {
                gles = ::dlopen("libGLESv2.so", RTLD_NOLOAD | RTLD_LOCAL);
                if (!gles) gles = ::dlopen("libGLES_mali.so", RTLD_NOLOAD | RTLD_LOCAL);
                if (gles) g_gles_handle.store(gles, std::memory_order_release);
            }
            if (gles) resolved = ::dlsym(gles, name);
        }
        if (!resolved || resolved == self_hook) {
            auto orig_gpa = resolver_hook_orig_eglGetProcAddress();
            resolved = orig_gpa ? orig_gpa(name) : nullptr;
        }
        if (resolved && resolved != self_hook) {
            set_orig_once(slot, resolved, self_hook);
            p = resolved;
        }
    }
    return reinterpret_cast<Fn>(p);
}

// ---------------------------------------------------------------------------
// Config, signatures, and shader/program maps
// ---------------------------------------------------------------------------
PayloadConfig g_config;
std::vector<SigEntry> g_signatures;
bool g_has_nonhash_sig = false;
std::string g_moddir = "/data/adb/modules/gles_wallhack";
std::string g_app_data_dir;

struct ProgramMatch {
    bool matched = false;
    bool needs_per_draw_match = false;
    int mode = -1;
    uint64_t primary_hash = 0;
    uint8_t hash_count = 0;
    uint64_t hashes[4]{};
};

std::mutex g_shader_mutex;
std::unordered_map<GLuint, uint64_t> g_shader_hashes;
std::unordered_map<GLuint, std::vector<GLuint>> g_program_shaders;
std::unordered_map<GLuint, ProgramMatch> g_program_cache;

// ---------------------------------------------------------------------------
// Per-thread state (POD thread_local — zero __cxa_thread_atexit)
// ---------------------------------------------------------------------------
struct ReplayRing {
    static constexpr size_t kReplayCapacity = 256;
    ReplayEntry buffer[kReplayCapacity]{};
    size_t head = 0;
    size_t count = 0;
};

struct ThreadPayloadState {
    GLuint active_program = 0;
    ProgramMatch active_match{};

    // Tracked app depth state (always reflects latest GL state requested by game)
    GLenum app_depth_func = GL_LEQUAL;
    GLfloat app_depth_near = 0.0f;
    GLfloat app_depth_far = 1.0f;
    GLboolean app_depth_mask = GL_TRUE;

    // Buffer / stride tracking
    GLuint bound_ebo = 0;
    GLint last_stride = -1;

    // Lazily allocated only when replay=1
    ReplayRing* replay = nullptr;
};

thread_local ThreadPayloadState t_state{};

void replay_ring_destroy(void* ptr) {
    auto* ring = reinterpret_cast<ReplayRing*>(ptr);
    if (!ring) return;
    for (size_t i = 0; i < ring->count; ++i) {
        size_t idx = (ring->head + i) % ReplayRing::kReplayCapacity;
        if (ring->buffer[idx].indices_copy) {
            std::free(ring->buffer[idx].indices_copy);
            ring->buffer[idx].indices_copy = nullptr;
        }
    }
    delete ring;
}

ReplayRing* get_replay_ring(ThreadPayloadState& ts) {
    if (ts.replay) return ts.replay;
    static pthread_key_t key;
    static std::once_flag once;
    std::call_once(once, []() { pthread_key_create(&key, replay_ring_destroy); });
    ts.replay = new ReplayRing();
    pthread_setspecific(key, ts.replay);
    return ts.replay;
}

// ---------------------------------------------------------------------------
// Program signature evaluation (runs once per linked/used program)
// ---------------------------------------------------------------------------
ProgramMatch evaluate_program_locked(GLuint program) {
    ProgramMatch pm{};
    if (g_signatures.empty() && !g_has_nonhash_sig) {
        return pm;
    }

    auto it = g_program_shaders.find(program);
    if (it != g_program_shaders.end()) {
        for (GLuint sh : it->second) {
            auto sit = g_shader_hashes.find(sh);
            if (sit != g_shader_hashes.end()) {
                if (pm.hash_count == 0) pm.primary_hash = sit->second;
                if (pm.hash_count < 4) {
                    pm.hashes[pm.hash_count++] = sit->second;
                }
            }
        }
    }

    if (g_has_nonhash_sig) {
        pm.matched = true;
        pm.needs_per_draw_match = true;
    }

    for (const auto& sig : g_signatures) {
        if (!sig.enabled) continue;
        if (!sig.has_shader_hash) continue;

        bool hash_hit = false;
        for (uint8_t i = 0; i < pm.hash_count; ++i) {
            if (pm.hashes[i] == sig.shader_hash_u64) {
                hash_hit = true;
                break;
            }
        }
        if (!hash_hit) continue;

        pm.matched = true;
        pm.primary_hash = sig.shader_hash_u64;
        if (sig.index_count >= 0 || sig.stride >= 0) {
            pm.needs_per_draw_match = true;
        } else if (!pm.needs_per_draw_match && pm.mode < 0) {
            pm.mode = sig.mode;
        }
    }

    return pm;
}

bool match_draw_fast(const ThreadPayloadState& ts, GLsizei count, int& out_mode) {
    if (!ts.active_match.matched) return false;
    if (!ts.active_match.needs_per_draw_match) {
        out_mode = ts.active_match.mode;
        return true;
    }

    for (const auto& sig : g_signatures) {
        if (!sig.enabled) continue;
        if (sig.has_shader_hash) {
            bool hit = false;
            for (uint8_t i = 0; i < ts.active_match.hash_count; ++i) {
                if (ts.active_match.hashes[i] == sig.shader_hash_u64) {
                    hit = true;
                    break;
                }
            }
            if (!hit) continue;
        }
        if (sig.index_count >= 0) {
            const int32_t lo = sig.index_count - sig.tolerance;
            const int32_t hi = sig.index_count + sig.tolerance;
            if (count < lo || count > hi) continue;
        }
        if (sig.stride >= 0 && ts.last_stride != sig.stride) {
            continue;
        }
        out_mode = sig.mode;
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Depth wallhack apply & restore
// ---------------------------------------------------------------------------
void apply_wallhack_depth(const ThreadPayloadState& ts, int mode_override) {
    const int mode = (mode_override >= 0) ? mode_override : g_config.mode;
    auto fn_mask = get_orig<PFN_glDepthMask>(
        g_orig_glDepthMask, "glDepthMask", reinterpret_cast<void*>(&glDepthMask_hook));
    if (fn_mask && ts.app_depth_mask != GL_FALSE) {
        fn_mask(GL_FALSE);
    }
    if (mode == 1) {
        auto fn_func = get_orig<PFN_glDepthFunc>(
            g_orig_glDepthFunc, "glDepthFunc", reinterpret_cast<void*>(&glDepthFunc_hook));
        if (fn_func && ts.app_depth_func != GL_ALWAYS) {
            fn_func(GL_ALWAYS);
        }
    } else {
        auto fn_range = get_orig<PFN_glDepthRangef>(
            g_orig_glDepthRangef, "glDepthRangef", reinterpret_cast<void*>(&glDepthRangef_hook));
        if (fn_range) {
            fn_range(0.0f, 0.0f);
        }
    }
}

void restore_depth_state(const ThreadPayloadState& ts, int mode_override) {
    const int mode = (mode_override >= 0) ? mode_override : g_config.mode;
    if (mode == 1) {
        auto fn_func = get_orig<PFN_glDepthFunc>(
            g_orig_glDepthFunc, "glDepthFunc", reinterpret_cast<void*>(&glDepthFunc_hook));
        if (fn_func && ts.app_depth_func != GL_ALWAYS) {
            fn_func(ts.app_depth_func);
        }
    } else {
        auto fn_range = get_orig<PFN_glDepthRangef>(
            g_orig_glDepthRangef, "glDepthRangef", reinterpret_cast<void*>(&glDepthRangef_hook));
        if (fn_range) {
            fn_range(ts.app_depth_near, ts.app_depth_far);
        }
    }
    auto fn_mask = get_orig<PFN_glDepthMask>(
        g_orig_glDepthMask, "glDepthMask", reinterpret_cast<void*>(&glDepthMask_hook));
    if (fn_mask && ts.app_depth_mask != GL_FALSE) {
        fn_mask(ts.app_depth_mask);
    }
}

// ---------------------------------------------------------------------------
// Learn-mode CSV logger (in-memory deduplication before disk I/O)
// ---------------------------------------------------------------------------
uint64_t pack_learn_key(GLsizei count, GLenum type, GLint stride, uint64_t shader_hash) {
    uint64_t k = shader_hash ^ (static_cast<uint64_t>(count) * 0x9e3779b97f4a7c15ULL);
    k ^= (static_cast<uint64_t>(type) << 32) | static_cast<uint32_t>(stride);
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    return k;
}

void record_draw_learn(GLsizei count, GLenum type, GLint stride, uint64_t shader_hash, bool has_hash) {
    if (g_config.learn == 0) return;

    static std::mutex csv_mutex;
    static std::unordered_set<uint64_t> seen_tuples;
    static std::ofstream csv_file;
    static bool csv_failed = false;
    static int line_count = 0;

    if (line_count >= 4096 || csv_failed) return;

    const uint64_t key = pack_learn_key(count, type, stride, has_hash ? shader_hash : 0);
    std::lock_guard<std::mutex> lk(csv_mutex);
    if (line_count >= 4096 || csv_failed) return;
    if (!seen_tuples.insert(key).second) return;

    if (!csv_file.is_open()) {
        std::string mod_log_dir = g_moddir + "/log";
        mkdir(mod_log_dir.c_str(), 0755);
        char path[512];
        snprintf(path, sizeof(path), "%s/draws-%d.csv", mod_log_dir.c_str(), getpid());
        csv_file.open(path, std::ios::app);
        if (!csv_file.is_open() && !g_app_data_dir.empty()) {
            std::string fallback_dir = g_app_data_dir + "/files";
            mkdir(fallback_dir.c_str(), 0755);
            snprintf(path, sizeof(path), "%s/gleswh-draws-%d.csv",
                     fallback_dir.c_str(), getpid());
            csv_file.open(path, std::ios::app);
        }
        if (!csv_file.is_open()) {
            csv_failed = true;
            return;
        }
        csv_file << "count,type,stride,shader_hash\n";
    }

    const std::string hex_hash = has_hash ? u64_to_hex16(shader_hash) : std::string("none");
    csv_file << count << ',' << type << ',' << stride << ',' << hex_hash << '\n';
    csv_file.flush();
    line_count++;
}

// ---------------------------------------------------------------------------
// Replay buffer helpers
// ---------------------------------------------------------------------------
void replay_push(ThreadPayloadState& ts, const ReplayEntry& entry) {
    if (g_config.replay == 0) return;
    ReplayRing* ring = get_replay_ring(ts);
    if (ring->count == ReplayRing::kReplayCapacity) {
        if (ring->buffer[ring->head].indices_copy) {
            std::free(ring->buffer[ring->head].indices_copy);
            ring->buffer[ring->head].indices_copy = nullptr;
        }
        ring->buffer[ring->head] = entry;
        ring->head = (ring->head + 1) % ReplayRing::kReplayCapacity;
    } else {
        size_t idx = (ring->head + ring->count) % ReplayRing::kReplayCapacity;
        ring->buffer[idx] = entry;
        ring->count++;
    }
}

void replay_drain(ThreadPayloadState& ts) {
    if (g_config.replay == 0 || !ts.replay || ts.replay->count == 0) return;
    ReplayRing* ring = ts.replay;

    auto fn_de = get_orig<PFN_glDrawElements>(
        g_orig_glDrawElements, "glDrawElements", reinterpret_cast<void*>(&glDrawElements_hook));
    auto fn_da = get_orig<PFN_glDrawArrays>(
        g_orig_glDrawArrays, "glDrawArrays", reinterpret_cast<void*>(&glDrawArrays_hook));
    auto fn_dei = get_orig<PFN_glDrawElementsInstanced>(
        g_orig_glDrawElementsInstanced, "glDrawElementsInstanced",
        reinterpret_cast<void*>(&glDrawElementsInstanced_hook));
    auto fn_bind = get_orig<PFN_glBindBuffer>(
        g_orig_glBindBuffer, "glBindBuffer", reinterpret_cast<void*>(&glBindBuffer_hook));

    GLuint prev_ebo = ts.bound_ebo;
    for (size_t i = 0; i < ring->count; ++i) {
        size_t idx = (ring->head + i) % ReplayRing::kReplayCapacity;
        ReplayEntry& e = ring->buffer[idx];

        apply_wallhack_depth(ts, e.depth_mode);
        if (e.type == ReplayEntry::DRAW_ELEMENTS && fn_de) {
            if (fn_bind && e.ebo != prev_ebo) {
                fn_bind(GL_ELEMENT_ARRAY_BUFFER, e.ebo);
                prev_ebo = e.ebo;
            }
            fn_de(e.mode, e.count, e.index_type, e.indices_copy ? e.indices_copy : e.indices);
        } else if (e.type == ReplayEntry::DRAW_ARRAYS && fn_da) {
            fn_da(e.mode, e.first, e.count);
        } else if (e.type == ReplayEntry::DRAW_ELEMENTS_INSTANCED && fn_dei) {
            if (fn_bind && e.ebo != prev_ebo) {
                fn_bind(GL_ELEMENT_ARRAY_BUFFER, e.ebo);
                prev_ebo = e.ebo;
            }
            fn_dei(e.mode, e.count, e.index_type,
                   e.indices_copy ? e.indices_copy : e.indices, e.instancecount);
        }
        restore_depth_state(ts, e.depth_mode);

        if (e.indices_copy) {
            std::free(e.indices_copy);
            e.indices_copy = nullptr;
        }
    }

    if (fn_bind && prev_ebo != ts.bound_ebo) {
        fn_bind(GL_ELEMENT_ARRAY_BUFFER, ts.bound_ebo);
    }
    ring->count = 0;
    ring->head = 0;
}

} // namespace

// ---------------------------------------------------------------------------
// Public config & lifecycle API
// ---------------------------------------------------------------------------
PayloadConfig payload_parse_config_str(const std::string& content) {
    PayloadConfig cfg{};
    std::istringstream in(content);
    std::string line;
    auto trim = [](std::string& s) {
        size_t a = s.find_first_not_of(" \t\r\n");
        if (a == std::string::npos) { s.clear(); return; }
        size_t b = s.find_last_not_of(" \t\r\n");
        s = s.substr(a, b - a + 1);
    };
    while (std::getline(in, line)) {
        size_t p = line.find('#');
        if (p != std::string::npos) line = line.substr(0, p);
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq);
        std::string v = line.substr(eq + 1);
        trim(k);
        trim(v);
        if (k == "enabled") cfg.enabled = std::atoi(v.c_str());
        else if (k == "mode") cfg.mode = (v == "always") ? 1 : 0;
        else if (k == "replay") cfg.replay = std::atoi(v.c_str());
        else if (k == "learn") cfg.learn = std::atoi(v.c_str());
        else if (k == "debug") cfg.debug = std::atoi(v.c_str());
    }
    return cfg;
}

PayloadConfig payload_load_config_file(const char* path) {
    if (!path) return PayloadConfig{};
    std::ifstream in(path);
    if (!in.is_open()) return PayloadConfig{};
    std::ostringstream ss;
    ss << in.rdbuf();
    return payload_parse_config_str(ss.str());
}

void payload_init_with(const PayloadConfig& cfg,
                       std::vector<SigEntry> sigs,
                       const std::string& moddir,
                       const std::string& app_data_dir) {
    g_config = cfg;
    g_signatures = std::move(sigs);
    if (!moddir.empty()) g_moddir = moddir;
    g_app_data_dir = app_data_dir;

    g_has_nonhash_sig = false;
    for (const auto& s : g_signatures) {
        if (s.enabled && !s.has_shader_hash) {
            g_has_nonhash_sig = true;
            break;
        }
    }

    if (g_config.debug) {
        GLog::instance().set_moddir(g_moddir);
    }
    GLOGI("payload: config enabled=%d mode=%d replay=%d learn=%d debug=%d sigs=%zu",
          g_config.enabled, g_config.mode, g_config.replay,
          g_config.learn, g_config.debug, g_signatures.size());
}

void payload_init(const char* moddir) {
    std::string dir = moddir ? moddir : "/data/adb/modules/gles_wallhack";
    PayloadConfig cfg = payload_load_config_file((dir + "/config.txt").c_str());
    std::vector<SigEntry> sigs = load_signatures((dir + "/signatures.txt").c_str());
    payload_init_with(cfg, std::move(sigs), dir, "");
    payload_ensure_gl_originals();
}

void payload_shutdown() {}

void payload_register_orig(const char* name, void* fn) {
    if (!name || !fn) return;
    if (strcmp(name, "glDrawElements") == 0)
        set_orig_once(g_orig_glDrawElements, fn, reinterpret_cast<void*>(&glDrawElements_hook));
    else if (strcmp(name, "glDrawArrays") == 0)
        set_orig_once(g_orig_glDrawArrays, fn, reinterpret_cast<void*>(&glDrawArrays_hook));
    else if (strcmp(name, "glDrawElementsInstanced") == 0)
        set_orig_once(g_orig_glDrawElementsInstanced, fn, reinterpret_cast<void*>(&glDrawElementsInstanced_hook));
    else if (strcmp(name, "glDepthFunc") == 0)
        set_orig_once(g_orig_glDepthFunc, fn, reinterpret_cast<void*>(&glDepthFunc_hook));
    else if (strcmp(name, "glDepthRangef") == 0)
        set_orig_once(g_orig_glDepthRangef, fn, reinterpret_cast<void*>(&glDepthRangef_hook));
    else if (strcmp(name, "glDepthMask") == 0)
        set_orig_once(g_orig_glDepthMask, fn, reinterpret_cast<void*>(&glDepthMask_hook));
    else if (strcmp(name, "glShaderSource") == 0)
        set_orig_once(g_orig_glShaderSource, fn, reinterpret_cast<void*>(&glShaderSource_hook));
    else if (strcmp(name, "glCreateShader") == 0)
        set_orig_once(g_orig_glCreateShader, fn, reinterpret_cast<void*>(&glCreateShader_hook));
    else if (strcmp(name, "glAttachShader") == 0)
        set_orig_once(g_orig_glAttachShader, fn, reinterpret_cast<void*>(&glAttachShader_hook));
    else if (strcmp(name, "glLinkProgram") == 0)
        set_orig_once(g_orig_glLinkProgram, fn, reinterpret_cast<void*>(&glLinkProgram_hook));
    else if (strcmp(name, "glUseProgram") == 0)
        set_orig_once(g_orig_glUseProgram, fn, reinterpret_cast<void*>(&glUseProgram_hook));
    else if (strcmp(name, "glDeleteShader") == 0)
        set_orig_once(g_orig_glDeleteShader, fn, reinterpret_cast<void*>(&glDeleteShader_hook));
    else if (strcmp(name, "glDeleteProgram") == 0)
        set_orig_once(g_orig_glDeleteProgram, fn, reinterpret_cast<void*>(&glDeleteProgram_hook));
    else if (strcmp(name, "glBindBuffer") == 0)
        set_orig_once(g_orig_glBindBuffer, fn, reinterpret_cast<void*>(&glBindBuffer_hook));
    else if (strcmp(name, "glVertexAttribPointer") == 0)
        set_orig_once(g_orig_glVertexAttribPointer, fn, reinterpret_cast<void*>(&glVertexAttribPointer_hook));
    else if (strcmp(name, "glBindVertexBuffer") == 0)
        set_orig_once(g_orig_glBindVertexBuffer, fn, reinterpret_cast<void*>(&glBindVertexBuffer_hook));
}

void payload_ensure_gl_originals() {
    void* gles = ::dlopen("libGLESv2.so", RTLD_NOLOAD | RTLD_LOCAL);
    if (!gles) gles = ::dlopen("libGLES_mali.so", RTLD_NOLOAD | RTLD_LOCAL);
    if (!gles) gles = ::dlopen("libGLESv2.so", RTLD_NOW | RTLD_LOCAL);

    auto resolve = [&](std::atomic<void*>& slot, const char* name, void* self_hook) {
        if (slot.load(std::memory_order_acquire) != nullptr) return;
        void* fn = gles ? ::dlsym(gles, name) : nullptr;
        if (!fn || fn == self_hook) {
            auto orig_gpa = resolver_hook_orig_eglGetProcAddress();
            fn = orig_gpa ? orig_gpa(name) : nullptr;
        }
        if (fn && fn != self_hook) set_orig_once(slot, fn, self_hook);
    };

    resolve(g_orig_glDrawElements, "glDrawElements", reinterpret_cast<void*>(&glDrawElements_hook));
    resolve(g_orig_glDrawArrays, "glDrawArrays", reinterpret_cast<void*>(&glDrawArrays_hook));
    resolve(g_orig_glDrawElementsInstanced, "glDrawElementsInstanced", reinterpret_cast<void*>(&glDrawElementsInstanced_hook));
    resolve(g_orig_glDepthFunc, "glDepthFunc", reinterpret_cast<void*>(&glDepthFunc_hook));
    resolve(g_orig_glDepthRangef, "glDepthRangef", reinterpret_cast<void*>(&glDepthRangef_hook));
    resolve(g_orig_glDepthMask, "glDepthMask", reinterpret_cast<void*>(&glDepthMask_hook));
    resolve(g_orig_glShaderSource, "glShaderSource", reinterpret_cast<void*>(&glShaderSource_hook));
    resolve(g_orig_glCreateShader, "glCreateShader", reinterpret_cast<void*>(&glCreateShader_hook));
    resolve(g_orig_glAttachShader, "glAttachShader", reinterpret_cast<void*>(&glAttachShader_hook));
    resolve(g_orig_glLinkProgram, "glLinkProgram", reinterpret_cast<void*>(&glLinkProgram_hook));
    resolve(g_orig_glUseProgram, "glUseProgram", reinterpret_cast<void*>(&glUseProgram_hook));
    resolve(g_orig_glDeleteShader, "glDeleteShader", reinterpret_cast<void*>(&glDeleteShader_hook));
    resolve(g_orig_glDeleteProgram, "glDeleteProgram", reinterpret_cast<void*>(&glDeleteProgram_hook));
    resolve(g_orig_glBindBuffer, "glBindBuffer", reinterpret_cast<void*>(&glBindBuffer_hook));
    resolve(g_orig_glVertexAttribPointer, "glVertexAttribPointer", reinterpret_cast<void*>(&glVertexAttribPointer_hook));
    resolve(g_orig_glBindVertexBuffer, "glBindVertexBuffer", reinterpret_cast<void*>(&glBindVertexBuffer_hook));
}

const PayloadConfig& payload_get_config() {
    return g_config;
}

void payload_drain_replay_buffer() {
    if (!egl_hook_is_render_thread()) return;
    replay_drain(t_state);
}

// ---------------------------------------------------------------------------
// Interposed GL hooks
// ---------------------------------------------------------------------------
extern "C" {

void glDrawElements_hook(GLenum mode, GLsizei count, GLenum type, const void* indices) {
    auto orig = get_orig<PFN_glDrawElements>(
        g_orig_glDrawElements, "glDrawElements", reinterpret_cast<void*>(&glDrawElements_hook));
    if (!orig) return;

    ThreadPayloadState& ts = t_state;
    if (!egl_hook_is_render_thread() || g_config.enabled == 0) {
        orig(mode, count, type, indices);
        return;
    }

    if (g_config.learn != 0) {
        record_draw_learn(count, type, ts.last_stride,
                          ts.active_match.primary_hash, ts.active_match.hash_count > 0);
    }

    int depth_mode = -1;
    if (!match_draw_fast(ts, count, depth_mode)) {
        orig(mode, count, type, indices);
        return;
    }

    apply_wallhack_depth(ts, depth_mode);
    orig(mode, count, type, indices);
    restore_depth_state(ts, depth_mode);

    if (g_config.replay != 0) {
        ReplayEntry e{};
        e.type = ReplayEntry::DRAW_ELEMENTS;
        e.mode = mode;
        e.count = count;
        e.index_type = type;
        e.indices = indices;
        e.ebo = ts.bound_ebo;
        e.depth_mode = depth_mode;
        if (ts.bound_ebo == 0 && indices && count > 0) {
            const size_t elem_size = (type == GL_UNSIGNED_BYTE) ? 1 :
                                     (type == GL_UNSIGNED_SHORT) ? 2 : 4;
            const size_t total = static_cast<size_t>(count) * elem_size;
            e.indices_copy = std::malloc(total);
            if (e.indices_copy) {
                std::memcpy(e.indices_copy, indices, total);
                e.indices_copy_size = total;
            }
        }
        replay_push(ts, e);
    }
}

void glDrawArrays_hook(GLenum mode, GLint first, GLsizei count) {
    auto orig = get_orig<PFN_glDrawArrays>(
        g_orig_glDrawArrays, "glDrawArrays", reinterpret_cast<void*>(&glDrawArrays_hook));
    if (!orig) return;

    ThreadPayloadState& ts = t_state;
    if (!egl_hook_is_render_thread() || g_config.enabled == 0) {
        orig(mode, first, count);
        return;
    }

    if (g_config.learn != 0) {
        record_draw_learn(count, GL_NONE, ts.last_stride,
                          ts.active_match.primary_hash, ts.active_match.hash_count > 0);
    }

    int depth_mode = -1;
    if (!match_draw_fast(ts, count, depth_mode)) {
        orig(mode, first, count);
        return;
    }

    apply_wallhack_depth(ts, depth_mode);
    orig(mode, first, count);
    restore_depth_state(ts, depth_mode);

    if (g_config.replay != 0) {
        ReplayEntry e{};
        e.type = ReplayEntry::DRAW_ARRAYS;
        e.mode = mode;
        e.count = count;
        e.index_type = GL_NONE;
        e.first = first;
        e.depth_mode = depth_mode;
        replay_push(ts, e);
    }
}

void glDrawElementsInstanced_hook(GLenum mode, GLsizei count, GLenum type,
                                  const void* indices, GLsizei instancecount) {
    auto orig = get_orig<PFN_glDrawElementsInstanced>(
        g_orig_glDrawElementsInstanced, "glDrawElementsInstanced",
        reinterpret_cast<void*>(&glDrawElementsInstanced_hook));
    if (!orig) return;

    ThreadPayloadState& ts = t_state;
    if (!egl_hook_is_render_thread() || g_config.enabled == 0) {
        orig(mode, count, type, indices, instancecount);
        return;
    }

    if (g_config.learn != 0) {
        record_draw_learn(count, type, ts.last_stride,
                          ts.active_match.primary_hash, ts.active_match.hash_count > 0);
    }

    int depth_mode = -1;
    if (!match_draw_fast(ts, count, depth_mode)) {
        orig(mode, count, type, indices, instancecount);
        return;
    }

    apply_wallhack_depth(ts, depth_mode);
    orig(mode, count, type, indices, instancecount);
    restore_depth_state(ts, depth_mode);

    if (g_config.replay != 0) {
        ReplayEntry e{};
        e.type = ReplayEntry::DRAW_ELEMENTS_INSTANCED;
        e.mode = mode;
        e.count = count;
        e.index_type = type;
        e.indices = indices;
        e.instancecount = instancecount;
        e.ebo = ts.bound_ebo;
        e.depth_mode = depth_mode;
        if (ts.bound_ebo == 0 && indices && count > 0) {
            const size_t elem_size = (type == GL_UNSIGNED_BYTE) ? 1 :
                                     (type == GL_UNSIGNED_SHORT) ? 2 : 4;
            const size_t total = static_cast<size_t>(count) * elem_size;
            e.indices_copy = std::malloc(total);
            if (e.indices_copy) {
                std::memcpy(e.indices_copy, indices, total);
                e.indices_copy_size = total;
            }
        }
        replay_push(ts, e);
    }
}

void glDepthFunc_hook(GLenum func) {
    t_state.app_depth_func = func;
    auto orig = get_orig<PFN_glDepthFunc>(
        g_orig_glDepthFunc, "glDepthFunc", reinterpret_cast<void*>(&glDepthFunc_hook));
    if (orig) orig(func);
}

void glDepthRangef_hook(GLfloat n, GLfloat f) {
    t_state.app_depth_near = n;
    t_state.app_depth_far = f;
    auto orig = get_orig<PFN_glDepthRangef>(
        g_orig_glDepthRangef, "glDepthRangef", reinterpret_cast<void*>(&glDepthRangef_hook));
    if (orig) orig(n, f);
}

void glDepthMask_hook(GLboolean flag) {
    t_state.app_depth_mask = flag;
    auto orig = get_orig<PFN_glDepthMask>(
        g_orig_glDepthMask, "glDepthMask", reinterpret_cast<void*>(&glDepthMask_hook));
    if (orig) orig(flag);
}

void glShaderSource_hook(GLuint shader, GLsizei count,
                         const GLchar* const* string, const GLint* length) {
    if (count > 0 && string) {
        uint64_t h = 0xcbf29ce484222325ULL;
        size_t total_len = 0;
        for (GLsizei i = 0; i < count; ++i) {
            if (!string[i]) continue;
            const size_t len = (length && length[i] >= 0)
                                   ? static_cast<size_t>(length[i])
                                   : std::strlen(string[i]);
            const uint8_t* p = reinterpret_cast<const uint8_t*>(string[i]);
            for (size_t j = 0; j < len; ++j) {
                h ^= p[j];
                h *= 0x100000001b3ULL;
            }
            total_len += len;
        }
        if (total_len > 0) {
            {
                std::lock_guard<std::mutex> lk(g_shader_mutex);
                g_shader_hashes[shader] = h;
            }
            if (g_config.debug) {
                GLOGD("glShaderSource: shader=%u hash=%016llx len=%zu",
                      shader, static_cast<unsigned long long>(h), total_len);
            }
        }
    }

    auto orig = get_orig<PFN_glShaderSource>(
        g_orig_glShaderSource, "glShaderSource", reinterpret_cast<void*>(&glShaderSource_hook));
    if (orig) orig(shader, count, string, length);
}

GLuint glCreateShader_hook(GLenum type) {
    auto orig = get_orig<PFN_glCreateShader>(
        g_orig_glCreateShader, "glCreateShader", reinterpret_cast<void*>(&glCreateShader_hook));
    return orig ? orig(type) : 0;
}

void glAttachShader_hook(GLuint program, GLuint shader) {
    {
        std::lock_guard<std::mutex> lk(g_shader_mutex);
        g_program_shaders[program].push_back(shader);
        g_program_cache.erase(program);
    }
    auto orig = get_orig<PFN_glAttachShader>(
        g_orig_glAttachShader, "glAttachShader", reinterpret_cast<void*>(&glAttachShader_hook));
    if (orig) orig(program, shader);
}

void glLinkProgram_hook(GLuint program) {
    auto orig = get_orig<PFN_glLinkProgram>(
        g_orig_glLinkProgram, "glLinkProgram", reinterpret_cast<void*>(&glLinkProgram_hook));
    if (orig) orig(program);

    std::lock_guard<std::mutex> lk(g_shader_mutex);
    g_program_cache[program] = evaluate_program_locked(program);
}

void glUseProgram_hook(GLuint program) {
    ThreadPayloadState& ts = t_state;
    if (program != ts.active_program) {
        ts.active_program = program;
        if (program == 0) {
            ts.active_match = ProgramMatch{};
        } else {
            std::lock_guard<std::mutex> lk(g_shader_mutex);
            auto it = g_program_cache.find(program);
            if (it == g_program_cache.end()) {
                it = g_program_cache.emplace(program, evaluate_program_locked(program)).first;
            }
            ts.active_match = it->second;
        }
    }

    auto orig = get_orig<PFN_glUseProgram>(
        g_orig_glUseProgram, "glUseProgram", reinterpret_cast<void*>(&glUseProgram_hook));
    if (orig) orig(program);
}

void glDeleteShader_hook(GLuint shader) {
    {
        std::lock_guard<std::mutex> lk(g_shader_mutex);
        g_shader_hashes.erase(shader);
    }
    auto orig = get_orig<PFN_glDeleteShader>(
        g_orig_glDeleteShader, "glDeleteShader", reinterpret_cast<void*>(&glDeleteShader_hook));
    if (orig) orig(shader);
}

void glDeleteProgram_hook(GLuint program) {
    {
        std::lock_guard<std::mutex> lk(g_shader_mutex);
        g_program_shaders.erase(program);
        g_program_cache.erase(program);
    }
    if (t_state.active_program == program) {
        t_state.active_program = 0;
        t_state.active_match = ProgramMatch{};
    }
    auto orig = get_orig<PFN_glDeleteProgram>(
        g_orig_glDeleteProgram, "glDeleteProgram", reinterpret_cast<void*>(&glDeleteProgram_hook));
    if (orig) orig(program);
}

void glBindBuffer_hook(GLenum target, GLuint buffer) {
    if (target == GL_ELEMENT_ARRAY_BUFFER) {
        t_state.bound_ebo = buffer;
    }
    auto orig = get_orig<PFN_glBindBuffer>(
        g_orig_glBindBuffer, "glBindBuffer", reinterpret_cast<void*>(&glBindBuffer_hook));
    if (orig) orig(target, buffer);
}

void glVertexAttribPointer_hook(GLuint index, GLint size, GLenum type,
                                GLboolean normalized, GLsizei stride,
                                const void* pointer) {
    if (stride > 0 && index < 16) {
        t_state.last_stride = stride;
    }
    auto orig = get_orig<PFN_glVertexAttribPointer>(
        g_orig_glVertexAttribPointer, "glVertexAttribPointer",
        reinterpret_cast<void*>(&glVertexAttribPointer_hook));
    if (orig) orig(index, size, type, normalized, stride, pointer);
}

void glBindVertexBuffer_hook(GLuint bindingindex, GLuint buffer,
                             GLintptr offset, GLsizei stride) {
    if (stride > 0 && bindingindex < 16) {
        t_state.last_stride = stride;
    }
    auto orig = get_orig<PFN_glBindVertexBuffer>(
        g_orig_glBindVertexBuffer, "glBindVertexBuffer",
        reinterpret_cast<void*>(&glBindVertexBuffer_hook));
    if (orig) orig(bindingindex, buffer, offset, stride);
}

} // extern "C"
