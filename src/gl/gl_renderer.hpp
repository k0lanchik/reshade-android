#pragma once

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include <cstdint>
#include <memory>

namespace ra::gl {

// OpenGL ES backend. All entry points below are invoked from the ShadowHook
// interceptors in gl_hooks.cpp and are safe to call even before the GL/EGL API
// has been fully resolved.
class GlRenderer {
public:
    static GlRenderer &get();

    // EGL lifecycle.
    void on_make_current(EGLDisplay dpy, EGLSurface draw, EGLSurface read, EGLContext ctx, bool success);
    void on_destroy_context(EGLDisplay dpy, EGLContext ctx);
    // Processes an eglSwapBuffers call: runs effects and the overlay into the real
    // default framebuffer. Returns true when the swap was handled by ReShade.
    bool on_swap_buffers(EGLDisplay dpy, EGLSurface surface);

    // GL call interception (only called while the current thread is not inside internal rendering).
    GLuint intercept_bind_framebuffer(GLenum target, GLuint fb);
    void intercept_get_integerv(GLenum pname, GLint *params);
    void intercept_viewport(GLint x, GLint y, GLsizei w, GLsizei h);
    // Called before the application's glClear / draw call is forwarded. Installs the
    // capture framebuffer when the application is relying on the implicit default FBO.
    void prepare_app_gl_call();
    void intercept_clear(GLbitfield mask);
    void intercept_clear_buffer(GLenum buffer);
    void intercept_blit_framebuffer(GLbitfield mask);
    void intercept_draw();

    // Used by gl_hooks to refresh the cached function pointers once a pending hook resolves.
    void refresh_api();

    bool has_active_context() const;

    // Internal guard used by hooks and by the renderer itself.
    static bool internal_guard_active();
    static void push_internal_guard();
    static void pop_internal_guard();

    GlRenderer();
    ~GlRenderer();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class ScopedInternalGuard {
public:
    ScopedInternalGuard() { GlRenderer::push_internal_guard(); }
    ~ScopedInternalGuard() { GlRenderer::pop_internal_guard(); }
    ScopedInternalGuard(const ScopedInternalGuard &) = delete;
    ScopedInternalGuard &operator=(const ScopedInternalGuard &) = delete;
};

} // namespace ra::gl
