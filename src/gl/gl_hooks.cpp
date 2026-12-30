#include "gl/gl_hooks.hpp"

#include <dlfcn.h>
#include <shadowhook.h>

#include <cstring>
#include <mutex>
#include <unordered_set>
#include <vector>

#include "core/log.hpp"
#include "gl/gl_loader.hpp"
#include "gl/gl_renderer.hpp"

namespace ra::gl {

namespace {

using EglMakeCurrentFn = EGLBoolean (*)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
using EglSwapBuffersFn = EGLBoolean (*)(EGLDisplay, EGLSurface);
using EglSwapBuffersDamageFn = EGLBoolean (*)(EGLDisplay, EGLSurface, EGLint *, EGLint);
using EglDestroyContextFn = EGLBoolean (*)(EGLDisplay, EGLContext);

using BindFramebufferFn = void (*)(GLenum, GLuint);
using GetIntegervFn = void (*)(GLenum, GLint *);
using ViewportFn = void (*)(GLint, GLint, GLsizei, GLsizei);
using ClearFn = void (*)(GLbitfield);
using DrawArraysFn = void (*)(GLenum, GLint, GLsizei);
using DrawElementsFn = void (*)(GLenum, GLsizei, GLenum, const void *);
using DrawArraysInstancedFn = void (*)(GLenum, GLint, GLsizei, GLsizei);
using DrawElementsInstancedFn = void (*)(GLenum, GLsizei, GLenum, const void *, GLsizei);
using BlitFramebufferFn = void (*)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
using ClearBufferfvFn = void (*)(GLenum, GLint, const GLfloat *);
using ClearBufferivFn = void (*)(GLenum, GLint, const GLint *);
using ClearBufferuivFn = void (*)(GLenum, GLint, const GLuint *);
using ClearBufferfiFn = void (*)(GLenum, GLint, GLfloat, GLint);
using DrawRangeElementsFn = void (*)(GLenum, GLuint, GLuint, GLsizei, GLenum, const void *);
using DrawElementsBaseVertexFn = void (*)(GLenum, GLsizei, GLenum, const void *, GLint);
using DrawRangeElementsBaseVertexFn = void (*)(GLenum, GLuint, GLuint, GLsizei, GLenum, const void *, GLint);
using DrawArraysIndirectFn = void (*)(GLenum, const void *);
using DrawElementsIndirectFn = void (*)(GLenum, GLenum, const void *);

// Original trampolines filled in by ShadowHook before the target is patched.
void *g_orig_eglMakeCurrent = nullptr;
void *g_orig_eglSwapBuffers = nullptr;
void *g_orig_eglSwapBuffersDamageKHR = nullptr;
void *g_orig_eglSwapBuffersDamageEXT = nullptr;
void *g_orig_eglDestroyContext = nullptr;

void *g_orig_glBindFramebuffer = nullptr;
void *g_orig_glGetIntegerv = nullptr;
void *g_orig_glViewport = nullptr;
void *g_orig_glClear = nullptr;
void *g_orig_glDrawArrays = nullptr;
void *g_orig_glDrawElements = nullptr;
void *g_orig_glDrawArraysInstanced = nullptr;
void *g_orig_glDrawElementsInstanced = nullptr;
void *g_orig_glBlitFramebuffer = nullptr;
void *g_orig_glClearBufferfv = nullptr;
void *g_orig_glClearBufferiv = nullptr;
void *g_orig_glClearBufferuiv = nullptr;
void *g_orig_glClearBufferfi = nullptr;
void *g_orig_glDrawRangeElements = nullptr;
void *g_orig_glDrawElementsBaseVertex = nullptr;
void *g_orig_glDrawRangeElementsBaseVertex = nullptr;
void *g_orig_glDrawArraysIndirect = nullptr;
void *g_orig_glDrawElementsIndirect = nullptr;

std::once_flag g_install_once;
bool g_installed = false;

void refresh_fields_locked() {
    // Replace the cached entry points with the original trampolines so that calls
    // originating inside the renderer/ImGui never re-enter our wrappers.
    if (g_orig_eglMakeCurrent) g_gl.eglMakeCurrent = reinterpret_cast<PFN_eglMakeCurrent>(g_orig_eglMakeCurrent);
    if (g_orig_eglSwapBuffers) g_gl.eglSwapBuffers = reinterpret_cast<PFN_eglSwapBuffers>(g_orig_eglSwapBuffers);
    if (g_orig_eglSwapBuffersDamageKHR)
        g_gl.eglSwapBuffersWithDamageKHR =
            reinterpret_cast<PFNEGLSWAPBUFFERSWITHDAMAGEKHRPROC>(g_orig_eglSwapBuffersDamageKHR);
    if (g_orig_eglSwapBuffersDamageEXT)
        g_gl.eglSwapBuffersWithDamageEXT =
            reinterpret_cast<PFNEGLSWAPBUFFERSWITHDAMAGEEXTPROC>(g_orig_eglSwapBuffersDamageEXT);
    if (g_orig_eglDestroyContext)
        g_gl.eglDestroyContext = reinterpret_cast<PFN_eglDestroyContext>(g_orig_eglDestroyContext);
    if (g_orig_glBindFramebuffer) g_gl.BindFramebuffer = reinterpret_cast<PFNGLBINDFRAMEBUFFERPROC>(g_orig_glBindFramebuffer);
    if (g_orig_glGetIntegerv) g_gl.GetIntegerv = reinterpret_cast<PFNGLGETINTEGERVPROC>(g_orig_glGetIntegerv);
    if (g_orig_glViewport) g_gl.Viewport = reinterpret_cast<PFNGLVIEWPORTPROC>(g_orig_glViewport);
    if (g_orig_glClear) g_gl.Clear = reinterpret_cast<PFNGLCLEARPROC>(g_orig_glClear);
    if (g_orig_glDrawArrays) g_gl.DrawArrays = reinterpret_cast<PFNGLDRAWARRAYSPROC>(g_orig_glDrawArrays);
    if (g_orig_glDrawElements) g_gl.DrawElements = reinterpret_cast<PFNGLDRAWELEMENTSPROC>(g_orig_glDrawElements);
    if (g_orig_glBlitFramebuffer) g_gl.BlitFramebuffer = reinterpret_cast<PFNGLBLITFRAMEBUFFERPROC>(g_orig_glBlitFramebuffer);
}

EGLBoolean hook_eglMakeCurrent(EGLDisplay dpy, EGLSurface draw, EGLSurface read, EGLContext ctx) {
    SHADOWHOOK_STACK_SCOPE();
    auto orig = reinterpret_cast<EglMakeCurrentFn>(g_orig_eglMakeCurrent);
    if (!orig) return EGL_FALSE;
    bool guarded = GlRenderer::internal_guard_active();
    EGLBoolean ok = orig(dpy, draw, read, ctx);
    if (!guarded && !GlRenderer::internal_guard_active()) {
        refresh_fields_locked();
        GlRenderer::get().on_make_current(dpy, draw, read, ctx, ok != EGL_FALSE);
    }
    return ok;
}

EGLBoolean hook_eglDestroyContext(EGLDisplay dpy, EGLContext ctx) {
    SHADOWHOOK_STACK_SCOPE();
    auto orig = reinterpret_cast<EglDestroyContextFn>(g_orig_eglDestroyContext);
    if (!orig) return EGL_FALSE;
    if (!GlRenderer::internal_guard_active()) {
        refresh_fields_locked();
        // Delete tracked GL objects while the context may still be current.
        GlRenderer::get().on_destroy_context(dpy, ctx);
    }
    EGLBoolean ok = orig(dpy, ctx);
    if (!GlRenderer::internal_guard_active()) {
        // Make sure the thread-local context pointer no longer references the destroyed context.
        GlRenderer::get().on_destroy_context(EGL_NO_DISPLAY, ctx);
    }
    return ok;
}

EGLBoolean hook_eglSwapBuffers(EGLDisplay dpy, EGLSurface surface) {
    SHADOWHOOK_STACK_SCOPE();
    auto orig = reinterpret_cast<EglSwapBuffersFn>(g_orig_eglSwapBuffers);
    if (!orig) return EGL_FALSE;
    if (!GlRenderer::internal_guard_active()) {
        refresh_fields_locked();
        GlRenderer::get().on_swap_buffers(dpy, surface);
    }
    return orig(dpy, surface);
}

EGLBoolean hook_eglSwapBuffersDamageKHR(EGLDisplay dpy, EGLSurface surface, EGLint *rects, EGLint n_rects) {
    SHADOWHOOK_STACK_SCOPE();
    auto orig = reinterpret_cast<EglSwapBuffersDamageFn>(g_orig_eglSwapBuffersDamageKHR);
    if (!orig) return EGL_FALSE;
    if (!GlRenderer::internal_guard_active()) {
        refresh_fields_locked();
        if (GlRenderer::get().on_swap_buffers(dpy, surface)) {
            // ReShade always composites the complete frame, so present the full surface.
            EGLint w = 0, h = 0;
            if (g_gl.eglQuerySurface && g_gl.eglQuerySurface(dpy, surface, EGL_WIDTH, &w) &&
                g_gl.eglQuerySurface(dpy, surface, EGL_HEIGHT, &h) && w > 0 && h > 0) {
                if (rects && n_rects >= 1) {
                    rects[0] = 0;
                    rects[1] = 0;
                    rects[2] = w;
                    rects[3] = h;
                    n_rects = 1;
                } else {
                    static thread_local EGLint full[4];
                    full[0] = 0;
                    full[1] = 0;
                    full[2] = w;
                    full[3] = h;
                    rects = full;
                    n_rects = 1;
                }
            }
        }
    }
    return orig(dpy, surface, rects, n_rects);
}

EGLBoolean hook_eglSwapBuffersDamageEXT(EGLDisplay dpy, EGLSurface surface, EGLint *rects, EGLint n_rects) {
    SHADOWHOOK_STACK_SCOPE();
    auto orig = reinterpret_cast<EglSwapBuffersDamageFn>(g_orig_eglSwapBuffersDamageEXT);
    if (!orig) return EGL_FALSE;
    if (!GlRenderer::internal_guard_active()) {
        refresh_fields_locked();
        GlRenderer::get().on_swap_buffers(dpy, surface);
    }
    return orig(dpy, surface, rects, n_rects);
}

void hook_glBindFramebuffer(GLenum target, GLuint fb) {
    SHADOWHOOK_STACK_SCOPE();
    auto orig = reinterpret_cast<BindFramebufferFn>(g_orig_glBindFramebuffer);
    if (!orig) return;
    if (!GlRenderer::internal_guard_active()) {
        refresh_fields_locked();
        fb = GlRenderer::get().intercept_bind_framebuffer(target, fb);
    }
    orig(target, fb);
}

void hook_glGetIntegerv(GLenum pname, GLint *params) {
    SHADOWHOOK_STACK_SCOPE();
    auto orig = reinterpret_cast<GetIntegervFn>(g_orig_glGetIntegerv);
    if (!orig) return;
    orig(pname, params);
    if (!GlRenderer::internal_guard_active() && params) {
        refresh_fields_locked();
        GlRenderer::get().intercept_get_integerv(pname, params);
    }
}

void hook_glViewport(GLint x, GLint y, GLsizei width, GLsizei height) {
    SHADOWHOOK_STACK_SCOPE();
    auto orig = reinterpret_cast<ViewportFn>(g_orig_glViewport);
    if (!orig) return;
    bool guarded = GlRenderer::internal_guard_active();
    if (!guarded) {
        refresh_fields_locked();
        GlRenderer::get().prepare_app_gl_call();
    }
    orig(x, y, width, height);
    if (!guarded && !GlRenderer::internal_guard_active()) {
        GlRenderer::get().intercept_viewport(x, y, width, height);
    }
}

void hook_glClear(GLbitfield mask) {
    SHADOWHOOK_STACK_SCOPE();
    auto orig = reinterpret_cast<ClearFn>(g_orig_glClear);
    if (!orig) return;
    bool guarded = GlRenderer::internal_guard_active();
    if (!guarded) {
        refresh_fields_locked();
        GlRenderer::get().prepare_app_gl_call();
    }
    orig(mask);
    if (!guarded && !GlRenderer::internal_guard_active()) {
        GlRenderer::get().intercept_clear(mask);
    }
}

void hook_glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    SHADOWHOOK_STACK_SCOPE();
    auto orig = reinterpret_cast<DrawArraysFn>(g_orig_glDrawArrays);
    if (!orig) return;
    bool guarded = GlRenderer::internal_guard_active();
    if (!guarded) {
        refresh_fields_locked();
        GlRenderer::get().prepare_app_gl_call();
    }
    orig(mode, first, count);
    if (!guarded && !GlRenderer::internal_guard_active()) GlRenderer::get().intercept_draw();
}

void hook_glDrawElements(GLenum mode, GLsizei count, GLenum type, const void *indices) {
    SHADOWHOOK_STACK_SCOPE();
    auto orig = reinterpret_cast<DrawElementsFn>(g_orig_glDrawElements);
    if (!orig) return;
    bool guarded = GlRenderer::internal_guard_active();
    if (!guarded) {
        refresh_fields_locked();
        GlRenderer::get().prepare_app_gl_call();
    }
    orig(mode, count, type, indices);
    if (!guarded && !GlRenderer::internal_guard_active()) GlRenderer::get().intercept_draw();
}

void hook_glDrawArraysInstanced(GLenum mode, GLint first, GLsizei count, GLsizei instancecount) {
    SHADOWHOOK_STACK_SCOPE();
    auto orig = reinterpret_cast<DrawArraysInstancedFn>(g_orig_glDrawArraysInstanced);
    if (!orig) return;
    bool guarded = GlRenderer::internal_guard_active();
    if (!guarded) {
        refresh_fields_locked();
        GlRenderer::get().prepare_app_gl_call();
    }
    orig(mode, first, count, instancecount);
    if (!guarded && !GlRenderer::internal_guard_active()) GlRenderer::get().intercept_draw();
}

void hook_glDrawElementsInstanced(GLenum mode, GLsizei count, GLenum type, const void *indices, GLsizei instancecount) {
    SHADOWHOOK_STACK_SCOPE();
    auto orig = reinterpret_cast<DrawElementsInstancedFn>(g_orig_glDrawElementsInstanced);
    if (!orig) return;
    bool guarded = GlRenderer::internal_guard_active();
    if (!guarded) {
        refresh_fields_locked();
        GlRenderer::get().prepare_app_gl_call();
    }
    orig(mode, count, type, indices, instancecount);
    if (!guarded && !GlRenderer::internal_guard_active()) GlRenderer::get().intercept_draw();
}


void hook_glBlitFramebuffer(GLint srcX0, GLint srcY0, GLint srcX1, GLint srcY1, GLint dstX0, GLint dstY0,
                            GLint dstX1, GLint dstY1, GLbitfield mask, GLenum filter) {
    SHADOWHOOK_STACK_SCOPE();
    auto orig = reinterpret_cast<BlitFramebufferFn>(g_orig_glBlitFramebuffer);
    if (!orig) return;
    bool guarded = GlRenderer::internal_guard_active();
    if (!guarded) {
        refresh_fields_locked();
        GlRenderer::get().prepare_app_gl_call();
    }
    orig(srcX0, srcY0, srcX1, srcY1, dstX0, dstY0, dstX1, dstY1, mask, filter);
    if (!guarded && !GlRenderer::internal_guard_active()) {
        GlRenderer::get().intercept_blit_framebuffer(mask);
    }
}

void hook_glClearBufferfv(GLenum buffer, GLint drawbuffer, const GLfloat *value) {
    SHADOWHOOK_STACK_SCOPE();
    auto orig = reinterpret_cast<ClearBufferfvFn>(g_orig_glClearBufferfv);
    if (!orig) return;
    bool guarded = GlRenderer::internal_guard_active();
    if (!guarded) {
        refresh_fields_locked();
        GlRenderer::get().prepare_app_gl_call();
    }
    orig(buffer, drawbuffer, value);
    if (!guarded && !GlRenderer::internal_guard_active()) {
        GlRenderer::get().intercept_clear_buffer(buffer);
    }
}

void hook_glClearBufferiv(GLenum buffer, GLint drawbuffer, const GLint *value) {
    SHADOWHOOK_STACK_SCOPE();
    auto orig = reinterpret_cast<ClearBufferivFn>(g_orig_glClearBufferiv);
    if (!orig) return;
    bool guarded = GlRenderer::internal_guard_active();
    if (!guarded) {
        refresh_fields_locked();
        GlRenderer::get().prepare_app_gl_call();
    }
    orig(buffer, drawbuffer, value);
    if (!guarded && !GlRenderer::internal_guard_active()) {
        GlRenderer::get().intercept_clear_buffer(buffer);
    }
}

void hook_glClearBufferuiv(GLenum buffer, GLint drawbuffer, const GLuint *value) {
    SHADOWHOOK_STACK_SCOPE();
    auto orig = reinterpret_cast<ClearBufferuivFn>(g_orig_glClearBufferuiv);
    if (!orig) return;
    bool guarded = GlRenderer::internal_guard_active();
    if (!guarded) {
        refresh_fields_locked();
        GlRenderer::get().prepare_app_gl_call();
    }
    orig(buffer, drawbuffer, value);
    if (!guarded && !GlRenderer::internal_guard_active()) {
        GlRenderer::get().intercept_clear_buffer(buffer);
    }
}

void hook_glClearBufferfi(GLenum buffer, GLint drawbuffer, GLfloat depth, GLint stencil) {
    SHADOWHOOK_STACK_SCOPE();
    auto orig = reinterpret_cast<ClearBufferfiFn>(g_orig_glClearBufferfi);
    if (!orig) return;
    bool guarded = GlRenderer::internal_guard_active();
    if (!guarded) {
        refresh_fields_locked();
        GlRenderer::get().prepare_app_gl_call();
    }
    orig(buffer, drawbuffer, depth, stencil);
    if (!guarded && !GlRenderer::internal_guard_active()) {
        GlRenderer::get().intercept_clear_buffer(buffer);
    }
}

void hook_glDrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type,
                              const void *indices) {
    SHADOWHOOK_STACK_SCOPE();
    auto orig = reinterpret_cast<DrawRangeElementsFn>(g_orig_glDrawRangeElements);
    if (!orig) return;
    bool guarded = GlRenderer::internal_guard_active();
    if (!guarded) {
        refresh_fields_locked();
        GlRenderer::get().prepare_app_gl_call();
    }
    orig(mode, start, end, count, type, indices);
    if (!guarded && !GlRenderer::internal_guard_active()) GlRenderer::get().intercept_draw();
}

void hook_glDrawElementsBaseVertex(GLenum mode, GLsizei count, GLenum type, const void *indices, GLint basevertex) {
    SHADOWHOOK_STACK_SCOPE();
    auto orig = reinterpret_cast<DrawElementsBaseVertexFn>(g_orig_glDrawElementsBaseVertex);
    if (!orig) return;
    bool guarded = GlRenderer::internal_guard_active();
    if (!guarded) {
        refresh_fields_locked();
        GlRenderer::get().prepare_app_gl_call();
    }
    orig(mode, count, type, indices, basevertex);
    if (!guarded && !GlRenderer::internal_guard_active()) GlRenderer::get().intercept_draw();
}

void hook_glDrawRangeElementsBaseVertex(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type,
                                        const void *indices, GLint basevertex) {
    SHADOWHOOK_STACK_SCOPE();
    auto orig = reinterpret_cast<DrawRangeElementsBaseVertexFn>(g_orig_glDrawRangeElementsBaseVertex);
    if (!orig) return;
    bool guarded = GlRenderer::internal_guard_active();
    if (!guarded) {
        refresh_fields_locked();
        GlRenderer::get().prepare_app_gl_call();
    }
    orig(mode, start, end, count, type, indices, basevertex);
    if (!guarded && !GlRenderer::internal_guard_active()) GlRenderer::get().intercept_draw();
}

void hook_glDrawArraysIndirect(GLenum mode, const void *indirect) {
    SHADOWHOOK_STACK_SCOPE();
    auto orig = reinterpret_cast<DrawArraysIndirectFn>(g_orig_glDrawArraysIndirect);
    if (!orig) return;
    bool guarded = GlRenderer::internal_guard_active();
    if (!guarded) {
        refresh_fields_locked();
        GlRenderer::get().prepare_app_gl_call();
    }
    orig(mode, indirect);
    if (!guarded && !GlRenderer::internal_guard_active()) GlRenderer::get().intercept_draw();
}

void hook_glDrawElementsIndirect(GLenum mode, GLenum type, const void *indirect) {
    SHADOWHOOK_STACK_SCOPE();
    auto orig = reinterpret_cast<DrawElementsIndirectFn>(g_orig_glDrawElementsIndirect);
    if (!orig) return;
    bool guarded = GlRenderer::internal_guard_active();
    if (!guarded) {
        refresh_fields_locked();
        GlRenderer::get().prepare_app_gl_call();
    }
    orig(mode, type, indirect);
    if (!guarded && !GlRenderer::internal_guard_active()) GlRenderer::get().intercept_draw();
}

void *open_lib(const char *name) {
    void *h = dlopen(name, RTLD_LAZY | RTLD_NOLOAD);
    if (!h) h = dlopen(name, RTLD_LAZY | RTLD_LOCAL);
    return h;
}

void *resolve_in(void *handle, const char *name) {
    if (!handle) return nullptr;
    return dlsym(handle, name);
}

struct HookEntry {
    const char *name;
    void *target;
    void *replacement;
    void **orig_slot;
};

bool hook_entry(const HookEntry &e, std::unordered_set<void *> &hooked) {
    if (!e.target) return false;
    if (hooked.count(e.target)) {
        return true; // Same address was already hooked (e.g. libGLESv2/libGLESv3 aliases).
    }
    void *orig = nullptr;
    void *task = shadowhook_hook_func_addr(e.target, e.replacement, &orig);
    if (!task) {
        int err = shadowhook_get_errno();
        RA_LOGW("GL hook: shadowhook_hook_func_addr(%s) failed: errno=%d", e.name, err);
        return false;
    }
    if (!*e.orig_slot) *e.orig_slot = orig;
    hooked.insert(e.target);
    RA_LOGI("GL hook: hooked %s at %p (orig=%p)", e.name, e.target, *e.orig_slot);
    return true;
}

} // namespace

bool gl_hooks_installed() { return g_installed; }

void refresh_gl_api_hooked_fields() { refresh_fields_locked(); }

bool install_gl_hooks() {
    std::call_once(g_install_once, []() {
        if (!load_gl_api()) {
            RA_LOGE("GL hook: failed to load GL/EGL API table");
            return;
        }
        int init_ret = shadowhook_init(SHADOWHOOK_MODE_SHARED, true);
        if (init_ret != SHADOWHOOK_ERRNO_OK) {
            RA_LOGW("GL hook: shadowhook_init returned %d (errno=%d), continuing", init_ret,
                    shadowhook_get_init_errno());
        }

        void *egl = open_lib("libEGL.so");
        void *gles1 = open_lib("libGLESv1_CM.so");
        void *gles2 = open_lib("libGLESv2.so");
        void *gles3 = open_lib("libGLESv3.so");
        if (!egl) RA_LOGW("GL hook: libEGL.so handle unavailable");
        if (!gles1 && !gles2 && !gles3) RA_LOGW("GL hook: libGLES handles unavailable");

        auto target_egl = [&](const char *name, void *fallback) -> void * {
            if (void *p = resolve_in(egl, name)) return p;
            if (egl) return dlsym(RTLD_DEFAULT, name);
            return fallback;
        };

        std::unordered_set<void *> seen_targets;
        std::vector<HookEntry> entries;
        auto add_entry = [&](const char *name, void *target, void *repl, void **orig) {
            if (!target) return;
            if (!seen_targets.insert(target).second) return;
            entries.push_back({name, target, repl, orig});
        };
        auto add_egl = [&](const char *name, void *fallback, void *repl, void **orig) {
            add_entry(name, target_egl(name, fallback), repl, orig);
        };
        auto add_gl = [&](const char *name, void *repl, void **orig) {
            // libandroid_runtime's GLES20/GLES30 JNI bindings resolve functions
            // shared with GLES1 (glClear, glDrawArrays, glViewport, ...) against
            // libGLESv1_CM.so, newer functions against libGLESv2/v3. All three
            // libraries contain identical TLS-dispatch stubs, so hook each
            // distinct address.
            add_entry(name, resolve_in(gles1, name), repl, orig);
            add_entry(name, resolve_in(gles2, name), repl, orig);
            add_entry(name, resolve_in(gles3, name), repl, orig);
        };

        add_egl("eglMakeCurrent", reinterpret_cast<void *>(g_gl.eglMakeCurrent),
                reinterpret_cast<void *>(&hook_eglMakeCurrent), &g_orig_eglMakeCurrent);
        add_egl("eglSwapBuffers", reinterpret_cast<void *>(g_gl.eglSwapBuffers),
                reinterpret_cast<void *>(&hook_eglSwapBuffers), &g_orig_eglSwapBuffers);
        add_egl("eglSwapBuffersWithDamageKHR", reinterpret_cast<void *>(g_gl.eglSwapBuffersWithDamageKHR),
                reinterpret_cast<void *>(&hook_eglSwapBuffersDamageKHR), &g_orig_eglSwapBuffersDamageKHR);
        add_egl("eglSwapBuffersWithDamageEXT", reinterpret_cast<void *>(g_gl.eglSwapBuffersWithDamageEXT),
                reinterpret_cast<void *>(&hook_eglSwapBuffersDamageEXT), &g_orig_eglSwapBuffersDamageEXT);
        add_egl("eglDestroyContext", reinterpret_cast<void *>(g_gl.eglDestroyContext),
                reinterpret_cast<void *>(&hook_eglDestroyContext), &g_orig_eglDestroyContext);
        add_gl("glBindFramebuffer", reinterpret_cast<void *>(&hook_glBindFramebuffer), &g_orig_glBindFramebuffer);
        add_gl("glGetIntegerv", reinterpret_cast<void *>(&hook_glGetIntegerv), &g_orig_glGetIntegerv);
        add_gl("glViewport", reinterpret_cast<void *>(&hook_glViewport), &g_orig_glViewport);
        add_gl("glClear", reinterpret_cast<void *>(&hook_glClear), &g_orig_glClear);
        add_gl("glDrawArrays", reinterpret_cast<void *>(&hook_glDrawArrays), &g_orig_glDrawArrays);
        add_gl("glDrawElements", reinterpret_cast<void *>(&hook_glDrawElements), &g_orig_glDrawElements);
        add_gl("glDrawArraysInstanced", reinterpret_cast<void *>(&hook_glDrawArraysInstanced), &g_orig_glDrawArraysInstanced);
        add_gl("glDrawElementsInstanced", reinterpret_cast<void *>(&hook_glDrawElementsInstanced), &g_orig_glDrawElementsInstanced);
        add_gl("glBlitFramebuffer", reinterpret_cast<void *>(&hook_glBlitFramebuffer), &g_orig_glBlitFramebuffer);
        add_gl("glClearBufferfv", reinterpret_cast<void *>(&hook_glClearBufferfv), &g_orig_glClearBufferfv);
        add_gl("glClearBufferiv", reinterpret_cast<void *>(&hook_glClearBufferiv), &g_orig_glClearBufferiv);
        add_gl("glClearBufferuiv", reinterpret_cast<void *>(&hook_glClearBufferuiv), &g_orig_glClearBufferuiv);
        add_gl("glClearBufferfi", reinterpret_cast<void *>(&hook_glClearBufferfi), &g_orig_glClearBufferfi);
        add_gl("glDrawRangeElements", reinterpret_cast<void *>(&hook_glDrawRangeElements), &g_orig_glDrawRangeElements);
        add_gl("glDrawElementsBaseVertex", reinterpret_cast<void *>(&hook_glDrawElementsBaseVertex), &g_orig_glDrawElementsBaseVertex);
        add_gl("glDrawRangeElementsBaseVertex", reinterpret_cast<void *>(&hook_glDrawRangeElementsBaseVertex), &g_orig_glDrawRangeElementsBaseVertex);
        add_gl("glDrawArraysIndirect", reinterpret_cast<void *>(&hook_glDrawArraysIndirect), &g_orig_glDrawArraysIndirect);
        add_gl("glDrawElementsIndirect", reinterpret_cast<void *>(&hook_glDrawElementsIndirect), &g_orig_glDrawElementsIndirect);

        int ok = 0;
        std::unordered_set<void *> hooked;
        for (const HookEntry &e : entries) {
            if (hook_entry(e, hooked)) ++ok;
        }
        refresh_fields_locked();
        g_installed = ok > 0;
        RA_LOGI("GL hook: installed %d/%zu hooks", ok, entries.size());
    });
    return g_installed;
}

} // namespace ra::gl
