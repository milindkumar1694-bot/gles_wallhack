#pragma once

#include <cstddef>
#include <GLES2/gl2.h>
#include <GLES3/gl3.h>

// Configuration from config.txt
struct PayloadConfig {
    int enabled = 1;       // master switch
    int mode = 0;          // 0=range, 1=always
    int replay = 0;        // replay at eglSwapBuffers
    int learn = 0;         // learn mode (emit CSV)
    int debug = 0;         // verbose logging
};

// Per-thread replay entry
struct ReplayEntry {
    enum Type { DRAW_ELEMENTS, DRAW_ARRAYS, DRAW_ELEMENTS_INSTANCED } type;
    GLenum mode;
    GLsizei count;
    GLenum index_type;
    const void* indices;
    GLsizei instancecount;
    // For non-indexed: first vertex
    GLint first;
    // Copied index buffer (for replay)
    void* indices_copy = nullptr;
    size_t indices_copy_size = 0;
};

// Initialize payload subsystem. Parses config.txt, loads signatures.txt.
void payload_init(const char* moddir);

// Shutdown payload.
void payload_shutdown();

// Called by resolver hook install to install per-thread draw hooks.
void payload_install_per_thread_hooks();

// Interposed GL functions (called from resolver_hook trampolines)
extern "C" {
void  glDrawElements_hook(GLenum mode, GLsizei count, GLenum type,
                          const void* indices);
void  glDrawArrays_hook(GLenum mode, GLint first, GLsizei count);
void  glDrawElementsInstanced_hook(GLenum mode, GLsizei count, GLenum type,
                                   const void* indices, GLsizei instancecount);
void  glDepthFunc_hook(GLenum func);
void  glDepthRange_hook(GLfloat n, GLfloat f);
void  glDepthMask_hook(GLboolean flag);
void  glShaderSource_hook(GLuint shader, GLsizei count,
                          const GLchar* const* string,
                          const GLint* length);
GLuint glCreateShader_hook(GLenum type);
}

// Called from eglSwapBuffers hook to drain replay buffer.
void payload_drain_replay_buffer();

// Get current config (read-only).
const PayloadConfig& payload_get_config();

// Get current shader hash being tracked (from glShaderSource).
const char* payload_get_current_shader_hash();

// For learn mode: record a draw signature.
void payload_record_draw_signature(GLenum mode, GLsizei count, GLenum type,
                                   GLint stride);
