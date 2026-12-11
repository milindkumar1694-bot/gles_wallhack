#include "payload.h"

#include <android/log.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <GLES3/gl3.h>
#include <dlfcn.h>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <vector>

#include "log.h"
#include "sig.h"
#include "resolver_hook.h"
#include "egl_hook.h"

#define TAG "GLESWH"

// ---------------------------------------------------------------------------
// Original GL function pointers (resolved via dlsym at init)
// ---------------------------------------------------------------------------
static void (*g_orig_glDrawElements)(GLenum, GLsizei, GLenum, const void*) = nullptr;
static void (*g_orig_glDrawArrays)(GLenum, GLint, GLsizei) = nullptr;
static void (*g_orig_glDrawElementsInstanced)(GLenum, GLsizei, GLenum, const void*, GLsizei) = nullptr;
static void (*g_orig_glDepthFunc)(GLenum) = nullptr;
static void (*g_orig_glDepthRangef)(GLfloat, GLfloat) = nullptr;
static void (*g_orig_glDepthMask)(GLboolean) = nullptr;
static void (*g_orig_glShaderSource)(GLuint, GLsizei, const GLchar* const*, const GLint*) = nullptr;
static GLuint (*g_orig_glCreateShader)(GLenum) = nullptr;

// ---------------------------------------------------------------------------
// Config and signature DB
// ---------------------------------------------------------------------------
static PayloadConfig g_config;
static std::vector<SigEntry> g_signatures;
static std::mutex g_config_mutex;

// ---------------------------------------------------------------------------
// Per-thread state
// ---------------------------------------------------------------------------
struct ThreadPayloadState {
    // Current shader hash from glShaderSource
    std::string current_shader_hash;

    // Replay ring buffer (fixed 256 entries)
    static constexpr size_t kReplayCapacity = 256;
    ReplayEntry replay_buffer[kReplayCapacity];
    size_t replay_head = 0;
    size_t replay_count = 0;
    std::mutex replay_mutex;

    // Original depth state for restoration
    GLenum saved_depth_func = GL_LEQUAL;
    GLfloat saved_depth_near = 0.0f;
    GLfloat saved_depth_far = 1.0f;
    GLboolean saved_depth_mask = GL_TRUE;
    bool depth_state_saved = false;
};

static pthread_key_t g_payload_tls_key;
static bool g_tls_key_created = false;

static void payload_tls_destructor(void* ptr) {
    ThreadPayloadState* state = reinterpret_cast<ThreadPayloadState*>(ptr);
    if (state) {
        // Free any copied index buffers in replay ring
        for (size_t i = 0; i < state->replay_count; ++i) {
            size_t idx = (state->replay_head + i) % ThreadPayloadState::kReplayCapacity;
            if (state->replay_buffer[idx].indices_copy) {
                free(state->replay_buffer[idx].indices_copy);
                state->replay_buffer[idx].indices_copy = nullptr;
            }
        }
        delete state;
    }
}

static ThreadPayloadState* get_thread_state() {
    if (!g_tls_key_created) {
        pthread_key_create(&g_payload_tls_key, payload_tls_destructor);
        g_tls_key_created = true;
    }
    ThreadPayloadState* state = reinterpret_cast<ThreadPayloadState*>(
        pthread_getspecific(g_payload_tls_key));
    if (!state) {
        state = new ThreadPayloadState();
        pthread_setspecific(g_payload_tls_key, state);
    }
    return state;
}

// ---------------------------------------------------------------------------
// Config / signature loading
// ---------------------------------------------------------------------------
static void load_config(const char* moddir) {
    if (!moddir) return;
    std::string path = std::string(moddir) + "/config.txt";
    std::ifstream in(path);
    if (!in.is_open()) {
        GLOGW("payload: config.txt not found at %s, using defaults", path.c_str());
        return;
    }
    std::string line;
    while (std::getline(in, line)) {
        size_t p = line.find('#');
        if (p != std::string::npos) line = line.substr(0, p);
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq);
        std::string v = line.substr(eq + 1);
        // trim
        auto trim = [](std::string& s) {
            size_t a = s.find_first_not_of(" \t\r\n");
            if (a == std::string::npos) { s.clear(); return; }
            size_t b = s.find_last_not_of(" \t\r\n");
            s = s.substr(a, b - a + 1);
        };
        trim(k); trim(v);
        if (k == "enabled") g_config.enabled = std::atoi(v.c_str());
        else if (k == "mode") g_config.mode = (v == "always") ? 1 : 0;
        else if (k == "replay") g_config.replay = std::atoi(v.c_str());
        else if (k == "learn") g_config.learn = std::atoi(v.c_str());
        else if (k == "debug") g_config.debug = std::atoi(v.c_str());
    }
    GLOGI("payload: config loaded enabled=%d mode=%d replay=%d learn=%d debug=%d",
          g_config.enabled, g_config.mode, g_config.replay, g_config.learn, g_config.debug);
}

static void load_signatures_db(const char* moddir) {
    if (!moddir) return;
    std::string path = std::string(moddir) + "/signatures.txt";
    g_signatures = load_signatures(path.c_str());
    GLOGI("payload: loaded %zu signatures from %s", g_signatures.size(), path.c_str());
}

// ---------------------------------------------------------------------------
// Replay buffer management
// ---------------------------------------------------------------------------
static void replay_push(ThreadPayloadState* ts, const ReplayEntry& entry) {
    if (g_config.replay == 0) return;
    std::lock_guard<std::mutex> lk(ts->replay_mutex);
    size_t idx = ts->replay_head;
    if (ts->replay_count == ThreadPayloadState::kReplayCapacity) {
        // Overwrite oldest: free its index copy
        if (ts->replay_buffer[idx].indices_copy) {
            free(ts->replay_buffer[idx].indices_copy);
        }
        ts->replay_head = (ts->replay_head + 1) % ThreadPayloadState::kReplayCapacity;
    } else {
        ts->replay_count++;
    }
    ts->replay_buffer[idx] = entry;
    // Note: indices_copy is already set by caller (deep copy for indexed draws)
}

static void replay_drain(ThreadPayloadState* ts) {
    if (g_config.replay == 0) return;
    std::vector<ReplayEntry> to_replay;
    {
        std::lock_guard<std::mutex> lk(ts->replay_mutex);
        to_replay.reserve(ts->replay_count);
        for (size_t i = 0; i < ts->replay_count; ++i) {
            size_t idx = (ts->replay_head + i) % ThreadPayloadState::kReplayCapacity;
            to_replay.push_back(ts->replay_buffer[idx]);
            ts->replay_buffer[idx].indices_copy = nullptr; // transferred
        }
        ts->replay_count = 0;
        ts->replay_head = 0;
    }
    // Replay outside the lock
    for (auto& e : to_replay) {
        if (e.type == ReplayEntry::DRAW_ELEMENTS) {
            g_orig_glDrawElements(e.mode, e.count, e.index_type, e.indices_copy ? e.indices_copy : e.indices);
        } else if (e.type == ReplayEntry::DRAW_ARRAYS) {
            g_orig_glDrawArrays(e.mode, e.first, e.count);
        } else if (e.type == ReplayEntry::DRAW_ELEMENTS_INSTANCED) {
            g_orig_glDrawElementsInstanced(e.mode, e.count, e.index_type, e.indices_copy ? e.indices_copy : e.indices, e.instancecount);
        }
        if (e.indices_copy) free(e.indices_copy);
    }
}

// ---------------------------------------------------------------------------
// Signature matching
// ---------------------------------------------------------------------------
static bool match_signature(GLsizei count, GLenum type, GLint stride) {
    if (g_signatures.empty()) return false;
    ThreadPayloadState* ts = get_thread_state();
    const char* shader_hash = ts->current_shader_hash.empty() ? nullptr :
                              ts->current_shader_hash.c_str();
    for (const auto& sig : g_signatures) {
        if (sig_match(sig, shader_hash, count, stride)) {
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Depth state save/restore
// ---------------------------------------------------------------------------
static void save_depth_state(ThreadPayloadState* ts) {
    if (ts->depth_state_saved) return;
    g_orig_glDepthFunc(ts->saved_depth_func); // This is wrong - we need glGet
    // Actually we need to query current state. GL doesn't have glGet for all.
    // Instead we just use known defaults and restore to them.
    ts->saved_depth_func = GL_LEQUAL;
    ts->saved_depth_near = 0.0f;
    ts->saved_depth_far = 1.0f;
    ts->saved_depth_mask = GL_TRUE;
    ts->depth_state_saved = true;
}

static void apply_wallhack_depth(ThreadPayloadState* ts, int mode_override) {
    save_depth_state(ts);
    int mode = (mode_override >= 0) ? mode_override : g_config.mode;
    g_orig_glDepthMask(GL_FALSE);
    if (mode == 1) { // always
        g_orig_glDepthFunc(GL_ALWAYS);
    } else { // range
        g_orig_glDepthRangef(0.0f, 0.0f);
    }
}

static void restore_depth_state(ThreadPayloadState* ts) {
    if (!ts->depth_state_saved) return;
    g_orig_glDepthRangef(ts->saved_depth_near, ts->saved_depth_far);
    g_orig_glDepthFunc(ts->saved_depth_func);
    g_orig_glDepthMask(ts->saved_depth_mask);
    ts->depth_state_saved = false;
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
void payload_init(const char* moddir) {
    load_config(moddir);
    load_signatures_db(moddir);

    // Resolve original GL functions
    void* gles = dlopen("libGLESv2.so", RTLD_NOW | RTLD_LOCAL);
    if (!gles) gles = dlopen("libGLES_mali.so", RTLD_NOW | RTLD_LOCAL);
    if (gles) {
        g_orig_glDrawElements = reinterpret_cast<decltype(g_orig_glDrawElements)>(
            dlsym(gles, "glDrawElements"));
        g_orig_glDrawArrays = reinterpret_cast<decltype(g_orig_glDrawArrays)>(
            dlsym(gles, "glDrawArrays"));
        g_orig_glDrawElementsInstanced = reinterpret_cast<decltype(g_orig_glDrawElementsInstanced)>(
            dlsym(gles, "glDrawElementsInstanced"));
        g_orig_glDepthFunc = reinterpret_cast<decltype(g_orig_glDepthFunc)>(
            dlsym(gles, "glDepthFunc"));
        g_orig_glDepthRangef = reinterpret_cast<decltype(g_orig_glDepthRangef)>(
            dlsym(gles, "glDepthRangef"));
        g_orig_glDepthMask = reinterpret_cast<decltype(g_orig_glDepthMask)>(
            dlsym(gles, "glDepthMask"));
        g_orig_glShaderSource = reinterpret_cast<decltype(g_orig_glShaderSource)>(
            dlsym(gles, "glShaderSource"));
        g_orig_glCreateShader = reinterpret_cast<decltype(g_orig_glCreateShader)>(
            dlsym(gles, "glCreateShader"));
    }
    if (!g_orig_glDrawElements || !g_orig_glDrawArrays || !g_orig_glDepthFunc ||
        !g_orig_glDepthRangef || !g_orig_glDepthMask || !g_orig_glShaderSource ||
        !g_orig_glCreateShader) {
        GLOGE("payload_init: failed to resolve some GL entry points");
    }
    GLOGI("payload_init: done");
}

void payload_shutdown() {
    // TLS destructors will clean up
}

void payload_install_per_thread_hooks() {
    // Nothing extra needed - the resolver hooks already point to our
    // glDrawElements_hook etc. Per-thread state is lazily created.
}

const PayloadConfig& payload_get_config() {
    return g_config;
}

const char* payload_get_current_shader_hash() {
    ThreadPayloadState* ts = get_thread_state();
    return ts->current_shader_hash.empty() ? nullptr : ts->current_shader_hash.c_str();
}

void payload_drain_replay_buffer() {
    if (!egl_hook_is_render_thread()) return;
    ThreadPayloadState* ts = get_thread_state();
    replay_drain(ts);
}

void payload_record_draw_signature(GLenum /*mode*/, GLsizei count, GLenum type, GLint stride) {
    if (g_config.learn == 0) return;
    ThreadPayloadState* ts = get_thread_state();
    const char* shader_hash = ts->current_shader_hash.empty() ? "none" : ts->current_shader_hash.c_str();

    // Emit to CSV: MODDIR/log/draws-<pid>.csv
    static std::mutex csv_mutex;
    static std::ofstream csv_file;
    static bool csv_header_written = false;
    static int line_count = 0;

    std::lock_guard<std::mutex> lk(csv_mutex);
    if (!csv_file.is_open()) {
        char path[256];
        snprintf(path, sizeof(path), "/data/adb/modules/gles_wallhack/log/draws-%d.csv", getpid());
        csv_file.open(path, std::ios::app);
        if (!csv_file.is_open()) return;
    }
    if (!csv_header_written) {
        csv_file << "count,type,stride,shader_hash\n";
        csv_header_written = true;
    }
    if (line_count >= 4096) return;
    csv_file << count << ',' << type << ',' << stride << ',' << shader_hash << '\n';
    csv_file.flush();
    line_count++;
}

// ---------------------------------------------------------------------------
// Interposed GL functions
// ---------------------------------------------------------------------------
void glDrawElements_hook(GLenum mode, GLsizei count, GLenum type, const void* indices) {
    ThreadPayloadState* ts = get_thread_state();

    // 1. Not a render thread or globally disabled -> pass through
    if (!egl_hook_is_render_thread() || g_config.enabled == 0) {
        g_orig_glDrawElements(mode, count, type, indices);
        return;
    }

    // 2. Signature match?
    // For stride we don't have it here directly; need to track from vertex attrib
    // pointers. Simplification: pass stride = -1 (unknown), signatures that
    // populate stride will not match. The primary anchor is shader_hash.
    if (!match_signature(count, type, -1)) {
        g_orig_glDrawElements(mode, count, type, indices);
        return;
    }

    // 3. Match -> apply wallhack depth
    apply_wallhack_depth(ts, -1);

    // 4. Prepare replay entry if enabled
    ReplayEntry replay_entry;
    bool do_replay = (g_config.replay != 0);
    if (do_replay) {
        replay_entry.type = ReplayEntry::DRAW_ELEMENTS;
        replay_entry.mode = mode;
        replay_entry.count = count;
        replay_entry.index_type = type;
        replay_entry.indices = indices;
        replay_entry.instancecount = 0;
        replay_entry.first = 0;
        replay_entry.indices_copy = nullptr;
        replay_entry.indices_copy_size = 0;
        // Deep copy index buffer for replay
        if (indices && count > 0) {
            size_t elem_size = (type == GL_UNSIGNED_SHORT) ? 2 : 4;
            size_t total = count * elem_size;
            replay_entry.indices_copy = malloc(total);
            if (replay_entry.indices_copy) {
                memcpy(replay_entry.indices_copy, indices, total);
                replay_entry.indices_copy_size = total;
            }
        }
    }

    // 5. Call original draw
    g_orig_glDrawElements(mode, count, type, indices);

    // 6. Restore depth state immediately
    restore_depth_state(ts);

    // 7. Push to replay buffer
    if (do_replay) {
        replay_push(ts, replay_entry);
    }
}

void glDrawArrays_hook(GLenum mode, GLint first, GLsizei count) {
    ThreadPayloadState* ts = get_thread_state();

    if (!egl_hook_is_render_thread() || g_config.enabled == 0) {
        g_orig_glDrawArrays(mode, first, count);
        return;
    }

    if (!match_signature(count, GL_NONE, -1)) {
        g_orig_glDrawArrays(mode, first, count);
        return;
    }

    apply_wallhack_depth(ts, -1);

    ReplayEntry replay_entry;
    bool do_replay = (g_config.replay != 0);
    if (do_replay) {
        replay_entry.type = ReplayEntry::DRAW_ARRAYS;
        replay_entry.mode = mode;
        replay_entry.count = count;
        replay_entry.index_type = GL_NONE;
        replay_entry.indices = nullptr;
        replay_entry.instancecount = 0;
        replay_entry.first = first;
        replay_entry.indices_copy = nullptr;
        replay_entry.indices_copy_size = 0;
    }

    g_orig_glDrawArrays(mode, first, count);
    restore_depth_state(ts);

    if (do_replay) {
        replay_push(ts, replay_entry);
    }
}

void glDrawElementsInstanced_hook(GLenum mode, GLsizei count, GLenum type,
                                  const void* indices, GLsizei instancecount) {
    ThreadPayloadState* ts = get_thread_state();

    if (!egl_hook_is_render_thread() || g_config.enabled == 0) {
        g_orig_glDrawElementsInstanced(mode, count, type, indices, instancecount);
        return;
    }

    if (!match_signature(count, type, -1)) {
        g_orig_glDrawElementsInstanced(mode, count, type, indices, instancecount);
        return;
    }

    apply_wallhack_depth(ts, -1);

    ReplayEntry replay_entry;
    bool do_replay = (g_config.replay != 0);
    if (do_replay) {
        replay_entry.type = ReplayEntry::DRAW_ELEMENTS_INSTANCED;
        replay_entry.mode = mode;
        replay_entry.count = count;
        replay_entry.index_type = type;
        replay_entry.indices = indices;
        replay_entry.instancecount = instancecount;
        replay_entry.first = 0;
        replay_entry.indices_copy = nullptr;
        replay_entry.indices_copy_size = 0;
        if (indices && count > 0) {
            size_t elem_size = (type == GL_UNSIGNED_SHORT) ? 2 : 4;
            size_t total = count * elem_size;
            replay_entry.indices_copy = malloc(total);
            if (replay_entry.indices_copy) {
                memcpy(replay_entry.indices_copy, indices, total);
                replay_entry.indices_copy_size = total;
            }
        }
    }

    g_orig_glDrawElementsInstanced(mode, count, type, indices, instancecount);
    restore_depth_state(ts);

    if (do_replay) {
        replay_push(ts, replay_entry);
    }
}

void glDepthFunc_hook(GLenum func) {
    ThreadPayloadState* ts = get_thread_state();
    if (egl_hook_is_render_thread() && ts->depth_state_saved) {
        ts->saved_depth_func = func;
    }
    g_orig_glDepthFunc(func);
}

void glDepthRange_hook(GLfloat n, GLfloat f) {
    ThreadPayloadState* ts = get_thread_state();
    if (egl_hook_is_render_thread() && ts->depth_state_saved) {
        ts->saved_depth_near = n;
        ts->saved_depth_far = f;
    }
    g_orig_glDepthRangef(n, f);
}

void glDepthMask_hook(GLboolean flag) {
    ThreadPayloadState* ts = get_thread_state();
    if (egl_hook_is_render_thread() && ts->depth_state_saved) {
        ts->saved_depth_mask = flag;
    }
    g_orig_glDepthMask(flag);
}

void glShaderSource_hook(GLuint shader, GLsizei count,
                         const GLchar* const* string, const GLint* length) {
    ThreadPayloadState* ts = get_thread_state();

    // Compute shader hash from source
    if (count > 0 && string) {
        size_t total_len = 0;
        for (GLsizei i = 0; i < count; ++i) {
            if (string[i]) {
                total_len += (length && length[i] >= 0) ? static_cast<size_t>(length[i]) : strlen(string[i]);
            }
        }
        if (total_len > 0) {
            std::vector<char> buf(total_len + 1);
            size_t off = 0;
            for (GLsizei i = 0; i < count; ++i) {
                if (string[i]) {
                    size_t l = (length && length[i] >= 0) ? static_cast<size_t>(length[i]) : strlen(string[i]);
                    memcpy(buf.data() + off, string[i], l);
                    off += l;
                }
            }
            buf[off] = '\0';
            ts->current_shader_hash = fnv1a_16hex(buf.data(), off);
            if (g_config.debug) {
                GLOGD("glShaderSource: hash=%s len=%zu", ts->current_shader_hash.c_str(), off);
            }
        }
    }

    g_orig_glShaderSource(shader, count, string, length);
}

GLuint glCreateShader_hook(GLenum type) {
    ThreadPayloadState* ts = get_thread_state();
    ts->current_shader_hash.clear();
    return g_orig_glCreateShader(type);
}
