#pragma once

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>

namespace ra::gl {

// Core EGL entry points (Android EGL headers do not provide PFN typedefs for these).
typedef EGLBoolean (*PFN_eglMakeCurrent)(EGLDisplay dpy, EGLSurface draw, EGLSurface read, EGLContext ctx);
typedef EGLBoolean (*PFN_eglSwapBuffers)(EGLDisplay dpy, EGLSurface surface);
typedef EGLBoolean (*PFN_eglDestroyContext)(EGLDisplay dpy, EGLContext ctx);
typedef EGLBoolean (*PFN_eglQuerySurface)(EGLDisplay dpy, EGLSurface surface, EGLint attribute, EGLint *value);
typedef EGLContext (*PFN_eglGetCurrentContext)(void);
typedef EGLDisplay (*PFN_eglGetCurrentDisplay)(void);
typedef EGLSurface (*PFN_eglGetCurrentSurface)(EGLint readdraw);
typedef void *(*PFN_eglGetProcAddress)(const char *procname);
typedef EGLint (*PFN_eglGetError)(void);
typedef EGLBoolean (*PFN_eglSwapInterval)(EGLDisplay dpy, EGLint interval);

// Android's GLES3 headers omit glColorMaski although GLES 3.0 supports indexed
// color write masks (and we resolve the entry point dynamically).
typedef void (GL_APIENTRYP PFNGLCOLORMASKIPROC)(GLuint buf, GLboolean red, GLboolean green, GLboolean blue,
                                                GLboolean alpha);

// All GL/EGL entry points used by the renderer. Functions that are intercepted by
// ShadowHook hold the original trampoline here so internal rendering never recurses.
struct GlApi {
    // EGL
    PFN_eglGetProcAddress eglGetProcAddress = nullptr;
    PFN_eglGetCurrentContext eglGetCurrentContext = nullptr;
    PFN_eglGetCurrentDisplay eglGetCurrentDisplay = nullptr;
    PFN_eglGetCurrentSurface eglGetCurrentSurface = nullptr;
    PFN_eglQuerySurface eglQuerySurface = nullptr;
    PFN_eglGetError eglGetError = nullptr;
    PFN_eglSwapInterval eglSwapInterval = nullptr;
    PFN_eglMakeCurrent eglMakeCurrent = nullptr;
    PFN_eglSwapBuffers eglSwapBuffers = nullptr;
    PFNEGLSWAPBUFFERSWITHDAMAGEKHRPROC eglSwapBuffersWithDamageKHR = nullptr;
    PFNEGLSWAPBUFFERSWITHDAMAGEEXTPROC eglSwapBuffersWithDamageEXT = nullptr;
    PFN_eglDestroyContext eglDestroyContext = nullptr;

    // GL state / queries
    PFNGLGETSTRINGPROC GetString = nullptr;
    PFNGLGETINTEGERVPROC GetIntegerv = nullptr;
    PFNGLGETINTEGERI_VPROC GetIntegeri_v = nullptr;
    PFNGLGETFLOATVPROC GetFloatv = nullptr;
    PFNGLGETBOOLEANVPROC GetBooleanv = nullptr;
    PFNGLGETERRORPROC GetError = nullptr;
    PFNGLISENABLEDPROC IsEnabled = nullptr;
    PFNGLENABLEPROC Enable = nullptr;
    PFNGLDISABLEPROC Disable = nullptr;
    PFNGLVIEWPORTPROC Viewport = nullptr;
    PFNGLSCISSORPROC Scissor = nullptr;
    PFNGLCOLORMASKPROC ColorMask = nullptr;
    PFNGLCOLORMASKIPROC ColorMaski = nullptr;
    PFNGLDEPTHMASKPROC DepthMask = nullptr;
    PFNGLSTENCILMASKPROC StencilMask = nullptr;
    PFNGLSTENCILMASKSEPARATEPROC StencilMaskSeparate = nullptr;
    PFNGLCLEARCOLORPROC ClearColor = nullptr;
    PFNGLCLEARDEPTHFPROC ClearDepthf = nullptr;
    PFNGLCLEARSTENCILPROC ClearStencil = nullptr;
    PFNGLCLEARPROC Clear = nullptr;
    PFNGLBLENDFUNCSEPARATEPROC BlendFuncSeparate = nullptr;
    PFNGLBLENDEQUATIONSEPARATEPROC BlendEquationSeparate = nullptr;
    PFNGLBLENDCOLORPROC BlendColor = nullptr;
    PFNGLDEPTHFUNCPROC DepthFunc = nullptr;
    PFNGLDEPTHRANGEFPROC DepthRangef = nullptr;
    PFNGLCULLFACEPROC CullFace = nullptr;
    PFNGLFRONTFACEPROC FrontFace = nullptr;
    PFNGLPOLYGONOFFSETPROC PolygonOffset = nullptr;
    PFNGLSTENCILFUNCSEPARATEPROC StencilFuncSeparate = nullptr;
    PFNGLSTENCILOPSEPARATEPROC StencilOpSeparate = nullptr;

    // Textures / samplers
    PFNGLACTIVETEXTUREPROC ActiveTexture = nullptr;
    PFNGLBINDTEXTUREPROC BindTexture = nullptr;
    PFNGLGENTEXTURESPROC GenTextures = nullptr;
    PFNGLDELETETEXTURESPROC DeleteTextures = nullptr;
    PFNGLTEXIMAGE2DPROC TexImage2D = nullptr;
    PFNGLTEXSUBIMAGE2DPROC TexSubImage2D = nullptr;
    PFNGLTEXPARAMETERIPROC TexParameteri = nullptr;
    PFNGLTEXPARAMETERFPROC TexParameterf = nullptr;
    PFNGLTEXPARAMETERFVPROC TexParameterfv = nullptr;
    PFNGLGENERATEMIPMAPPROC GenerateMipmap = nullptr;
    PFNGLPIXELSTOREIPROC PixelStorei = nullptr;
    PFNGLBINDSAMPLERPROC BindSampler = nullptr;
    PFNGLGENSAMPLERSPROC GenSamplers = nullptr;
    PFNGLDELETESAMPLERSPROC DeleteSamplers = nullptr;
    PFNGLSAMPLERPARAMETERIPROC SamplerParameteri = nullptr;
    PFNGLSAMPLERPARAMETERFPROC SamplerParameterf = nullptr;

    // Shaders / programs
    PFNGLCREATESHADERPROC CreateShader = nullptr;
    PFNGLSHADERSOURCEPROC ShaderSource = nullptr;
    PFNGLCOMPILESHADERPROC CompileShader = nullptr;
    PFNGLGETSHADERIVPROC GetShaderiv = nullptr;
    PFNGLGETSHADERINFOLOGPROC GetShaderInfoLog = nullptr;
    PFNGLDELETESHADERPROC DeleteShader = nullptr;
    PFNGLCREATEPROGRAMPROC CreateProgram = nullptr;
    PFNGLATTACHSHADERPROC AttachShader = nullptr;
    PFNGLDETACHSHADERPROC DetachShader = nullptr;
    PFNGLLINKPROGRAMPROC LinkProgram = nullptr;
    PFNGLGETPROGRAMIVPROC GetProgramiv = nullptr;
    PFNGLGETPROGRAMINFOLOGPROC GetProgramInfoLog = nullptr;
    PFNGLUSEPROGRAMPROC UseProgram = nullptr;
    PFNGLDELETEPROGRAMPROC DeleteProgram = nullptr;
    PFNGLGETUNIFORMLOCATIONPROC GetUniformLocation = nullptr;
    PFNGLUNIFORM1IPROC Uniform1i = nullptr;
    PFNGLUNIFORM1FPROC Uniform1f = nullptr;
    PFNGLUNIFORM2FPROC Uniform2f = nullptr;
    PFNGLUNIFORM3FPROC Uniform3f = nullptr;
    PFNGLUNIFORM4FPROC Uniform4f = nullptr;
    PFNGLUNIFORM1FVPROC Uniform1fv = nullptr;
    PFNGLUNIFORMMATRIX4FVPROC UniformMatrix4fv = nullptr;
    PFNGLGETUNIFORMBLOCKINDEXPROC GetUniformBlockIndex = nullptr;
    PFNGLGETACTIVEUNIFORMBLOCKIVPROC GetActiveUniformBlockiv = nullptr;
    PFNGLGETACTIVEUNIFORMBLOCKNAMEPROC GetActiveUniformBlockName = nullptr;
    PFNGLUNIFORMBLOCKBINDINGPROC UniformBlockBinding = nullptr;

    // Framebuffers / renderbuffers
    PFNGLGENFRAMEBUFFERSPROC GenFramebuffers = nullptr;
    PFNGLDELETEFRAMEBUFFERSPROC DeleteFramebuffers = nullptr;
    PFNGLBINDFRAMEBUFFERPROC BindFramebuffer = nullptr;
    PFNGLFRAMEBUFFERTEXTURE2DPROC FramebufferTexture2D = nullptr;
    PFNGLFRAMEBUFFERRENDERBUFFERPROC FramebufferRenderbuffer = nullptr;
    PFNGLCHECKFRAMEBUFFERSTATUSPROC CheckFramebufferStatus = nullptr;
    PFNGLDRAWBUFFERSPROC DrawBuffers = nullptr;
    PFNGLREADBUFFERPROC ReadBuffer = nullptr;
    PFNGLBLITFRAMEBUFFERPROC BlitFramebuffer = nullptr;
    PFNGLGENRENDERBUFFERSPROC GenRenderbuffers = nullptr;
    PFNGLDELETERENDERBUFFERSPROC DeleteRenderbuffers = nullptr;
    PFNGLBINDRENDERBUFFERPROC BindRenderbuffer = nullptr;
    PFNGLRENDERBUFFERSTORAGEPROC RenderbufferStorage = nullptr;

    // Buffers / vertex arrays / draws
    PFNGLGENBUFFERSPROC GenBuffers = nullptr;
    PFNGLDELETEBUFFERSPROC DeleteBuffers = nullptr;
    PFNGLBINDBUFFERPROC BindBuffer = nullptr;
    PFNGLBUFFERDATAPROC BufferData = nullptr;
    PFNGLBUFFERSUBDATAPROC BufferSubData = nullptr;
    PFNGLBINDBUFFERBASEPROC BindBufferBase = nullptr;
    PFNGLBINDBUFFERRANGEPROC BindBufferRange = nullptr;
    PFNGLGENVERTEXARRAYSPROC GenVertexArrays = nullptr;
    PFNGLDELETEVERTEXARRAYSPROC DeleteVertexArrays = nullptr;
    PFNGLBINDVERTEXARRAYPROC BindVertexArray = nullptr;
    PFNGLDRAWARRAYSPROC DrawArrays = nullptr;
    PFNGLDRAWELEMENTSPROC DrawElements = nullptr;
    PFNGLENABLEVERTEXATTRIBARRAYPROC EnableVertexAttribArray = nullptr;
    PFNGLDISABLEVERTEXATTRIBARRAYPROC DisableVertexAttribArray = nullptr;
    PFNGLVERTEXATTRIBPOINTERPROC VertexAttribPointer = nullptr;
};

extern GlApi g_gl;

// Resolves all entry points. Safe to call multiple times; only the first call does work.
bool load_gl_api();

// Resolves a single GL/EGL function through eglGetProcAddress and the GL libraries.
void *get_proc_address(const char *name);

} // namespace ra::gl
