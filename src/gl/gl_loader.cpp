#include "gl/gl_loader.hpp"

#include <dlfcn.h>

#include <mutex>

#include "core/log.hpp"

namespace ra::gl {

GlApi g_gl;

namespace {

std::once_flag g_load_once;
void *g_egl_handle = nullptr;
void *g_gles3_handle = nullptr;
void *g_gles2_handle = nullptr;

void *open_library(const char *name) {
    void *handle = dlopen(name, RTLD_LAZY | RTLD_NOLOAD);
    if (!handle) handle = dlopen(name, RTLD_LAZY | RTLD_LOCAL);
    return handle;
}

void *sym_from(void *handle, const char *name) {
    if (!handle) return nullptr;
    return dlsym(handle, name);
}

} // namespace

void *get_proc_address(const char *name) {
    if (!name) return nullptr;
    if (g_gl.eglGetProcAddress) {
        void *p = g_gl.eglGetProcAddress(name);
        if (p) return p;
    }
    if (void *p = sym_from(g_gles3_handle, name)) return p;
    if (void *p = sym_from(g_gles2_handle, name)) return p;
    if (void *p = sym_from(g_egl_handle, name)) return p;
    return dlsym(RTLD_DEFAULT, name);
}

bool load_gl_api() {
    static bool result = false;
    std::call_once(g_load_once, []() {
        g_egl_handle = open_library("libEGL.so");
        g_gles3_handle = open_library("libGLESv3.so");
        g_gles2_handle = open_library("libGLESv2.so");

        g_gl.eglGetProcAddress = reinterpret_cast<PFN_eglGetProcAddress>(
            sym_from(g_egl_handle, "eglGetProcAddress"));
        if (!g_gl.eglGetProcAddress) {
            g_gl.eglGetProcAddress = reinterpret_cast<PFN_eglGetProcAddress>(
                dlsym(RTLD_DEFAULT, "eglGetProcAddress"));
        }

        auto load_egl = [](const char *name) -> void * {
            void *p = sym_from(g_egl_handle, name);
            if (!p) p = dlsym(RTLD_DEFAULT, name);
            return p;
        };

        g_gl.eglGetCurrentContext = reinterpret_cast<PFN_eglGetCurrentContext>(load_egl("eglGetCurrentContext"));
        g_gl.eglGetCurrentDisplay = reinterpret_cast<PFN_eglGetCurrentDisplay>(load_egl("eglGetCurrentDisplay"));
        g_gl.eglGetCurrentSurface = reinterpret_cast<PFN_eglGetCurrentSurface>(load_egl("eglGetCurrentSurface"));
        g_gl.eglQuerySurface = reinterpret_cast<PFN_eglQuerySurface>(load_egl("eglQuerySurface"));
        g_gl.eglGetError = reinterpret_cast<PFN_eglGetError>(load_egl("eglGetError"));
        g_gl.eglSwapInterval = reinterpret_cast<PFN_eglSwapInterval>(load_egl("eglSwapInterval"));
        g_gl.eglMakeCurrent = reinterpret_cast<PFN_eglMakeCurrent>(load_egl("eglMakeCurrent"));
        g_gl.eglSwapBuffers = reinterpret_cast<PFN_eglSwapBuffers>(load_egl("eglSwapBuffers"));
        g_gl.eglSwapBuffersWithDamageKHR = reinterpret_cast<PFNEGLSWAPBUFFERSWITHDAMAGEKHRPROC>(
            load_egl("eglSwapBuffersWithDamageKHR"));
        g_gl.eglSwapBuffersWithDamageEXT = reinterpret_cast<PFNEGLSWAPBUFFERSWITHDAMAGEEXTPROC>(
            load_egl("eglSwapBuffersWithDamageEXT"));
        g_gl.eglDestroyContext = reinterpret_cast<PFN_eglDestroyContext>(load_egl("eglDestroyContext"));

        int missing = 0;
#define LOAD_GL(field, name)                                                                        \
    do {                                                                                            \
        g_gl.field = reinterpret_cast<decltype(g_gl.field)>(get_proc_address(name));                \
        if (!g_gl.field) {                                                                          \
            ++missing;                                                                              \
            RA_LOGW("missing GL entry point: %s", name);                                            \
        }                                                                                           \
    } while (0)

        LOAD_GL(GetString, "glGetString");
        LOAD_GL(GetIntegerv, "glGetIntegerv");
        LOAD_GL(GetIntegeri_v, "glGetIntegeri_v");
        LOAD_GL(GetFloatv, "glGetFloatv");
        LOAD_GL(GetBooleanv, "glGetBooleanv");
        LOAD_GL(GetError, "glGetError");
        LOAD_GL(IsEnabled, "glIsEnabled");
        LOAD_GL(Enable, "glEnable");
        LOAD_GL(Disable, "glDisable");
        LOAD_GL(Viewport, "glViewport");
        LOAD_GL(Scissor, "glScissor");
        LOAD_GL(ColorMask, "glColorMask");
        g_gl.ColorMaski = reinterpret_cast<PFNGLCOLORMASKIPROC>(get_proc_address("glColorMaski"));
        LOAD_GL(DepthMask, "glDepthMask");
        LOAD_GL(StencilMask, "glStencilMask");
        LOAD_GL(StencilMaskSeparate, "glStencilMaskSeparate");
        LOAD_GL(ClearColor, "glClearColor");
        LOAD_GL(ClearDepthf, "glClearDepthf");
        LOAD_GL(ClearStencil, "glClearStencil");
        LOAD_GL(Clear, "glClear");
        LOAD_GL(BlendFuncSeparate, "glBlendFuncSeparate");
        LOAD_GL(BlendEquationSeparate, "glBlendEquationSeparate");
        LOAD_GL(BlendColor, "glBlendColor");
        LOAD_GL(DepthFunc, "glDepthFunc");
        LOAD_GL(DepthRangef, "glDepthRangef");
        LOAD_GL(CullFace, "glCullFace");
        LOAD_GL(FrontFace, "glFrontFace");
        LOAD_GL(PolygonOffset, "glPolygonOffset");
        LOAD_GL(StencilFuncSeparate, "glStencilFuncSeparate");
        LOAD_GL(StencilOpSeparate, "glStencilOpSeparate");

        LOAD_GL(ActiveTexture, "glActiveTexture");
        LOAD_GL(BindTexture, "glBindTexture");
        LOAD_GL(GenTextures, "glGenTextures");
        LOAD_GL(DeleteTextures, "glDeleteTextures");
        LOAD_GL(TexImage2D, "glTexImage2D");
        LOAD_GL(TexSubImage2D, "glTexSubImage2D");
        LOAD_GL(TexParameteri, "glTexParameteri");
        LOAD_GL(TexParameterf, "glTexParameterf");
        LOAD_GL(TexParameterfv, "glTexParameterfv");
        LOAD_GL(GenerateMipmap, "glGenerateMipmap");
        LOAD_GL(PixelStorei, "glPixelStorei");
        LOAD_GL(BindSampler, "glBindSampler");
        LOAD_GL(GenSamplers, "glGenSamplers");
        LOAD_GL(DeleteSamplers, "glDeleteSamplers");
        LOAD_GL(SamplerParameteri, "glSamplerParameteri");
        LOAD_GL(SamplerParameterf, "glSamplerParameterf");

        LOAD_GL(CreateShader, "glCreateShader");
        LOAD_GL(ShaderSource, "glShaderSource");
        LOAD_GL(CompileShader, "glCompileShader");
        LOAD_GL(GetShaderiv, "glGetShaderiv");
        LOAD_GL(GetShaderInfoLog, "glGetShaderInfoLog");
        LOAD_GL(DeleteShader, "glDeleteShader");
        LOAD_GL(CreateProgram, "glCreateProgram");
        LOAD_GL(AttachShader, "glAttachShader");
        LOAD_GL(DetachShader, "glDetachShader");
        LOAD_GL(LinkProgram, "glLinkProgram");
        LOAD_GL(GetProgramiv, "glGetProgramiv");
        LOAD_GL(GetProgramInfoLog, "glGetProgramInfoLog");
        LOAD_GL(UseProgram, "glUseProgram");
        LOAD_GL(DeleteProgram, "glDeleteProgram");
        LOAD_GL(GetUniformLocation, "glGetUniformLocation");
        LOAD_GL(Uniform1i, "glUniform1i");
        LOAD_GL(Uniform1f, "glUniform1f");
        LOAD_GL(Uniform2f, "glUniform2f");
        LOAD_GL(Uniform3f, "glUniform3f");
        LOAD_GL(Uniform4f, "glUniform4f");
        LOAD_GL(Uniform1fv, "glUniform1fv");
        LOAD_GL(UniformMatrix4fv, "glUniformMatrix4fv");
        LOAD_GL(GetUniformBlockIndex, "glGetUniformBlockIndex");
        LOAD_GL(GetActiveUniformBlockiv, "glGetActiveUniformBlockiv");
        LOAD_GL(GetActiveUniformBlockName, "glGetActiveUniformBlockName");
        LOAD_GL(UniformBlockBinding, "glUniformBlockBinding");

        LOAD_GL(GenFramebuffers, "glGenFramebuffers");
        LOAD_GL(DeleteFramebuffers, "glDeleteFramebuffers");
        LOAD_GL(BindFramebuffer, "glBindFramebuffer");
        LOAD_GL(FramebufferTexture2D, "glFramebufferTexture2D");
        LOAD_GL(FramebufferRenderbuffer, "glFramebufferRenderbuffer");
        LOAD_GL(CheckFramebufferStatus, "glCheckFramebufferStatus");
        LOAD_GL(DrawBuffers, "glDrawBuffers");
        LOAD_GL(ReadBuffer, "glReadBuffer");
        LOAD_GL(BlitFramebuffer, "glBlitFramebuffer");
        LOAD_GL(GenRenderbuffers, "glGenRenderbuffers");
        LOAD_GL(DeleteRenderbuffers, "glDeleteRenderbuffers");
        LOAD_GL(BindRenderbuffer, "glBindRenderbuffer");
        LOAD_GL(RenderbufferStorage, "glRenderbufferStorage");

        LOAD_GL(GenBuffers, "glGenBuffers");
        LOAD_GL(DeleteBuffers, "glDeleteBuffers");
        LOAD_GL(BindBuffer, "glBindBuffer");
        LOAD_GL(BufferData, "glBufferData");
        LOAD_GL(BufferSubData, "glBufferSubData");
        LOAD_GL(BindBufferBase, "glBindBufferBase");
        LOAD_GL(BindBufferRange, "glBindBufferRange");
        LOAD_GL(GenVertexArrays, "glGenVertexArrays");
        LOAD_GL(DeleteVertexArrays, "glDeleteVertexArrays");
        LOAD_GL(BindVertexArray, "glBindVertexArray");
        LOAD_GL(DrawArrays, "glDrawArrays");
        LOAD_GL(DrawElements, "glDrawElements");
        LOAD_GL(EnableVertexAttribArray, "glEnableVertexAttribArray");
        LOAD_GL(DisableVertexAttribArray, "glDisableVertexAttribArray");
        LOAD_GL(VertexAttribPointer, "glVertexAttribPointer");
#undef LOAD_GL

        result = g_gl.eglGetProcAddress != nullptr && g_gl.GetIntegerv != nullptr &&
                 g_gl.CreateShader != nullptr && g_gl.GenFramebuffers != nullptr;
        RA_LOGI("GL API loaded: egl=%p gles3=%p gles2=%p missing=%d", g_egl_handle, g_gles3_handle,
                g_gles2_handle, missing);
    });
    return result;
}

} // namespace ra::gl
