#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include <GLES2/gl2.h>
#include <GLES3/gl3.h>

#include "sig.h"

struct PayloadConfig {
    int enabled = 1;       // master switch
    int mode = 0;          // 0=range, 1=always
    int replay = 0;        // replay at eglSwapBuffers
    int learn = 0;         // learn mode (emit CSV)
    int debug = 0;         // verbose logging
};

struct ReplayEntry {
    enum Type { DRAW_ELEMENTS, DRAW_ARRAYS, DRAW_ELEMENTS_INSTANCED } type;
    GLenum mode;
    GLsizei count;
    GLenum index_type;
    const void* indices;
    GLsizei instancecount;
    GLint first;
    GLuint ebo = 0;        // bound GL_ELEMENT_ARRAY_BUFFER at submit time
    int depth_mode = -1;
    void* indices_copy = nullptr;
    size_t indices_copy_size = 0;
};

// Config / initialization helpers
PayloadConfig payload_parse_config_str(const std::string& content);
PayloadConfig payload_load_config_file(const char* path);
void payload_init_with(const PayloadConfig& cfg,
                       std::vector<SigEntry> sigs,
                       const std::string& moddir,
                       const std::string& app_data_dir);
void payload_init(const char* moddir);
void payload_shutdown();

// Original GL entry-point registration & lazy resolution
void payload_register_orig(const char* name, void* fn);
void payload_ensure_gl_originals();

// Interposed GL functions
extern "C" {
void   glDrawElements_hook(GLenum mode, GLsizei count, GLenum type, const void* indices);
void   glDrawArrays_hook(GLenum mode, GLint first, GLsizei count);
void   glDrawElementsInstanced_hook(GLenum mode, GLsizei count, GLenum type,
                                    const void* indices, GLsizei instancecount);
void   glDepthFunc_hook(GLenum func);
void   glDepthRangef_hook(GLfloat n, GLfloat f);
void   glDepthMask_hook(GLboolean flag);
void   glShaderSource_hook(GLuint shader, GLsizei count,
                           const GLchar* const* string, const GLint* length);
GLuint glCreateShader_hook(GLenum type);
void   glAttachShader_hook(GLuint program, GLuint shader);
void   glLinkProgram_hook(GLuint program);
void   glUseProgram_hook(GLuint program);
void   glDeleteShader_hook(GLuint shader);
void   glDeleteProgram_hook(GLuint program);
void   glBindBuffer_hook(GLenum target, GLuint buffer);
void   glVertexAttribPointer_hook(GLuint index, GLint size, GLenum type,
                                  GLboolean normalized, GLsizei stride,
                                  const void* pointer);
void   glBindVertexBuffer_hook(GLuint bindingindex, GLuint buffer,
                               GLintptr offset, GLsizei stride);
}

void payload_drain_replay_buffer();
const PayloadConfig& payload_get_config();
