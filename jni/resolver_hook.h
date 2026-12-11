#pragma once

#include <dlfcn.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>

// Function pointer types.
typedef void* (*dlsym_fn)(void* handle, const char* symbol);
typedef void* (*eglGetProcAddress_fn)(const char* procname);

// Target GL symbols we interpose. Resolver hook returns our own pointer only
// when the requested symbol is one of these AND the handle resolves to
// libGLESv2.so or libGLES_mali.so.
extern "C" {

// Our interposed GL entry points (implemented in payload.cpp / egl_hook.cpp).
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

} // extern "C"

// Install the inline hooks on dlsym and eglGetProcAddress. Must be called
// once, early (postAppSpecially precedes Unity GL init). Safe to call
// multiple times (double-install guarded).
void resolver_hook_install();

// Remove the hooks and restore original dlsym/eglGetProcAddress.
void resolver_hook_remove();

// Return the original dlsym (for internal use by the hook trampoline).
dlsym_fn resolver_hook_orig_dlsym();

// Return the original eglGetProcAddress.
eglGetProcAddress_fn resolver_hook_orig_eglGetProcAddress();
