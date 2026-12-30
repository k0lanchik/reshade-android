#include "gl/gl_renderer.hpp"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>

#include <imgui.h>
#include <imgui_impl_opengl3.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/engine.hpp"
#include "core/fx_compiler.hpp"
#include "core/image.hpp"
#include "core/log.hpp"
#include "core/ui.hpp"
#include "gl/gl_hooks.hpp"
#include "gl/gl_loader.hpp"

// Some constants are missing from the Android NDK GLES3 headers even though
// the corresponding formats/extensions are supported by GLES 3.x GPUs.
#ifndef GL_R16
#define GL_R16 0x822A
#endif
#ifndef GL_RG16
#define GL_RG16 0x822C
#endif
#ifndef GL_RGBA16
#define GL_RGBA16 0x805B
#endif
#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_TEXTURE_MAX_ANISOTROPY_EXT 0x84FE
#endif
#ifndef GL_UNSIGNED_INT_10F_11F_11F_REV
#define GL_UNSIGNED_INT_10F_11F_11F_REV 0x8C3B
#endif
#ifndef GL_TEXTURE_LOD_BIAS
#define GL_TEXTURE_LOD_BIAS 0x8501
#endif

namespace ra::gl {

namespace {

constexpr int kMaxSavedTextureUnits = 32;

thread_local int tls_internal_guard_depth = 0;

// ---------------------------------------------------------------------------
// Small string helpers
// ---------------------------------------------------------------------------

bool is_ident_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

void replace_identifier(std::string &s, const std::string &word, const std::string &replacement) {
    if (word.empty()) return;
    size_t pos = 0;
    std::string out;
    out.reserve(s.size());
    while (pos < s.size()) {
        size_t hit = s.find(word, pos);
        if (hit == std::string::npos) {
            out.append(s, pos, std::string::npos);
            break;
        }
        bool left_ok = hit == 0 || !is_ident_char(s[hit - 1]);
        size_t end = hit + word.size();
        bool right_ok = end >= s.size() || !is_ident_char(s[end]);
        if (left_ok && right_ok) {
            out.append(s, pos, hit - pos);
            out += replacement;
            pos = end;
        } else {
            out.append(s, pos, hit - pos + 1);
            pos = hit + 1;
        }
    }
    s.swap(out);
}

std::string to_lower(std::string s) {
    for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// ---------------------------------------------------------------------------
// ReShade texture format mapping
// ---------------------------------------------------------------------------

struct FormatInfo {
    GLenum internal = GL_RGBA8;
    GLenum format = GL_RGBA;
    GLenum type = GL_UNSIGNED_BYTE;
    bool depth = false;
    bool integer = false;
};

FormatInfo format_info_for(int fxFormat) {
    switch (fxFormat) {
        case 61: return {GL_R8, GL_RED, GL_UNSIGNED_BYTE, false, false};
        case 54: return {GL_R16F, GL_RED, GL_HALF_FLOAT, false, false};
        case 56: return {GL_R16, GL_RED, GL_UNSIGNED_SHORT, false, false};
        case 41: return {GL_R32F, GL_RED, GL_FLOAT, false, false};
        case 42: return {GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, false, true};
        case 43: return {GL_R32I, GL_RED_INTEGER, GL_INT, false, true};
        case 49: return {GL_RG8, GL_RG, GL_UNSIGNED_BYTE, false, false};
        case 34: return {GL_RG16F, GL_RG, GL_HALF_FLOAT, false, false};
        case 35: return {GL_RG16, GL_RG, GL_UNSIGNED_SHORT, false, false};
        case 16: return {GL_RG32F, GL_RG, GL_FLOAT, false, false};
        case 28: return {GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, false, false};
        case 10: return {GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, false, false};
        case 11: return {GL_RGBA16, GL_RGBA, GL_UNSIGNED_SHORT, false, false};
        case 2: return {GL_RGBA32F, GL_RGBA, GL_FLOAT, false, false};
        case 3: return {GL_RGBA32UI, GL_RGBA_INTEGER, GL_UNSIGNED_INT, false, true};
        case 4: return {GL_RGBA32I, GL_RGBA_INTEGER, GL_INT, false, true};
        case 24: return {GL_RGB10_A2, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, false, false};
        case 26: return {GL_R11F_G11F_B10F, GL_RGB, GL_UNSIGNED_INT_10F_11F_11F_REV, false, false};
        case 0:
        default: return {GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, false, false};
    }
}

// ---------------------------------------------------------------------------
// GPU-side runtime objects (owned by a ContextState)
// ---------------------------------------------------------------------------

enum class TextureSemantic { Owned = 0, Color = 1, Depth = 2 };

struct GpuTexture {
    TextureSemantic semantic = TextureSemantic::Owned;
    bool owned = false;
    bool renderTarget = false;
    bool depth = false;
    bool integer = false;
    GLuint tex = 0;
    int width = 0;
    int height = 0;
    int levels = 1;
    GLenum internal = GL_RGBA8;
    GLenum format = GL_RGBA;
    GLenum type = GL_UNSIGNED_BYTE;
    uint64_t version = 1;
};

struct GpuSampler {
    // 0: non-mipmapped, 1: mipmapped, 2: non-mip nearest, 3: mip nearest
    GLuint ids[4] = {0, 0, 0, 0};
};

struct GpuPass {
    GLuint program = 0;
    GLuint fbo = 0;
    int rtCount = 0;
    int rtIndices[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
    bool valid = false;
};

struct GpuEffect {
    uint64_t hash = 0;
    std::vector<GpuTexture> textures;
    std::vector<GpuSampler> samplers;
    std::vector<GpuPass> passes;
    GLuint ubo = 0;
    uint32_t uboSize = 0;
    uint64_t uboRevision = 0;
    bool valid = false;
    std::string error;
};

struct DecodedTexture {
    GLuint tex = 0;
    int width = 0;
    int height = 0;
    GLenum internal = GL_RGBA16F;
    uint64_t version = 0;
};

struct ContextState {
    EGLDisplay dpy = EGL_NO_DISPLAY;
    EGLContext ctx = EGL_NO_CONTEXT;
    EGLSurface drawSurface = EGL_NO_SURFACE;
    int width = 0;
    int height = 0;

    bool glInitialized = false;
    int glMajor = 3;
    int glMinor = 2;
    bool es30 = false;
    GLint maxTexSize = 4096;
    GLint maxDrawBuffers = 4;
    GLint maxColorAttachments = 4;
    GLint maxCombinedTexUnits = 16;
    GLint maxFragmentTexUnits = 16;

    GLuint captureFbo = 0;
    GLuint captureTex = 0;
    GLuint captureDepthRbo = 0;
    GLuint sceneTex[2] = {0, 0};
    GLuint sceneFbo[2] = {0, 0};
    GLuint sceneDepthTex = 0;
    GLuint blitFbo = 0;
    GLuint stencilRbo = 0;

    GLuint compositeProg = 0;
    GLuint decodeProg = 0;
    GLuint decodeFbo = 0;
    GLuint quadVao = 0;
    GLuint dummyTex = 0;
    GLint compositeFlipLoc = -1;
    GLint compositeTexLoc = -1;
    GLint decodeTexLoc = -1;

    bool captureHasContent = false;
    bool stencilCleared = false;

    // Logical app framebuffer bindings: 0 means "the default framebuffer", which is
    // physically redirected to captureFbo while the app is executing GL calls.
    GLuint appDrawFb = 0;
    GLuint appReadFb = 0;
    bool appBindingKnown = true;

    uint64_t sceneVersion[2] = {0, 0};
    uint64_t sceneDepthVersion = 0;

    uint64_t lastShaderRevision = 0;
    std::unordered_map<uint64_t, std::shared_ptr<GpuEffect>> gpuEffects;
    std::unordered_map<GLuint, DecodedTexture> decodedCache;

    GLint lastViewportX = 0;
    GLint lastViewportY = 0;
    GLsizei lastViewportW = 0;
    GLsizei lastViewportH = 0;

    uint64_t frameCount = 0;
    bool loggedInitError = false;
    bool sizeMismatchLogged = false;
    bool depthBlitFailedLogged = false;

    ~ContextState() = default; // GL objects are deleted explicitly by destroy_context_objects()
};

std::mutex g_contexts_mutex;
std::unordered_map<EGLContext, std::shared_ptr<ContextState>> g_contexts;
thread_local std::shared_ptr<ContextState> tls_current;

bool g_imgui_backend_active = false;
EGLContext g_imgui_ctx = EGL_NO_CONTEXT;

struct GlStateSnapshot;

// Forward declarations for the implementation sections below.
bool ensure_gl_initialized(ContextState &s);
bool ensure_sized_resources(ContextState &s, int newWidth, int newHeight, bool preserveContent);
void destroy_context_objects(ContextState &s);
bool create_gpu_effect(ContextState &s, const CompiledEffect &compiled, std::shared_ptr<GpuEffect> &out);
void destroy_gpu_effect(GpuEffect &gpu);
bool execute_effect(ContextState &s, const EffectSlot &slot, GpuEffect &gpu, int &currentScene);
void take_snapshot(ContextState &s, GlStateSnapshot &snap);
void restore_snapshot(const GlStateSnapshot &snap);
void clear_decoded_cache(ContextState &s);

// ---------------------------------------------------------------------------
// GL state snapshot / restore
// ---------------------------------------------------------------------------

struct GlStateSnapshot {
    struct EnableState {
        GLenum cap;
        bool on;
    };

    GLint drawFb = 0;
    GLint readFb = 0;
    GLint readBuffer = GL_BACK;
    GLint viewport[4] = {0, 0, 0, 0};
    GLint scissorBox[4] = {0, 0, 0, 0};

    GLint program = 0;
    GLint vao = 0;
    GLint arrayBuffer = 0;
    GLint elementBuffer = 0;
    GLint unpackBuffer = 0;
    GLint uniformBuffer = 0;
    GLint uniformBufferIndex0 = 0;
    GLint unpackAlignment = 4;
    GLint unpackRowLength = 0;
    GLint unpackSkipPixels = 0;
    GLint unpackSkipRows = 0;
    GLint activeTexture = GL_TEXTURE0;

    GLint colorMask[4] = {1, 1, 1, 1};
    GLint depthMask = 1;
    GLint stencilWriteFront = 0xFF;
    GLint stencilWriteBack = 0xFF;

    GLfloat colorClear[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    GLfloat depthClear = 1.0f;
    GLint stencilClear = 0;
    GLfloat blendColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    GLfloat depthRange[2] = {0.0f, 1.0f};
    GLfloat polygonOffsetFactor = 0.0f;
    GLfloat polygonOffsetUnits = 0.0f;

    GLint blendSrcRgb = GL_ONE;
    GLint blendDstRgb = GL_ZERO;
    GLint blendSrcAlpha = GL_ONE;
    GLint blendDstAlpha = GL_ZERO;
    GLint blendEqRgb = GL_FUNC_ADD;
    GLint blendEqAlpha = GL_FUNC_ADD;
    GLint depthFunc = GL_LESS;
    GLint cullMode = GL_BACK;
    GLint frontFace = GL_CCW;

    GLint stencilFrontFunc = GL_ALWAYS;
    GLint stencilFrontRef = 0;
    GLint stencilFrontValueMask = 0xFF;
    GLint stencilFrontFail = GL_KEEP;
    GLint stencilFrontPassDepthFail = GL_KEEP;
    GLint stencilFrontPass = GL_KEEP;
    GLint stencilBackFunc = GL_ALWAYS;
    GLint stencilBackRef = 0;
    GLint stencilBackValueMask = 0xFF;
    GLint stencilBackFail = GL_KEEP;
    GLint stencilBackPassDepthFail = GL_KEEP;
    GLint stencilBackPass = GL_KEEP;

    std::vector<EnableState> enables;
    int savedUnits = 0;
    GLint texBinding[kMaxSavedTextureUnits] = {};
    GLint samplerBinding[kMaxSavedTextureUnits] = {};
};

void take_snapshot(ContextState &s, GlStateSnapshot &snap) {
    snap = GlStateSnapshot();
    if (!g_gl.GetIntegerv) return;

    g_gl.GetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &snap.drawFb);
    g_gl.GetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &snap.readFb);
    g_gl.GetIntegerv(GL_READ_BUFFER, &snap.readBuffer);
    g_gl.GetIntegerv(GL_VIEWPORT, snap.viewport);
    g_gl.GetIntegerv(GL_SCISSOR_BOX, snap.scissorBox);
    g_gl.GetIntegerv(GL_CURRENT_PROGRAM, &snap.program);
    g_gl.GetIntegerv(GL_VERTEX_ARRAY_BINDING, &snap.vao);
    g_gl.GetIntegerv(GL_ARRAY_BUFFER_BINDING, &snap.arrayBuffer);
    g_gl.GetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &snap.elementBuffer);
    g_gl.GetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &snap.unpackBuffer);
    g_gl.GetIntegerv(GL_UNIFORM_BUFFER_BINDING, &snap.uniformBuffer);
    if (g_gl.GetIntegeri_v) {
        g_gl.GetIntegeri_v(GL_UNIFORM_BUFFER_BINDING, 0, &snap.uniformBufferIndex0);
    }
    g_gl.GetIntegerv(GL_UNPACK_ALIGNMENT, &snap.unpackAlignment);
    g_gl.GetIntegerv(GL_UNPACK_ROW_LENGTH, &snap.unpackRowLength);
    g_gl.GetIntegerv(GL_UNPACK_SKIP_PIXELS, &snap.unpackSkipPixels);
    g_gl.GetIntegerv(GL_UNPACK_SKIP_ROWS, &snap.unpackSkipRows);
    g_gl.GetIntegerv(GL_ACTIVE_TEXTURE, &snap.activeTexture);

    g_gl.GetIntegerv(GL_COLOR_WRITEMASK, snap.colorMask);
    g_gl.GetIntegerv(GL_DEPTH_WRITEMASK, &snap.depthMask);
    g_gl.GetIntegerv(GL_STENCIL_WRITEMASK, &snap.stencilWriteFront);
    g_gl.GetIntegerv(GL_STENCIL_BACK_WRITEMASK, &snap.stencilWriteBack);

    if (g_gl.GetFloatv) {
        g_gl.GetFloatv(GL_COLOR_CLEAR_VALUE, snap.colorClear);
        g_gl.GetFloatv(GL_DEPTH_CLEAR_VALUE, &snap.depthClear);
        g_gl.GetFloatv(GL_BLEND_COLOR, snap.blendColor);
        g_gl.GetFloatv(GL_DEPTH_RANGE, snap.depthRange);
        g_gl.GetFloatv(GL_POLYGON_OFFSET_FACTOR, &snap.polygonOffsetFactor);
        g_gl.GetFloatv(GL_POLYGON_OFFSET_UNITS, &snap.polygonOffsetUnits);
    }
    g_gl.GetIntegerv(GL_STENCIL_CLEAR_VALUE, &snap.stencilClear);
    g_gl.GetIntegerv(GL_BLEND_SRC_RGB, &snap.blendSrcRgb);
    g_gl.GetIntegerv(GL_BLEND_DST_RGB, &snap.blendDstRgb);
    g_gl.GetIntegerv(GL_BLEND_SRC_ALPHA, &snap.blendSrcAlpha);
    g_gl.GetIntegerv(GL_BLEND_DST_ALPHA, &snap.blendDstAlpha);
    g_gl.GetIntegerv(GL_BLEND_EQUATION_RGB, &snap.blendEqRgb);
    g_gl.GetIntegerv(GL_BLEND_EQUATION_ALPHA, &snap.blendEqAlpha);
    g_gl.GetIntegerv(GL_DEPTH_FUNC, &snap.depthFunc);
    g_gl.GetIntegerv(GL_CULL_FACE_MODE, &snap.cullMode);
    g_gl.GetIntegerv(GL_FRONT_FACE, &snap.frontFace);

    g_gl.GetIntegerv(GL_STENCIL_FUNC, &snap.stencilFrontFunc);
    g_gl.GetIntegerv(GL_STENCIL_REF, &snap.stencilFrontRef);
    g_gl.GetIntegerv(GL_STENCIL_VALUE_MASK, &snap.stencilFrontValueMask);
    g_gl.GetIntegerv(GL_STENCIL_FAIL, &snap.stencilFrontFail);
    g_gl.GetIntegerv(GL_STENCIL_PASS_DEPTH_FAIL, &snap.stencilFrontPassDepthFail);
    g_gl.GetIntegerv(GL_STENCIL_PASS_DEPTH_PASS, &snap.stencilFrontPass);
    g_gl.GetIntegerv(GL_STENCIL_BACK_FUNC, &snap.stencilBackFunc);
    g_gl.GetIntegerv(GL_STENCIL_BACK_REF, &snap.stencilBackRef);
    g_gl.GetIntegerv(GL_STENCIL_BACK_VALUE_MASK, &snap.stencilBackValueMask);
    g_gl.GetIntegerv(GL_STENCIL_BACK_FAIL, &snap.stencilBackFail);
    g_gl.GetIntegerv(GL_STENCIL_BACK_PASS_DEPTH_FAIL, &snap.stencilBackPassDepthFail);
    g_gl.GetIntegerv(GL_STENCIL_BACK_PASS_DEPTH_PASS, &snap.stencilBackPass);

    static const GLenum kCaps[] = {
        GL_BLEND,
        GL_DEPTH_TEST,
        GL_STENCIL_TEST,
        GL_SCISSOR_TEST,
        GL_CULL_FACE,
        GL_DITHER,
        GL_POLYGON_OFFSET_FILL,
        GL_RASTERIZER_DISCARD,
        GL_SAMPLE_ALPHA_TO_COVERAGE,
        GL_SAMPLE_COVERAGE,
        GL_PRIMITIVE_RESTART_FIXED_INDEX,
    };
    snap.enables.reserve(sizeof(kCaps) / sizeof(kCaps[0]));
    if (g_gl.IsEnabled) {
        for (GLenum cap : kCaps) {
            snap.enables.push_back({cap, g_gl.IsEnabled(cap) == GL_TRUE});
        }
    }

    snap.savedUnits = std::max(0, std::min<int>(s.maxCombinedTexUnits, kMaxSavedTextureUnits));
    for (int i = 0; i < snap.savedUnits; ++i) {
        g_gl.ActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(i));
        g_gl.GetIntegerv(GL_TEXTURE_BINDING_2D, &snap.texBinding[i]);
        g_gl.GetIntegerv(GL_SAMPLER_BINDING, &snap.samplerBinding[i]);
    }
    g_gl.ActiveTexture(static_cast<GLenum>(snap.activeTexture));
}

void restore_snapshot(const GlStateSnapshot &snap) {
    if (!g_gl.GetIntegerv) return;

    g_gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(snap.drawFb));
    g_gl.BindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(snap.readFb));
    if (snap.readBuffer > 0) g_gl.ReadBuffer(static_cast<GLenum>(snap.readBuffer));

    g_gl.Viewport(snap.viewport[0], snap.viewport[1], snap.viewport[2], snap.viewport[3]);
    g_gl.Scissor(snap.scissorBox[0], snap.scissorBox[1], snap.scissorBox[2], snap.scissorBox[3]);
    for (const auto &e : snap.enables) {
        if (e.on) g_gl.Enable(e.cap);
        else g_gl.Disable(e.cap);
    }

    g_gl.ColorMask(snap.colorMask[0] != 0, snap.colorMask[1] != 0, snap.colorMask[2] != 0, snap.colorMask[3] != 0);
    g_gl.DepthMask(snap.depthMask != 0);
    g_gl.StencilMaskSeparate(GL_FRONT, static_cast<GLuint>(snap.stencilWriteFront));
    g_gl.StencilMaskSeparate(GL_BACK, static_cast<GLuint>(snap.stencilWriteBack));

    g_gl.ClearColor(snap.colorClear[0], snap.colorClear[1], snap.colorClear[2], snap.colorClear[3]);
    g_gl.ClearDepthf(snap.depthClear);
    g_gl.ClearStencil(snap.stencilClear);

    g_gl.BlendFuncSeparate(static_cast<GLenum>(snap.blendSrcRgb), static_cast<GLenum>(snap.blendDstRgb),
                           static_cast<GLenum>(snap.blendSrcAlpha), static_cast<GLenum>(snap.blendDstAlpha));
    g_gl.BlendEquationSeparate(static_cast<GLenum>(snap.blendEqRgb), static_cast<GLenum>(snap.blendEqAlpha));
    g_gl.BlendColor(snap.blendColor[0], snap.blendColor[1], snap.blendColor[2], snap.blendColor[3]);

    g_gl.DepthFunc(static_cast<GLenum>(snap.depthFunc));
    g_gl.DepthRangef(snap.depthRange[0], snap.depthRange[1]);
    g_gl.CullFace(static_cast<GLenum>(snap.cullMode));
    g_gl.FrontFace(static_cast<GLenum>(snap.frontFace));
    g_gl.PolygonOffset(snap.polygonOffsetFactor, snap.polygonOffsetUnits);

    g_gl.StencilFuncSeparate(GL_FRONT, static_cast<GLenum>(snap.stencilFrontFunc), snap.stencilFrontRef,
                             static_cast<GLuint>(snap.stencilFrontValueMask));
    g_gl.StencilOpSeparate(GL_FRONT, static_cast<GLenum>(snap.stencilFrontFail),
                           static_cast<GLenum>(snap.stencilFrontPassDepthFail),
                           static_cast<GLenum>(snap.stencilFrontPass));
    g_gl.StencilFuncSeparate(GL_BACK, static_cast<GLenum>(snap.stencilBackFunc), snap.stencilBackRef,
                             static_cast<GLuint>(snap.stencilBackValueMask));
    g_gl.StencilOpSeparate(GL_BACK, static_cast<GLenum>(snap.stencilBackFail),
                           static_cast<GLenum>(snap.stencilBackPassDepthFail),
                           static_cast<GLenum>(snap.stencilBackPass));

    g_gl.UseProgram(static_cast<GLuint>(snap.program));
    g_gl.BindVertexArray(static_cast<GLuint>(snap.vao));
    g_gl.BindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(snap.arrayBuffer));
    g_gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(snap.elementBuffer));

    for (int i = 0; i < snap.savedUnits; ++i) {
        g_gl.ActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(i));
        g_gl.BindTexture(GL_TEXTURE_2D, static_cast<GLuint>(snap.texBinding[i]));
        if (g_gl.BindSampler) g_gl.BindSampler(static_cast<GLuint>(i), static_cast<GLuint>(snap.samplerBinding[i]));
    }
    g_gl.ActiveTexture(static_cast<GLenum>(snap.activeTexture));

    if (g_gl.BindBufferBase) {
        g_gl.BindBufferBase(GL_UNIFORM_BUFFER, 0, static_cast<GLuint>(snap.uniformBufferIndex0));
    }
    g_gl.BindBuffer(GL_UNIFORM_BUFFER, static_cast<GLuint>(snap.uniformBuffer));
    g_gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, static_cast<GLuint>(snap.unpackBuffer));
    g_gl.PixelStorei(GL_UNPACK_ALIGNMENT, snap.unpackAlignment);
    g_gl.PixelStorei(GL_UNPACK_ROW_LENGTH, snap.unpackRowLength);
    g_gl.PixelStorei(GL_UNPACK_SKIP_PIXELS, snap.unpackSkipPixels);
    g_gl.PixelStorei(GL_UNPACK_SKIP_ROWS, snap.unpackSkipRows);
}

// Put the GL pipeline into a known state for internal fullscreen rendering. All of
// this state is restored by restore_snapshot() at the end of the swap.
void reset_internal_gl_state(const GlStateSnapshot &snap) {
    g_gl.BindVertexArray(0); // overwritten by callers that bind quadVao
    g_gl.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    g_gl.DepthMask(GL_FALSE);
    g_gl.StencilMask(0xFF);
    g_gl.Disable(GL_SCISSOR_TEST);
    g_gl.Disable(GL_BLEND);
    g_gl.Disable(GL_DEPTH_TEST);
    g_gl.Disable(GL_STENCIL_TEST);
    g_gl.Disable(GL_CULL_FACE);
    g_gl.Disable(GL_DITHER);
    g_gl.Disable(GL_POLYGON_OFFSET_FILL);
    g_gl.Disable(GL_RASTERIZER_DISCARD);
    g_gl.Disable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    g_gl.Disable(GL_SAMPLE_COVERAGE);
    g_gl.Disable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
    g_gl.BlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
    g_gl.BlendFuncSeparate(GL_ONE, GL_ZERO, GL_ONE, GL_ZERO);
    g_gl.BindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    g_gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    g_gl.PixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    g_gl.PixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    g_gl.PixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    (void)snap;
}

// ---------------------------------------------------------------------------
// Shader / program helpers
// ---------------------------------------------------------------------------

std::string get_shader_log(GLuint shader) {
    GLint len = 0;
    g_gl.GetShaderiv(shader, GL_INFO_LOG_LENGTH, &len);
    if (len <= 1) return {};
    std::string log(static_cast<size_t>(len), '\0');
    GLsizei written = 0;
    g_gl.GetShaderInfoLog(shader, len, &written, &log[0]);
    log.resize(static_cast<size_t>(std::max<GLsizei>(0, written)));
    while (!log.empty() && (log.back() == '\n' || log.back() == '\r' || log.back() == '\0')) log.pop_back();
    return log;
}

std::string get_program_log(GLuint program) {
    GLint len = 0;
    g_gl.GetProgramiv(program, GL_INFO_LOG_LENGTH, &len);
    if (len <= 1) return {};
    std::string log(static_cast<size_t>(len), '\0');
    GLsizei written = 0;
    g_gl.GetProgramInfoLog(program, len, &written, &log[0]);
    log.resize(static_cast<size_t>(std::max<GLsizei>(0, written)));
    while (!log.empty() && (log.back() == '\n' || log.back() == '\r' || log.back() == '\0')) log.pop_back();
    return log;
}

bool compile_link_program(const std::string &vsSource, const std::string &fsSource, GLuint &programOut,
                          std::string &errorOut) {
    programOut = 0;
    errorOut.clear();
    GLuint vs = g_gl.CreateShader(GL_VERTEX_SHADER);
    GLuint fs = g_gl.CreateShader(GL_FRAGMENT_SHADER);
    if (!vs || !fs) {
        if (vs) g_gl.DeleteShader(vs);
        if (fs) g_gl.DeleteShader(fs);
        errorOut = "glCreateShader failed";
        return false;
    }
    const char *vsPtr = vsSource.c_str();
    const char *fsPtr = fsSource.c_str();
    g_gl.ShaderSource(vs, 1, &vsPtr, nullptr);
    g_gl.ShaderSource(fs, 1, &fsPtr, nullptr);
    g_gl.CompileShader(vs);
    g_gl.CompileShader(fs);

    GLint status = 0;
    g_gl.GetShaderiv(vs, GL_COMPILE_STATUS, &status);
    if (status != GL_TRUE) {
        errorOut = "vertex shader compile failed: " + get_shader_log(vs);
        g_gl.DeleteShader(vs);
        g_gl.DeleteShader(fs);
        return false;
    }
    g_gl.GetShaderiv(fs, GL_COMPILE_STATUS, &status);
    if (status != GL_TRUE) {
        errorOut = "fragment shader compile failed: " + get_shader_log(fs);
        g_gl.DeleteShader(vs);
        g_gl.DeleteShader(fs);
        return false;
    }

    GLuint prog = g_gl.CreateProgram();
    g_gl.AttachShader(prog, vs);
    g_gl.AttachShader(prog, fs);
    g_gl.LinkProgram(prog);
    g_gl.GetProgramiv(prog, GL_LINK_STATUS, &status);
    g_gl.DetachShader(prog, vs);
    g_gl.DetachShader(prog, fs);
    g_gl.DeleteShader(vs);
    g_gl.DeleteShader(fs);
    if (status != GL_TRUE) {
        errorOut = "program link failed: " + get_program_log(prog);
        g_gl.DeleteProgram(prog);
        return false;
    }
    programOut = prog;
    return true;
}

void delete_texture(GLuint &tex) {
    if (tex) {
        g_gl.DeleteTextures(1, &tex);
        tex = 0;
    }
}

void delete_framebuffer(GLuint &fbo) {
    if (fbo) {
        g_gl.DeleteFramebuffers(1, &fbo);
        fbo = 0;
    }
}

void delete_renderbuffer(GLuint &rbo) {
    if (rbo) {
        g_gl.DeleteRenderbuffers(1, &rbo);
        rbo = 0;
    }
}

GLuint create_renderbuffer(GLenum internalFormat, int width, int height) {
    GLint prev = 0;
    g_gl.GetIntegerv(GL_RENDERBUFFER_BINDING, &prev);
    GLuint rbo = 0;
    g_gl.GenRenderbuffers(1, &rbo);
    g_gl.BindRenderbuffer(GL_RENDERBUFFER, rbo);
    g_gl.RenderbufferStorage(GL_RENDERBUFFER, internalFormat, std::max(1, width), std::max(1, height));
    g_gl.BindRenderbuffer(GL_RENDERBUFFER, static_cast<GLuint>(prev));
    return rbo;
}

bool check_fbo_complete_bound() {
    return g_gl.CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

GLuint create_rgba8_texture(int width, int height, const void *pixels) {
    GLuint tex = 0;
    g_gl.GenTextures(1, &tex);
    g_gl.BindTexture(GL_TEXTURE_2D, tex);
    g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    g_gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    return tex;
}

bool ensure_gl_initialized(ContextState &s) {
    if (s.glInitialized) return true;
    if (!g_gl.GetString || !g_gl.GetIntegerv || !g_gl.CreateShader || !g_gl.GenFramebuffers ||
        !g_gl.BlitFramebuffer) {
        return false;
    }

    const char *versionStr = reinterpret_cast<const char *>(g_gl.GetString(GL_VERSION));
    s.glMajor = 3;
    s.glMinor = 2;
    if (versionStr) {
        const char *es = std::strstr(versionStr, "OpenGL ES ");
        if (es) {
            int major = 0, minor = 0;
            if (std::sscanf(es, "OpenGL ES %d.%d", &major, &minor) == 2) {
                s.glMajor = major;
                s.glMinor = minor;
            }
        }
    }
    s.es30 = (s.glMajor < 3) || (s.glMajor == 3 && s.glMinor < 1);

    GLint val = 0;
    g_gl.GetIntegerv(GL_MAX_TEXTURE_SIZE, &val);
    s.maxTexSize = val > 0 ? val : 4096;
    val = 0;
    g_gl.GetIntegerv(GL_MAX_DRAW_BUFFERS, &val);
    s.maxDrawBuffers = val > 0 ? val : 4;
    val = 0;
    g_gl.GetIntegerv(GL_MAX_COLOR_ATTACHMENTS, &val);
    s.maxColorAttachments = val > 0 ? val : 4;
    val = 0;
    g_gl.GetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &val);
    s.maxCombinedTexUnits = val > 0 ? val : 16;
    val = 0;
    g_gl.GetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &val);
    s.maxFragmentTexUnits = val > 0 ? val : 16;

    g_gl.GenVertexArrays(1, &s.quadVao);

    const uint8_t dummyPixel[4] = {0, 0, 0, 255};
    s.dummyTex = create_rgba8_texture(1, 1, dummyPixel);
    g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    g_gl.BindTexture(GL_TEXTURE_2D, 0);

    static const char *kFullscreenVS = R"(#version 300 es
precision highp float;
out vec2 v_uv;
void main()
{
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    v_uv = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";
    static const char *kCompositeFS = R"(#version 300 es
precision highp float;
uniform sampler2D u_tex;
uniform float u_flip;
in vec2 v_uv;
out vec4 o;
void main()
{
    float y = (u_flip > 0.5) ? (1.0 - v_uv.y) : v_uv.y;
    o = texture(u_tex, vec2(v_uv.x, y));
}
)";
    static const char *kDecodeFS = R"(#version 300 es
precision highp float;
uniform sampler2D u_tex;
in vec2 v_uv;
out vec4 o;
vec3 ra_srgb_to_linear(vec3 c)
{
    c = clamp(c, 0.0, 1.0);
    vec3 lo = c / 12.92;
    vec3 hi = pow((c + 0.055) / 1.055, vec3(2.4));
    return mix(lo, hi, step(vec3(0.04045), c));
}
void main()
{
    vec4 s = texture(u_tex, v_uv);
    o = vec4(ra_srgb_to_linear(s.rgb), s.a);
}
)";

    std::string err;
    if (!compile_link_program(kFullscreenVS, kCompositeFS, s.compositeProg, err)) {
        if (!s.loggedInitError) RA_LOGE("GL renderer: composite program failed: %s", err.c_str());
        s.loggedInitError = true;
        return false;
    }
    if (!compile_link_program(kFullscreenVS, kDecodeFS, s.decodeProg, err)) {
        if (!s.loggedInitError) RA_LOGE("GL renderer: sRGB decode program failed: %s", err.c_str());
        s.loggedInitError = true;
        if (s.quadVao) {
            g_gl.DeleteVertexArrays(1, &s.quadVao);
            s.quadVao = 0;
        }
        return false;
    }
    s.compositeTexLoc = g_gl.GetUniformLocation(s.compositeProg, "u_tex");
    s.compositeFlipLoc = g_gl.GetUniformLocation(s.compositeProg, "u_flip");
    s.decodeTexLoc = g_gl.GetUniformLocation(s.decodeProg, "u_tex");
    g_gl.GenFramebuffers(1, &s.decodeFbo);

    s.glInitialized = true;
    RA_LOGI("GL context ready: %s (ES %d.%d, maxTex=%d, drawBuffers=%d, texUnits=%d)", versionStr ? versionStr : "unknown",
            s.glMajor, s.glMinor, s.maxTexSize, s.maxDrawBuffers, s.maxCombinedTexUnits);
    return true;
}

bool create_renderable_texture(int width, int height, int levels, GLint maxTexSize, const FormatInfo &requested,
                               GpuTexture &out) {
    width = std::max(1, std::min(width, static_cast<int>(maxTexSize)));
    height = std::max(1, std::min(height, static_cast<int>(maxTexSize)));
    int maxLevels = 1;
    while ((1 << maxLevels) <= std::max(width, height) && maxLevels < 16) ++maxLevels;
    levels = std::max(1, std::min(levels, maxLevels));

    std::vector<FormatInfo> candidates;
    auto add_candidate = [&](const FormatInfo &f) {
        for (const auto &c : candidates) {
            if (c.internal == f.internal) return;
        }
        candidates.push_back(f);
    };
    add_candidate(requested);
    add_candidate({GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, false, false});
    add_candidate({GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, false, false});

    for (const FormatInfo &fi : candidates) {
        GLuint tex = 0;
        g_gl.GenTextures(1, &tex);
        g_gl.BindTexture(GL_TEXTURE_2D, tex);
        g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
        g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, levels - 1);
        for (int lvl = 0; lvl < levels; ++lvl) {
            int lw = std::max(1, width >> lvl);
            int lh = std::max(1, height >> lvl);
            g_gl.TexImage2D(GL_TEXTURE_2D, lvl, static_cast<GLint>(fi.internal), lw, lh, 0, fi.format, fi.type,
                            nullptr);
        }

        GLint prevFbo = 0;
        g_gl.GetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
        GLuint fbo = 0;
        g_gl.GenFramebuffers(1, &fbo);
        g_gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
        g_gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
        GLenum att = GL_COLOR_ATTACHMENT0;
        g_gl.DrawBuffers(1, &att);
        bool complete = check_fbo_complete_bound();
        g_gl.BindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
        g_gl.DeleteFramebuffers(1, &fbo);

        if (complete) {
            out.internal = fi.internal;
            out.format = fi.format;
            out.type = fi.type;
            out.integer = fi.integer;
            out.depth = fi.depth;
            out.width = width;
            out.height = height;
            out.levels = levels;
            out.tex = tex;
            out.owned = true;
            return true;
        }
        g_gl.DeleteTextures(1, &tex);
    }
    return false;
}

void clear_texture_to_zero(GLuint texture) {
    if (!texture) return;
    GLint prevFbo = 0;
    g_gl.GetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    GLuint fbo = 0;
    g_gl.GenFramebuffers(1, &fbo);
    g_gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
    g_gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    GLenum att = GL_COLOR_ATTACHMENT0;
    g_gl.DrawBuffers(1, &att);
    if (check_fbo_complete_bound()) {
        g_gl.Disable(GL_SCISSOR_TEST);
        g_gl.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        g_gl.ClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        g_gl.Clear(GL_COLOR_BUFFER_BIT);
    }
    g_gl.BindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
    g_gl.DeleteFramebuffers(1, &fbo);
}

bool load_source_texture(const TextureDesc &desc, GLint maxTexSize, GpuTexture &out) {
    ImageRgba img;
    if (desc.sourcePath.empty() || !load_image_rgba(desc.sourcePath, img)) {
        RA_LOGW("GL renderer: source texture '%s' (%s) could not be loaded; using transparent placeholder",
                desc.name.c_str(), desc.sourcePath.c_str());
        const uint8_t pixel[4] = {0, 0, 0, 0};
        out.tex = create_rgba8_texture(1, 1, pixel);
        out.internal = GL_RGBA8;
        out.format = GL_RGBA;
        out.type = GL_UNSIGNED_BYTE;
        out.width = 1;
        out.height = 1;
        out.levels = 1;
        out.owned = true;
        out.version = 1;
        return true;
    }

    if (img.width > maxTexSize || img.height > maxTexSize) {
        RA_LOGE("GL renderer: source texture '%s' is %dx%d, exceeding GL_MAX_TEXTURE_SIZE %d", desc.name.c_str(),
                img.width, img.height, maxTexSize);
        const uint8_t pixel[4] = {0, 0, 0, 0};
        out.tex = create_rgba8_texture(1, 1, pixel);
        out.internal = GL_RGBA8;
        out.format = GL_RGBA;
        out.type = GL_UNSIGNED_BYTE;
        out.width = 1;
        out.height = 1;
        out.levels = 1;
        out.owned = true;
        out.version = 1;
        return true;
    }

    GLenum internal = GL_RGBA8;
    GLenum format = GL_RGBA;
    GLenum type = GL_UNSIGNED_BYTE;
    std::vector<uint8_t> converted;
    const void *pixels = img.pixels.data();
    const size_t count = static_cast<size_t>(img.width) * img.height;

    if (desc.format == 61) { // R8
        converted.resize(count);
        for (size_t i = 0; i < count; ++i) converted[i] = img.pixels[i * 4];
        internal = GL_R8;
        format = GL_RED;
        pixels = converted.data();
    } else if (desc.format == 49) { // RG8
        converted.resize(count * 2);
        for (size_t i = 0; i < count; ++i) {
            converted[i * 2] = img.pixels[i * 4];
            converted[i * 2 + 1] = img.pixels[i * 4 + 1];
        }
        internal = GL_RG8;
        format = GL_RG;
        pixels = converted.data();
    }

    out.tex = create_rgba8_texture(img.width, img.height, nullptr);
    // Re-upload with the desired internal format.
    g_gl.BindTexture(GL_TEXTURE_2D, out.tex);
    g_gl.TexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(internal), img.width, img.height, 0, format, type, pixels);
    g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    out.internal = internal;
    out.format = format;
    out.type = type;
    out.width = img.width;
    out.height = img.height;
    out.levels = 1;
    out.owned = true;
    out.version = 1;
    return true;
}

// Creates/resizes the capture, scene ping-pong, depth and stencil attachments.
// Must be called under the internal guard (the caller is responsible for it).
bool ensure_sized_resources(ContextState &s, int newWidth, int newHeight, bool preserveContent) {
    if (newWidth <= 0 || newHeight <= 0) return false;
    if (!ensure_gl_initialized(s)) return false;
    int w = std::min(newWidth, static_cast<int>(s.maxTexSize));
    int h = std::min(newHeight, static_cast<int>(s.maxTexSize));
    if (s.captureFbo && s.width == w && s.height == h) return true;

    GLuint capTex = 0, capRbo = 0, capFbo = 0;
    GLuint sceneTex[2] = {0, 0};
    GLuint sceneFbo[2] = {0, 0};
    GLuint depthTex = 0, blitFbo = 0, stencilRbo = 0;
    bool ok = false;

    auto cleanup_new = [&]() {
        for (int i = 0; i < 2; ++i) {
            delete_texture(sceneTex[i]);
            delete_framebuffer(sceneFbo[i]);
        }
        delete_texture(depthTex);
        delete_framebuffer(blitFbo);
        delete_texture(capTex);
        delete_framebuffer(capFbo);
        delete_renderbuffer(capRbo);
        delete_renderbuffer(stencilRbo);
    };

    do {
        capTex = create_rgba8_texture(w, h, nullptr);
        if (!capTex) break;

        GLint prevFbo = 0;
        g_gl.GetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
        g_gl.GenFramebuffers(1, &capFbo);
        g_gl.BindFramebuffer(GL_FRAMEBUFFER, capFbo);
        g_gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, capTex, 0);
        GLenum att = GL_COLOR_ATTACHMENT0;
        g_gl.DrawBuffers(1, &att);

        capRbo = create_renderbuffer(GL_DEPTH24_STENCIL8, w, h);
        g_gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, capRbo);
        if (!check_fbo_complete_bound()) {
            g_gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, 0);
            delete_renderbuffer(capRbo);
            capRbo = create_renderbuffer(GL_DEPTH_COMPONENT24, w, h);
            g_gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, capRbo);
        }
        if (!check_fbo_complete_bound()) {
            g_gl.BindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
            RA_LOGE("GL renderer: capture framebuffer incomplete at %dx%d", w, h);
            break;
        }
        g_gl.BindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));

        for (int i = 0; i < 2; ++i) {
            sceneTex[i] = create_rgba8_texture(w, h, nullptr);
            g_gl.GenFramebuffers(1, &sceneFbo[i]);
            g_gl.BindFramebuffer(GL_FRAMEBUFFER, sceneFbo[i]);
            g_gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sceneTex[i], 0);
            g_gl.DrawBuffers(1, &att);
            if (!check_fbo_complete_bound()) {
                g_gl.BindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
                RA_LOGE("GL renderer: scene framebuffer incomplete at %dx%d", w, h);
                cleanup_new();
                return false;
            }
        }

        // Depth texture + color/depth blit target used for the initial capture copy.
        // The capture FBO's depth renderbuffer is DEPTH24_STENCIL8, and GLES
        // requires source/destination depth formats to match for blits, so try a
        // matching DEPTH24_STENCIL8 texture first (sampled as plain depth via
        // NEAREST filtering). Depth-only formats remain as fallbacks.
        struct DepthCandidate {
            GLenum internal;
            GLenum format;
            GLenum type;
            GLenum attachment;
        };
        const DepthCandidate depthCandidates[] = {
            {GL_DEPTH24_STENCIL8, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, GL_DEPTH_STENCIL_ATTACHMENT},
            {GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, GL_DEPTH_ATTACHMENT},
            {GL_DEPTH_COMPONENT16, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, GL_DEPTH_ATTACHMENT},
        };
        for (const auto &dc : depthCandidates) {
            GLuint dt = 0;
            g_gl.GenTextures(1, &dt);
            g_gl.BindTexture(GL_TEXTURE_2D, dt);
            g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);
            g_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
            g_gl.TexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(dc.internal), w, h, 0, dc.format, dc.type,
                            nullptr);

            g_gl.GenFramebuffers(1, &blitFbo);
            g_gl.BindFramebuffer(GL_FRAMEBUFFER, blitFbo);
            g_gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sceneTex[0], 0);
            g_gl.FramebufferTexture2D(GL_FRAMEBUFFER, dc.attachment, GL_TEXTURE_2D, dt, 0);
            g_gl.DrawBuffers(1, &att);
            if (check_fbo_complete_bound()) {
                depthTex = dt;
                break;
            }
            g_gl.BindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
            delete_framebuffer(blitFbo);
            delete_texture(dt);
        }
        if (!blitFbo) {
            g_gl.GenFramebuffers(1, &blitFbo);
            g_gl.BindFramebuffer(GL_FRAMEBUFFER, blitFbo);
            g_gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sceneTex[0], 0);
            g_gl.DrawBuffers(1, &att);
            if (!check_fbo_complete_bound()) {
                g_gl.BindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
                RA_LOGE("GL renderer: blit framebuffer incomplete at %dx%d", w, h);
                cleanup_new();
                return false;
            }
            RA_LOGW("GL renderer: depth texture unsupported, depth effects will see an empty depth buffer");
        }
        g_gl.BindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));

        stencilRbo = create_renderbuffer(GL_DEPTH24_STENCIL8, w, h);

        // Preserve the app's current frame when a resize happens mid-frame.
        if (preserveContent && s.captureFbo && s.width > 0 && s.height > 0) {
            g_gl.BindFramebuffer(GL_READ_FRAMEBUFFER, s.captureFbo);
            g_gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, capFbo);
            g_gl.ReadBuffer(GL_COLOR_ATTACHMENT0);
            g_gl.DrawBuffers(1, &att);
            g_gl.BlitFramebuffer(0, 0, s.width, s.height, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }

        // Delete the previous sized resources.
        clear_decoded_cache(s);
        for (int i = 0; i < 2; ++i) {
            delete_texture(s.sceneTex[i]);
            delete_framebuffer(s.sceneFbo[i]);
        }
        delete_texture(s.sceneDepthTex);
        delete_framebuffer(s.blitFbo);
        delete_texture(s.captureTex);
        delete_framebuffer(s.captureFbo);
        delete_renderbuffer(s.captureDepthRbo);
        delete_renderbuffer(s.stencilRbo);

        s.captureTex = capTex;
        s.captureDepthRbo = capRbo;
        s.captureFbo = capFbo;
        s.sceneTex[0] = sceneTex[0];
        s.sceneTex[1] = sceneTex[1];
        s.sceneFbo[0] = sceneFbo[0];
        s.sceneFbo[1] = sceneFbo[1];
        s.sceneDepthTex = depthTex;
        s.blitFbo = blitFbo;
        s.stencilRbo = stencilRbo;
        s.width = w;
        s.height = h;
        if (!preserveContent) s.captureHasContent = false;
        s.sceneVersion[0]++;
        s.sceneVersion[1]++;
        s.sceneDepthVersion++;
        s.stencilCleared = false;
        ok = true;
    } while (false);

    if (!ok) {
        cleanup_new();
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// GLSL ES source post-processing
// ---------------------------------------------------------------------------

void strip_es30_binding_layouts(std::string &src) {
    size_t pos = 0;
    while ((pos = src.find("layout(", pos)) != std::string::npos) {
        size_t close = src.find(')', pos);
        if (close == std::string::npos) break;
        std::string inner = src.substr(pos + 7, close - (pos + 7));
        if (inner.find("binding") != std::string::npos) {
            if (inner.find("std140") != std::string::npos) {
                src.replace(pos, close - pos + 1, "layout(std140)");
                pos += 14;
            } else {
                size_t end = close + 1;
                while (end < src.size() && (src[end] == ' ' || src[end] == '\t')) ++end;
                src.erase(pos, end - pos);
            }
        } else {
            pos = close + 1;
        }
    }
}

void patch_version_for_context(std::string &src, const ContextState &s) {
    static const std::string kVersion320 = "#version 320 es";
    size_t vp = src.find(kVersion320);
    if (vp != std::string::npos) {
        if (s.es30) {
            src.replace(vp, kVersion320.size(), "#version 300 es");
        } else if (s.glMajor == 3 && s.glMinor < 2) {
            src.replace(vp, kVersion320.size(), "#version 310 es");
        }
    }
    if (s.es30) strip_es30_binding_layouts(src);
}

void extract_sampler_uniforms(const std::string &src, std::vector<std::pair<std::string, int>> &out) {
    out.clear();
    size_t pos = 0;
    while (pos < src.size()) {
        size_t nl = src.find('\n', pos);
        size_t end = nl == std::string::npos ? src.size() : nl;
        std::string line = src.substr(pos, end - pos);
        if (line.find("sampler") != std::string::npos && line.find("uniform") != std::string::npos &&
            line.find("binding") != std::string::npos) {
            size_t bpos = line.find("binding");
            size_t eq = line.find('=', bpos);
            if (eq != std::string::npos) {
                int binding = 0;
                size_t p = eq + 1;
                while (p < line.size() && std::isspace(static_cast<unsigned char>(line[p]))) ++p;
                while (p < line.size() && std::isdigit(static_cast<unsigned char>(line[p]))) {
                    binding = binding * 10 + (line[p] - '0');
                    ++p;
                }
                size_t semi = line.find(';', p);
                if (semi != std::string::npos) {
                    size_t ve = semi;
                    while (ve > 0 && std::isspace(static_cast<unsigned char>(line[ve - 1]))) --ve;
                    size_t vs = ve;
                    while (vs > 0 && is_ident_char(line[vs - 1])) --vs;
                    if (ve > vs) out.emplace_back(line.substr(vs, ve - vs), binding);
                }
            }
        }
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
}

std::string trim_copy(const std::string &s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

bool inject_srgb_encode(std::string &src) {
    struct OutputDecl {
        std::string varName;
        std::string rawName;
        std::string typeStr;
        int location = 0;
    };
    std::vector<OutputDecl> decls;

    size_t pos = 0;
    int autoIndex = 0;
    while (pos < src.size()) {
        size_t nl = src.find('\n', pos);
        size_t end = nl == std::string::npos ? src.size() : nl;
        std::string line = src.substr(pos, end - pos);
        bool isOut = line.find(" out ") != std::string::npos;
        size_t semi = line.find(';');
        if (isOut && semi != std::string::npos && line.find("_out_SV_TARGET") != std::string::npos &&
            line.find("uniform") == std::string::npos) {
            size_t ve = semi;
            while (ve > 0 && std::isspace(static_cast<unsigned char>(line[ve - 1]))) --ve;
            size_t vs = ve;
            while (vs > 0 && is_ident_char(line[vs - 1])) --vs;
            std::string var = line.substr(vs, ve - vs);
            size_t outPos = line.find(" out ");
            if (outPos != std::string::npos && var.rfind("_out_SV_TARGET", 0) == 0) {
                std::string typeStr = trim_copy(line.substr(outPos + 5, vs - (outPos + 5)));
                int location = 0;
                size_t lpos = line.find("location");
                if (lpos != std::string::npos) {
                    size_t eq = line.find('=', lpos);
                    if (eq != std::string::npos) location = std::atoi(line.c_str() + eq + 1);
                }
                OutputDecl d;
                d.varName = var;
                d.rawName = "ra_raw_TARGET" + std::to_string(autoIndex++);
                d.typeStr = typeStr;
                d.location = location;
                decls.push_back(d);
            }
        }
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    if (decls.empty()) return false;

    for (const auto &d : decls) replace_identifier(src, d.varName, d.rawName);

    for (const auto &d : decls) {
        pos = 0;
        bool replaced = false;
        while (pos < src.size()) {
            size_t nl = src.find('\n', pos);
            size_t end = nl == std::string::npos ? src.size() : nl;
            std::string line = src.substr(pos, end - pos);
            if (line.find(d.rawName) != std::string::npos && line.find(" out ") != std::string::npos &&
                line.find(';') != std::string::npos) {
                std::string replacement = "layout(location = " + std::to_string(d.location) + ") out " + d.typeStr +
                                          " " + d.varName + ";\n" + d.typeStr + " " + d.rawName + ";";
                src.replace(pos, end - pos, replacement);
                replaced = true;
                break;
            }
            if (nl == std::string::npos) break;
            pos = nl + 1;
        }
        if (!replaced) return false;
    }

    size_t mainPos = src.find("void main");
    if (mainPos == std::string::npos) return false;
    static const char *kEncodeHelper =
        "highp vec3 ra_srgb_encode(highp vec3 c)\n"
        "{\n"
        "    c = clamp(c, 0.0, 1.0);\n"
        "    highp vec3 lo = c * 12.92;\n"
        "    highp vec3 hi = 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055;\n"
        "    return mix(lo, hi, step(vec3(0.0031308), c));\n"
        "}\n\n";
    src.insert(mainPos, kEncodeHelper);

    std::string assignments;
    for (const auto &d : decls) {
        const std::string &t = d.typeStr;
        if (t.find("vec4") != std::string::npos) {
            assignments += "    " + d.varName + " = vec4(ra_srgb_encode(" + d.rawName + ".rgb), " + d.rawName +
                           ".a);\n";
        } else if (t.find("vec3") != std::string::npos) {
            assignments += "    " + d.varName + " = ra_srgb_encode(" + d.rawName + ");\n";
        } else if (t.find("vec2") != std::string::npos) {
            assignments += "    " + d.varName + " = ra_srgb_encode(vec3(" + d.rawName + ", 0.0)).xy;\n";
        } else if (t.find("float") != std::string::npos) {
            assignments += "    " + d.varName + " = ra_srgb_encode(vec3(" + d.rawName + ", 0.0, 0.0)).x;\n";
        }
    }
    size_t brace = src.rfind('}');
    if (brace == std::string::npos) return false;
    src.insert(brace, assignments + "\n");
    return true;
}

// ---------------------------------------------------------------------------
// Samplers, sRGB decoded copies and GPU effect construction
// ---------------------------------------------------------------------------

GLuint map_address_mode(int mode) {
    switch (mode) {
        case 1: return GL_REPEAT;
        case 2: return GL_MIRRORED_REPEAT;
        case 3: return GL_CLAMP_TO_EDGE;
        case 4: return GL_CLAMP_TO_EDGE; // border color is unsupported in GLES 3
        default: return GL_CLAMP_TO_EDGE;
    }
}

GLuint create_sampler_object(const SamplerDesc &sd, int variant) {
    const bool mip = (variant & 1) != 0;
    const bool forceNearest = (variant & 2) != 0;
    const bool anisotropic = sd.filter == 0x55;
    const bool mipLinear = (sd.filter & 0x1) != 0;
    const bool magLinear = anisotropic || (sd.filter & 0x4) != 0;
    const bool minLinear = anisotropic || (sd.filter & 0x10) != 0;

    GLenum minFilter = GL_NEAREST;
    GLenum magFilter = (forceNearest || !magLinear) ? GL_NEAREST : GL_LINEAR;
    if (forceNearest) {
        minFilter = GL_NEAREST;
    } else if (!mip) {
        minFilter = minLinear ? GL_LINEAR : GL_NEAREST;
    } else if (minLinear && mipLinear) {
        minFilter = GL_LINEAR_MIPMAP_LINEAR;
    } else if (minLinear) {
        minFilter = GL_LINEAR_MIPMAP_NEAREST;
    } else if (mipLinear) {
        minFilter = GL_NEAREST_MIPMAP_LINEAR;
    } else {
        minFilter = GL_NEAREST_MIPMAP_NEAREST;
    }

    GLuint id = 0;
    g_gl.GenSamplers(1, &id);
    g_gl.SamplerParameteri(id, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(minFilter));
    g_gl.SamplerParameteri(id, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(magFilter));
    g_gl.SamplerParameteri(id, GL_TEXTURE_WRAP_S, static_cast<GLint>(map_address_mode(sd.addressU)));
    g_gl.SamplerParameteri(id, GL_TEXTURE_WRAP_T, static_cast<GLint>(map_address_mode(sd.addressV)));
    g_gl.SamplerParameteri(id, GL_TEXTURE_WRAP_R, static_cast<GLint>(map_address_mode(sd.addressW)));

    float minLod = sd.minLod;
    float maxLod = sd.maxLod;
    if (!(minLod > -1000.0f)) minLod = -1000.0f;
    if (!(maxLod < 1000.0f)) maxLod = 1000.0f;
    if (maxLod < minLod) maxLod = minLod;
    g_gl.SamplerParameterf(id, GL_TEXTURE_MIN_LOD, minLod);
    g_gl.SamplerParameterf(id, GL_TEXTURE_MAX_LOD, maxLod);
    float bias = std::max(-16.0f, std::min(16.0f, sd.lodBias));
    g_gl.SamplerParameterf(id, GL_TEXTURE_LOD_BIAS, bias);
    return id;
}

GLuint get_sampler_object(const CompiledEffect &c, GpuEffect &gpu, int samplerIndex, int variant) {
    if (samplerIndex < 0 || static_cast<size_t>(samplerIndex) >= c.samplers.size()) return 0;
    if (gpu.samplers.size() < c.samplers.size()) gpu.samplers.resize(c.samplers.size());
    GLuint &slot = gpu.samplers[static_cast<size_t>(samplerIndex)].ids[variant & 3];
    if (!slot) slot = create_sampler_object(c.samplers[static_cast<size_t>(samplerIndex)], variant & 3);
    return slot;
}

GLuint get_decoded_texture(ContextState &s, GLuint sourceTex, int width, int height, uint64_t version) {
    if (!sourceTex || width <= 0 || height <= 0) return 0;
    DecodedTexture &entry = s.decodedCache[sourceTex];
    if (entry.tex && entry.width == width && entry.height == height && entry.version == version) return entry.tex;

    if (!entry.tex || entry.width != width || entry.height != height) {
        if (entry.tex) delete_texture(entry.tex);
        GpuTexture tmp;
        FormatInfo req;
        req.internal = GL_RGBA16F;
        req.format = GL_RGBA;
        req.type = GL_HALF_FLOAT;
        req.depth = false;
        req.integer = false;
        if (!create_renderable_texture(width, height, 1, s.maxTexSize, req, tmp)) {
            RA_LOGE("GL renderer: failed to allocate sRGB decode target %dx%d", width, height);
            s.decodedCache.erase(sourceTex);
            return 0;
        }
        entry.tex = tmp.tex;
        entry.internal = tmp.internal;
        entry.width = width;
        entry.height = height;
        entry.version = 0;
    }

    g_gl.BindFramebuffer(GL_FRAMEBUFFER, s.decodeFbo);
    g_gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, entry.tex, 0);
    GLenum att = GL_COLOR_ATTACHMENT0;
    g_gl.DrawBuffers(1, &att);
    g_gl.Viewport(0, 0, width, height);
    g_gl.Disable(GL_SCISSOR_TEST);
    g_gl.Disable(GL_BLEND);
    g_gl.Disable(GL_DEPTH_TEST);
    g_gl.Disable(GL_STENCIL_TEST);
    g_gl.Disable(GL_CULL_FACE);
    g_gl.Disable(GL_DITHER);
    g_gl.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    g_gl.UseProgram(s.decodeProg);
    g_gl.BindVertexArray(s.quadVao);
    g_gl.ActiveTexture(GL_TEXTURE0);
    g_gl.BindTexture(GL_TEXTURE_2D, sourceTex);
    if (g_gl.BindSampler) g_gl.BindSampler(0, 0);
    if (s.decodeTexLoc >= 0) g_gl.Uniform1i(s.decodeTexLoc, 0);
    g_gl.DrawArrays(GL_TRIANGLES, 0, 3);
    entry.version = version;
    return entry.tex;
}

void destroy_gpu_effect(GpuEffect &gpu) {
    for (auto &t : gpu.textures) {
        if (t.owned) delete_texture(t.tex);
    }
    for (auto &sm : gpu.samplers) {
        for (GLuint &id : sm.ids) {
            if (id) {
                g_gl.DeleteSamplers(1, &id);
                id = 0;
            }
        }
    }
    for (auto &p : gpu.passes) {
        if (p.program) {
            g_gl.DeleteProgram(p.program);
            p.program = 0;
        }
        delete_framebuffer(p.fbo);
    }
    if (gpu.ubo) {
        g_gl.DeleteBuffers(1, &gpu.ubo);
        gpu.ubo = 0;
    }
    gpu.textures.clear();
    gpu.samplers.clear();
    gpu.passes.clear();
    gpu.valid = false;
}

bool compile_pass_program(ContextState &s, const CompiledEffect &compiled, const PassDesc &pass, GLuint &programOut,
                          std::string &errorOut) {
    int vsIdx = compiled.findEntryPoint(pass.vsEntry);
    int psIdx = compiled.findEntryPoint(pass.psEntry);
    if (vsIdx < 0 || psIdx < 0) {
        errorOut = "entry point not found for pass '" + pass.name + "' (" + pass.vsEntry + "/" + pass.psEntry + ")";
        return false;
    }
    const EntryPointDesc &vsEp = compiled.entryPoints[static_cast<size_t>(vsIdx)];
    const EntryPointDesc &psEp = compiled.entryPoints[static_cast<size_t>(psIdx)];

    std::string vsSource = vsEp.glesSource;
    std::string fsSource = psEp.glesSource;
    std::vector<std::pair<std::string, int>> samplerUniforms;
    extract_sampler_uniforms(fsSource, samplerUniforms);
    patch_version_for_context(vsSource, s);
    patch_version_for_context(fsSource, s);

    if (pass.srgbWriteEnable) {
        if (!inject_srgb_encode(fsSource)) {
            RA_LOGW("GL renderer: could not inject sRGB encode for pass '%s' in '%s'", pass.name.c_str(),
                    compiled.name.c_str());
        }
    }

    std::string err;
    if (!compile_link_program(vsSource, fsSource, programOut, err)) {
        errorOut = "pass '" + pass.name + "' (" + compiled.name + "): " + err;
        return false;
    }

    g_gl.UseProgram(programOut);
    GLuint blockIndex = g_gl.GetUniformBlockIndex(programOut, "_Globals");
    if (blockIndex != GL_INVALID_INDEX) {
        g_gl.UniformBlockBinding(programOut, blockIndex, 0);
    }
    for (const auto &su : samplerUniforms) {
        GLint loc = g_gl.GetUniformLocation(programOut, su.first.c_str());
        if (loc >= 0) g_gl.Uniform1i(loc, su.second);
    }
    g_gl.UseProgram(0);
    return true;
}

bool create_gpu_effect(ContextState &s, const CompiledEffect &compiled, std::shared_ptr<GpuEffect> &out) {
    auto gpu = std::make_shared<GpuEffect>();
    gpu->hash = compiled.revisionHash;

    auto fail = [&](const std::string &msg) {
        gpu->error = msg;
        RA_LOGE("GL renderer: effect '%s' failed: %s", compiled.name.c_str(), msg.c_str());
        destroy_gpu_effect(*gpu);
        return false;
    };

    if (compiled.techniques.empty() || compiled.techniques[0].passes.empty()) {
        return fail("no technique passes");
    }

    // Textures.
    gpu->textures.resize(compiled.textures.size());
    for (size_t i = 0; i < compiled.textures.size(); ++i) {
        const TextureDesc &td = compiled.textures[i];
        GpuTexture &gt = gpu->textures[i];
        std::string semantic = to_lower(td.semantic);
        if (semantic == "color") {
            gt.semantic = TextureSemantic::Color;
            continue;
        }
        if (semantic == "depth") {
            gt.semantic = TextureSemantic::Depth;
            continue;
        }
        gt.semantic = TextureSemantic::Owned;
        if (td.renderTarget) {
            int w = td.width > 0 ? static_cast<int>(td.width) : s.width;
            int h = td.height > 0 ? static_cast<int>(td.height) : s.height;
            FormatInfo fi = format_info_for(td.format);
            int levels = std::max(1, static_cast<int>(td.levels));
            if (!create_renderable_texture(w, h, levels, s.maxTexSize, fi, gt)) {
                return fail("render target texture '" + td.name + "' allocation failed");
            }
            gt.renderTarget = true;
            gt.semantic = TextureSemantic::Owned;
            clear_texture_to_zero(gt.tex);
        } else if (!td.sourcePath.empty()) {
            if (!load_source_texture(td, s.maxTexSize, gt)) {
                return fail("source texture '" + td.name + "' failed");
            }
            gt.semantic = TextureSemantic::Owned;
        } else {
            // Unsupported/empty texture slot: transparent 1x1 fallback.
            const uint8_t pixel[4] = {0, 0, 0, 0};
            gt.tex = create_rgba8_texture(1, 1, pixel);
            gt.internal = GL_RGBA8;
            gt.format = GL_RGBA;
            gt.type = GL_UNSIGNED_BYTE;
            gt.width = 1;
            gt.height = 1;
            gt.levels = 1;
            gt.owned = true;
            gt.version = 1;
        }
    }

    gpu->samplers.resize(compiled.samplers.size());

    // Uniform buffer.
    gpu->uboSize = std::max<uint32_t>(16, (compiled.uniformBufferSize + 15u) & ~15u);
    g_gl.GenBuffers(1, &gpu->ubo);
    g_gl.BindBuffer(GL_UNIFORM_BUFFER, gpu->ubo);
    g_gl.BufferData(GL_UNIFORM_BUFFER, static_cast<GLsizeiptr>(gpu->uboSize), nullptr, GL_DYNAMIC_DRAW);
    g_gl.BindBuffer(GL_UNIFORM_BUFFER, 0);

    const TechniqueDesc &tech = compiled.techniques[0];
    gpu->passes.resize(tech.passes.size());
    for (size_t pi = 0; pi < tech.passes.size(); ++pi) {
        const PassDesc &pd = tech.passes[pi];
        GpuPass &gp = gpu->passes[pi];

        std::string err;
        if (!compile_pass_program(s, compiled, pd, gp.program, err)) {
            return fail(err);
        }

        int rtCount = 0;
        for (int i = 0; i < 8 && !pd.renderTargets[i].empty(); ++i) {
            int ti = compiled.findTexture(pd.renderTargets[i]);
            if (ti < 0 || static_cast<size_t>(ti) >= gpu->textures.size() ||
                !gpu->textures[static_cast<size_t>(ti)].owned ||
                !gpu->textures[static_cast<size_t>(ti)].renderTarget) {
                return fail("pass '" + pd.name + "' references invalid render target '" + pd.renderTargets[i] + "'");
            }
            gp.rtIndices[rtCount++] = ti;
        }
        gp.rtCount = rtCount;
        if (rtCount > s.maxDrawBuffers || rtCount > s.maxColorAttachments) {
            return fail("pass '" + pd.name + "' requires too many render targets");
        }
        if (rtCount > 0) {
            GLint prevFbo = 0;
            g_gl.GetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
            g_gl.GenFramebuffers(1, &gp.fbo);
            g_gl.BindFramebuffer(GL_FRAMEBUFFER, gp.fbo);
            std::vector<GLenum> bufs;
            bufs.reserve(static_cast<size_t>(rtCount));
            for (int i = 0; i < rtCount; ++i) {
                GLenum att = static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + i);
                g_gl.FramebufferTexture2D(GL_FRAMEBUFFER, att, GL_TEXTURE_2D,
                                          gpu->textures[static_cast<size_t>(gp.rtIndices[i])].tex, 0);
                bufs.push_back(att);
            }
            g_gl.DrawBuffers(rtCount, bufs.data());
            bool complete = check_fbo_complete_bound();
            g_gl.BindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
            if (!complete) {
                return fail("pass '" + pd.name + "' framebuffer incomplete (" + std::to_string(rtCount) + " targets)");
            }
        }
        gp.valid = true;
    }

    gpu->valid = true;
    out = std::move(gpu);
    return true;
}

void composite_to_default_fb(ContextState &s, GLuint sourceTex, bool flipY, int width, int height) {
    g_gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    g_gl.Viewport(0, 0, width, height);
    g_gl.Disable(GL_SCISSOR_TEST);
    g_gl.Disable(GL_BLEND);
    g_gl.Disable(GL_DEPTH_TEST);
    g_gl.Disable(GL_STENCIL_TEST);
    g_gl.Disable(GL_CULL_FACE);
    g_gl.Disable(GL_DITHER);
    g_gl.Disable(GL_RASTERIZER_DISCARD);
    g_gl.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    g_gl.DepthMask(GL_FALSE);
    g_gl.UseProgram(s.compositeProg);
    g_gl.BindVertexArray(s.quadVao);
    g_gl.ActiveTexture(GL_TEXTURE0);
    g_gl.BindTexture(GL_TEXTURE_2D, sourceTex ? sourceTex : s.dummyTex);
    if (g_gl.BindSampler) g_gl.BindSampler(0, 0);
    if (s.compositeTexLoc >= 0) g_gl.Uniform1i(s.compositeTexLoc, 0);
    if (s.compositeFlipLoc >= 0) g_gl.Uniform1f(s.compositeFlipLoc, flipY ? 1.0f : 0.0f);
    g_gl.DrawArrays(GL_TRIANGLES, 0, 3);
}

// ---------------------------------------------------------------------------
// Effect pass execution
// ---------------------------------------------------------------------------

GLenum map_blend_factor(int v) {
    switch (v) {
        case 0: return GL_ZERO;
        case 1: return GL_ONE;
        case 2: return GL_SRC_COLOR;
        case 3: return GL_ONE_MINUS_SRC_COLOR;
        case 4: return GL_DST_COLOR;
        case 5: return GL_ONE_MINUS_DST_COLOR;
        case 6: return GL_SRC_ALPHA;
        case 7: return GL_ONE_MINUS_SRC_ALPHA;
        case 8: return GL_DST_ALPHA;
        case 9: return GL_ONE_MINUS_DST_ALPHA;
        default: return GL_ONE;
    }
}

GLenum map_blend_op(int v) {
    switch (v) {
        case 1: return GL_FUNC_ADD;
        case 2: return GL_FUNC_SUBTRACT;
        case 3: return GL_FUNC_REVERSE_SUBTRACT;
        case 4: return GL_MIN;
        case 5: return GL_MAX;
        default: return GL_FUNC_ADD;
    }
}

GLenum map_stencil_op(int v) {
    switch (v) {
        case 0: return GL_ZERO;
        case 1: return GL_KEEP;
        case 2: return GL_REPLACE;
        case 3: return GL_INCR;
        case 4: return GL_DECR;
        case 5: return GL_INVERT;
        case 6: return GL_INCR_WRAP;
        case 7: return GL_DECR_WRAP;
        default: return GL_KEEP;
    }
}

GLenum map_stencil_func(int v) {
    switch (v) {
        case 0: return GL_NEVER;
        case 1: return GL_LESS;
        case 2: return GL_EQUAL;
        case 3: return GL_LEQUAL;
        case 4: return GL_GREATER;
        case 5: return GL_NOTEQUAL;
        case 6: return GL_GEQUAL;
        case 7: return GL_ALWAYS;
        default: return GL_ALWAYS;
    }
}

GLenum map_topology(int v) {
    switch (v) {
        case 1: return GL_POINTS;
        case 2: return GL_LINES;
        case 3: return GL_LINE_STRIP;
        case 4: return GL_TRIANGLES;
        case 5: return GL_TRIANGLE_STRIP;
        default: return GL_TRIANGLES;
    }
}

struct ResolvedTexture {
    GLuint tex = 0;
    int width = 0;
    int height = 0;
    int levels = 1;
    uint64_t version = 0;
    bool depth = false;
};

ResolvedTexture resolve_texture(ContextState &s, const CompiledEffect &compiled, GpuEffect &gpu, int currentScene,
                                int texIndex) {
    ResolvedTexture r;
    if (texIndex < 0 || static_cast<size_t>(texIndex) >= compiled.textures.size() ||
        static_cast<size_t>(texIndex) >= gpu.textures.size()) {
        return r;
    }
    const TextureDesc &td = compiled.textures[static_cast<size_t>(texIndex)];
    const GpuTexture &gt = gpu.textures[static_cast<size_t>(texIndex)];
    switch (gt.semantic) {
        case TextureSemantic::Color:
            r.tex = s.sceneTex[currentScene];
            r.width = s.width;
            r.height = s.height;
            r.levels = 1;
            r.version = s.sceneVersion[currentScene];
            r.depth = false;
            break;
        case TextureSemantic::Depth:
            r.tex = s.sceneDepthTex;
            r.width = s.width;
            r.height = s.height;
            r.levels = 1;
            r.version = s.sceneDepthVersion;
            r.depth = true;
            break;
        case TextureSemantic::Owned:
        default:
            r.tex = gt.tex;
            r.width = gt.width > 0 ? gt.width : static_cast<int>(td.width);
            r.height = gt.height > 0 ? gt.height : static_cast<int>(td.height);
            r.levels = gt.levels;
            r.version = gt.version;
            r.depth = gt.depth;
            break;
    }
    return r;
}

bool update_effect_ubo(GpuEffect &gpu, const EffectSlot &slot) {
    if (!gpu.ubo || gpu.uboSize < 16) return false;
    if (gpu.uboRevision == slot.dataRevision && gpu.uboRevision != 0) return true;
    static thread_local std::vector<uint8_t> staging;
    staging.assign(gpu.uboSize, 0);
    size_t copySize = std::min<size_t>(slot.uniformData.size(), gpu.uboSize);
    if (copySize > 0) std::memcpy(staging.data(), slot.uniformData.data(), copySize);
    g_gl.BindBuffer(GL_UNIFORM_BUFFER, gpu.ubo);
    g_gl.BufferSubData(GL_UNIFORM_BUFFER, 0, static_cast<GLsizeiptr>(gpu.uboSize), staging.data());
    g_gl.BindBuffer(GL_UNIFORM_BUFFER, 0);
    gpu.uboRevision = slot.dataRevision;
    return true;
}

bool execute_effect(ContextState &s, const EffectSlot &slot, GpuEffect &gpu, int &currentScene) {
    const CompiledEffect &compiled = slot.compiled;
    if (!compiled.ok || !gpu.valid || compiled.techniques.empty()) return false;
    if (!update_effect_ubo(gpu, slot)) return false;

    const TechniqueDesc &tech = compiled.techniques[0];
    for (size_t pi = 0; pi < tech.passes.size(); ++pi) {
        if (pi >= gpu.passes.size()) return false;
        const PassDesc &pd = tech.passes[pi];
        GpuPass &gp = gpu.passes[pi];
        if (!gp.valid || !gp.program) return false;

        const int rtCount = gp.rtCount;
        int destScene = 1 - currentScene;
        GLuint targetFbo = 0;
        int passW = 0, passH = 0;

        if (rtCount == 0) {
            targetFbo = s.sceneFbo[destScene];
            passW = s.width;
            passH = s.height;
            if (pd.viewportWidth > 0 && static_cast<int>(pd.viewportWidth) < passW) passW = pd.viewportWidth;
            if (pd.viewportHeight > 0 && static_cast<int>(pd.viewportHeight) < passH) passH = pd.viewportHeight;
        } else {
            targetFbo = gp.fbo;
            int firstTex = gp.rtIndices[0];
            int rtw = firstTex >= 0 ? gpu.textures[static_cast<size_t>(firstTex)].width : s.width;
            int rth = firstTex >= 0 ? gpu.textures[static_cast<size_t>(firstTex)].height : s.height;
            passW = pd.viewportWidth > 0 ? static_cast<int>(pd.viewportWidth) : rtw;
            passH = pd.viewportHeight > 0 ? static_cast<int>(pd.viewportHeight) : rth;
            passW = std::max(1, std::min(passW, rtw));
            passH = std::max(1, std::min(passH, rth));
        }
        if (passW <= 0 || passH <= 0) continue;

        // Seed the no-render-target destination before doing any other GL work.
        if (rtCount == 0) {
            g_gl.BindFramebuffer(GL_FRAMEBUFFER, targetFbo);
            g_gl.Disable(GL_SCISSOR_TEST);
            if (pd.clearRenderTargets) {
                g_gl.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                g_gl.ClearColor(0.0f, 0.0f, 0.0f, 0.0f);
                g_gl.Clear(GL_COLOR_BUFFER_BIT);
            } else {
                g_gl.BindFramebuffer(GL_READ_FRAMEBUFFER, s.sceneFbo[currentScene]);
                g_gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, targetFbo);
                g_gl.ReadBuffer(GL_COLOR_ATTACHMENT0);
                GLenum att = GL_COLOR_ATTACHMENT0;
                g_gl.DrawBuffers(1, &att);
                g_gl.BlitFramebuffer(0, 0, s.width, s.height, 0, 0, s.width, s.height, GL_COLOR_BUFFER_BIT,
                                     GL_NEAREST);
            }
        }

        // Resolve all texture bindings (and generate sRGB decoded copies) up front.
        struct BoundUnit {
            uint32_t unit = 0;
            int samplerIndex = -1;
            ResolvedTexture tex;
        };
        std::vector<BoundUnit> bound;
        bound.reserve(pd.textureBindings.size());
        for (const auto &tb : pd.textureBindings) {
            if (tb.samplerIndex < 0 || static_cast<size_t>(tb.samplerIndex) >= compiled.samplers.size()) continue;
            if (tb.binding >= static_cast<uint32_t>(std::max(1, std::min(s.maxCombinedTexUnits, 32)))) continue;
            const SamplerDesc &sd = compiled.samplers[static_cast<size_t>(tb.samplerIndex)];
            BoundUnit bu;
            bu.unit = tb.binding;
            bu.samplerIndex = tb.samplerIndex;
            bu.tex = resolve_texture(s, compiled, gpu, currentScene, sd.textureIndex);
            if (tb.srgb && bu.tex.tex && !bu.tex.depth) {
                GLuint decoded = get_decoded_texture(s, bu.tex.tex, bu.tex.width, bu.tex.height, bu.tex.version);
                if (decoded) {
                    bu.tex.tex = decoded;
                    bu.tex.levels = 1;
                }
            }
            bound.push_back(bu);
        }

        // Bind target and configure per-pass state.
        g_gl.BindFramebuffer(GL_FRAMEBUFFER, targetFbo);
        if (rtCount > 0) {
            std::vector<GLenum> bufs;
            bufs.reserve(static_cast<size_t>(rtCount));
            for (int i = 0; i < rtCount; ++i) bufs.push_back(static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + i));
            g_gl.DrawBuffers(rtCount, bufs.data());
            if (pd.clearRenderTargets) {
                g_gl.Disable(GL_SCISSOR_TEST);
                g_gl.ClearColor(0.0f, 0.0f, 0.0f, 0.0f);
                for (int i = 0; i < rtCount; ++i) {
                    if (i == 0) {
                        g_gl.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                    } else if (g_gl.ColorMaski) {
                        g_gl.ColorMaski(static_cast<GLuint>(i), GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                    }
                }
                g_gl.Clear(GL_COLOR_BUFFER_BIT);
            }
        }

        bool stencilAttached = false;
        if (pd.stencilEnable && s.stencilRbo) {
            bool dims_match = (passW == s.width && passH == s.height);
            if (rtCount > 0) {
                int firstTex = gp.rtIndices[0];
                if (firstTex >= 0) {
                    const GpuTexture &rt = gpu.textures[static_cast<size_t>(firstTex)];
                    dims_match = dims_match && rt.width == s.width && rt.height == s.height;
                } else {
                    dims_match = false;
                }
            }
            if (dims_match) {
                g_gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, s.stencilRbo);
                if (check_fbo_complete_bound()) {
                    stencilAttached = true;
                    if (!s.stencilCleared) {
                        g_gl.Disable(GL_SCISSOR_TEST);
                        g_gl.StencilMask(0xFF);
                        g_gl.ClearStencil(0);
                        g_gl.Clear(GL_STENCIL_BUFFER_BIT);
                        s.stencilCleared = true;
                    }
                } else {
                    g_gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, 0);
                }
            }
        }

        g_gl.Viewport(0, 0, passW, passH);
        g_gl.Scissor(0, 0, passW, passH);
        g_gl.Enable(GL_SCISSOR_TEST);
        g_gl.Disable(GL_DEPTH_TEST);
        g_gl.Disable(GL_CULL_FACE);
        g_gl.Disable(GL_DITHER);
        g_gl.Disable(GL_RASTERIZER_DISCARD);
        g_gl.Disable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
        g_gl.Disable(GL_SAMPLE_ALPHA_TO_COVERAGE);
        g_gl.Disable(GL_SAMPLE_COVERAGE);
        g_gl.DepthMask(GL_FALSE);

        const int stateCount = rtCount > 0 ? rtCount : 1;
        for (int i = 0; i < stateCount; ++i) {
            uint8_t mask = pd.renderTargetWriteMask[i];
            if (i == 0) {
                g_gl.ColorMask((mask & 1) != 0, (mask & 2) != 0, (mask & 4) != 0, (mask & 8) != 0);
            } else if (g_gl.ColorMaski) {
                g_gl.ColorMaski(static_cast<GLuint>(i), (mask & 1) != 0, (mask & 2) != 0, (mask & 4) != 0,
                                (mask & 8) != 0);
            }
        }
        if (pd.blendEnable[0]) {
            g_gl.Enable(GL_BLEND);
            g_gl.BlendFuncSeparate(map_blend_factor(pd.sourceColorBlend[0]), map_blend_factor(pd.destColorBlend[0]),
                                   map_blend_factor(pd.sourceAlphaBlend[0]),
                                   map_blend_factor(pd.destAlphaBlend[0]));
            g_gl.BlendEquationSeparate(map_blend_op(pd.colorBlendOp[0]), map_blend_op(pd.alphaBlendOp[0]));
        } else {
            g_gl.Disable(GL_BLEND);
        }

        if (stencilAttached) {
            g_gl.Enable(GL_STENCIL_TEST);
            g_gl.StencilFuncSeparate(GL_FRONT_AND_BACK, map_stencil_func(pd.stencilFunc), pd.stencilReference,
                                     pd.stencilReadMask);
            g_gl.StencilOpSeparate(GL_FRONT_AND_BACK, map_stencil_op(pd.stencilFailOp),
                                   map_stencil_op(pd.stencilDepthFailOp), map_stencil_op(pd.stencilPassOp));
            g_gl.StencilMaskSeparate(GL_FRONT_AND_BACK, pd.stencilWriteMask);
        } else {
            g_gl.Disable(GL_STENCIL_TEST);
        }

        g_gl.UseProgram(gp.program);
        g_gl.BindVertexArray(s.quadVao);
        if (g_gl.BindBufferBase) g_gl.BindBufferBase(GL_UNIFORM_BUFFER, 0, gpu.ubo);

        for (const auto &bu : bound) {
            g_gl.ActiveTexture(GL_TEXTURE0 + bu.unit);
            g_gl.BindTexture(GL_TEXTURE_2D, bu.tex.tex ? bu.tex.tex : s.dummyTex);
            int variant = (bu.tex.levels > 1 ? 1 : 0) | (bu.tex.depth ? 2 : 0);
            GLuint sampler = get_sampler_object(compiled, gpu, bu.samplerIndex, variant);
            if (g_gl.BindSampler) g_gl.BindSampler(bu.unit, sampler);
        }

        GLenum primitive = map_topology(pd.topology);
        GLsizei count = pd.numVertices > 0 ? static_cast<GLsizei>(pd.numVertices) : 3;
        g_gl.DrawArrays(primitive, 0, count);

        if (stencilAttached) {
            g_gl.Disable(GL_STENCIL_TEST);
            g_gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, 0);
        }

        if (rtCount == 0) {
            currentScene = destScene;
            s.sceneVersion[destScene]++;
        } else {
            for (int i = 0; i < rtCount; ++i) {
                int ti = gp.rtIndices[i];
                if (ti < 0 || static_cast<size_t>(ti) >= gpu.textures.size()) continue;
                GpuTexture &gt = gpu.textures[static_cast<size_t>(ti)];
                gt.version++;
                if (pd.generateMipmaps && gt.levels > 1) {
                    g_gl.ActiveTexture(GL_TEXTURE0);
                    g_gl.BindTexture(GL_TEXTURE_2D, gt.tex);
                    if (g_gl.BindSampler) g_gl.BindSampler(0, 0);
                    g_gl.GenerateMipmap(GL_TEXTURE_2D);
                }
            }
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Context / resource lifecycle helpers
// ---------------------------------------------------------------------------

void clear_decoded_cache(ContextState &s) {
    for (auto &kv : s.decodedCache) delete_texture(kv.second.tex);
    s.decodedCache.clear();
}

void destroy_context_objects(ContextState &s) {
    if (!g_gl.DeleteFramebuffers) return; // GL API not resolved; nothing was created.
    for (auto &kv : s.gpuEffects) {
        if (kv.second) destroy_gpu_effect(*kv.second);
    }
    s.gpuEffects.clear();
    clear_decoded_cache(s);

    if (s.compositeProg) {
        g_gl.DeleteProgram(s.compositeProg);
        s.compositeProg = 0;
    }
    if (s.decodeProg) {
        g_gl.DeleteProgram(s.decodeProg);
        s.decodeProg = 0;
    }
    delete_texture(s.captureTex);
    delete_texture(s.sceneTex[0]);
    s.sceneTex[0] = 0;
    delete_texture(s.sceneTex[1]);
    s.sceneTex[1] = 0;
    delete_texture(s.sceneDepthTex);
    delete_texture(s.dummyTex);

    delete_framebuffer(s.captureFbo);
    delete_framebuffer(s.sceneFbo[0]);
    s.sceneFbo[0] = 0;
    delete_framebuffer(s.sceneFbo[1]);
    s.sceneFbo[1] = 0;
    delete_framebuffer(s.blitFbo);
    delete_framebuffer(s.decodeFbo);
    delete_renderbuffer(s.captureDepthRbo);
    delete_renderbuffer(s.stencilRbo);

    if (s.quadVao) {
        g_gl.DeleteVertexArrays(1, &s.quadVao);
        s.quadVao = 0;
    }

    s.compositeTexLoc = -1;
    s.compositeFlipLoc = -1;
    s.decodeTexLoc = -1;
    s.width = 0;
    s.height = 0;
    s.captureHasContent = false;
    s.stencilCleared = false;
    s.glInitialized = false;
}

bool query_surface_size(const ContextState &s, int *w, int *h) {
    if (!s.dpy || s.dpy == EGL_NO_DISPLAY || !s.drawSurface || s.drawSurface == EGL_NO_SURFACE) return false;
    if (!g_gl.eglQuerySurface) return false;
    EGLint sw = 0, sh = 0;
    if (!g_gl.eglQuerySurface(s.dpy, s.drawSurface, EGL_WIDTH, &sw) || sw <= 0) return false;
    if (!g_gl.eglQuerySurface(s.dpy, s.drawSurface, EGL_HEIGHT, &sh) || sh <= 0) return false;
    *w = static_cast<int>(sw);
    *h = static_cast<int>(sh);
    return true;
}

std::shared_ptr<ContextState> get_current_state() {
    if (!g_gl.eglGetCurrentContext) {
        return (tls_current && tls_current->ctx != EGL_NO_CONTEXT) ? tls_current : nullptr;
    }
    EGLContext cur = g_gl.eglGetCurrentContext();
    if (cur == EGL_NO_CONTEXT) return nullptr;
    if (tls_current && tls_current->ctx == cur) return tls_current;
    std::lock_guard<std::mutex> lock(g_contexts_mutex);
    auto it = g_contexts.find(cur);
    if (it == g_contexts.end()) return nullptr;
    tls_current = it->second;
    return it->second;
}

void refresh_logical_bindings(const ContextState &s) {
    if (!g_gl.BindFramebuffer) return;
    GLuint draw = s.appDrawFb == 0 ? s.captureFbo : s.appDrawFb;
    GLuint read = s.appReadFb == 0 ? s.captureFbo : s.appReadFb;
    g_gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
    g_gl.BindFramebuffer(GL_READ_FRAMEBUFFER, read);
}

// Restores the snapshotted state but forces the framebuffer bindings to the
// logical application bindings. This matters when a resize replaced captureFbo
// while the snapshot still referenced the deleted handle.
void restore_app_state(const GlStateSnapshot &snapIn, const ContextState &s) {
    GlStateSnapshot snap = snapIn;
    snap.drawFb = static_cast<GLint>(s.appDrawFb == 0 ? s.captureFbo : s.appDrawFb);
    snap.readFb = static_cast<GLint>(s.appReadFb == 0 ? s.captureFbo : s.appReadFb);
    restore_snapshot(snap);
    refresh_logical_bindings(s);
}

bool ensure_resources_preserving_gl_state(ContextState &s, int w, int h, bool preserve) {
    ScopedInternalGuard guard;
    GlStateSnapshot snap;
    take_snapshot(s, snap);
    bool ok = ensure_gl_initialized(s);
    if (ok) ok = ensure_sized_resources(s, w, h, preserve);
    restore_app_state(snap, s);
    return ok;
}

bool ensure_capture_available(ContextState &s) {
    if (s.captureFbo && s.width > 0 && s.height > 0) return true;
    int w = 0, h = 0;
    if (!query_surface_size(s, &w, &h)) return false;
    bool preserve = s.captureFbo != 0 && s.captureHasContent;
    return ensure_resources_preserving_gl_state(s, w, h, preserve);
}

void sync_gpu_cache(ContextState &s, Engine &engine) {
    const uint64_t rev = engine.shaderRevision();
    if (s.lastShaderRevision == rev) return;
    for (auto &kv : s.gpuEffects) {
        if (kv.second) destroy_gpu_effect(*kv.second);
    }
    s.gpuEffects.clear();
    clear_decoded_cache(s);
    s.lastShaderRevision = rev;
}

} // namespace

struct GlRenderer::Impl {};

GlRenderer &GlRenderer::get() {
    static GlRenderer instance;
    return instance;
}

GlRenderer::GlRenderer() : impl_(std::make_unique<Impl>()) {}
GlRenderer::~GlRenderer() = default;

bool GlRenderer::internal_guard_active() { return tls_internal_guard_depth > 0; }

void GlRenderer::push_internal_guard() { ++tls_internal_guard_depth; }

void GlRenderer::pop_internal_guard() {
    if (tls_internal_guard_depth > 0) --tls_internal_guard_depth;
}

void GlRenderer::refresh_api() {
    load_gl_api();
    if (gl_hooks_installed()) refresh_gl_api_hooked_fields();
}

void GlRenderer::on_make_current(EGLDisplay dpy, EGLSurface draw, EGLSurface read, EGLContext ctx, bool success) {
    (void)read;
    if (!success) return;
    load_gl_api();
    if (gl_hooks_installed()) refresh_gl_api_hooked_fields();
    if (ctx == EGL_NO_CONTEXT) {
        tls_current.reset();
        return;
    }
    std::shared_ptr<ContextState> state;
    {
        std::lock_guard<std::mutex> lock(g_contexts_mutex);
        auto it = g_contexts.find(ctx);
        if (it == g_contexts.end()) {
            state = std::make_shared<ContextState>();
            state->dpy = dpy;
            state->ctx = ctx;
            g_contexts.emplace(ctx, state);
        } else {
            state = it->second;
        }
    }
    state->dpy = dpy;
    state->drawSurface = draw;
    tls_current = state;
}

void GlRenderer::on_destroy_context(EGLDisplay dpy, EGLContext ctx) {
    if (!ctx) return;
    std::shared_ptr<ContextState> state;
    bool tls_match = false;
    {
        std::lock_guard<std::mutex> lock(g_contexts_mutex);
        auto it = g_contexts.find(ctx);
        if (it == g_contexts.end()) return;
        state = it->second;
        tls_match = tls_current && tls_current->ctx == ctx;
        g_contexts.erase(it);
    }
    if (tls_match) tls_current.reset();

    EGLContext cur = g_gl.eglGetCurrentContext ? g_gl.eglGetCurrentContext() : EGL_NO_CONTEXT;
    bool is_current = tls_match || (cur == ctx);
    if (is_current) {
        ScopedInternalGuard guard;
        if (g_imgui_backend_active && g_imgui_ctx == ctx) {
            if (state->glInitialized) {
                ImGui_ImplOpenGL3_Shutdown();
            }
            g_imgui_backend_active = false;
            g_imgui_ctx = EGL_NO_CONTEXT;
        }
        if (state && state->glInitialized) {
            destroy_context_objects(*state);
        }
    } else {
        (void)dpy;
        if (state && g_imgui_backend_active && g_imgui_ctx == ctx) {
            // Cannot execute GL deletions without the owning context being current.
            // The driver frees the GPU objects with the context; reset the ImGui
            // backend bookkeeping so a new context can initialize cleanly.
            g_imgui_backend_active = false;
            g_imgui_ctx = EGL_NO_CONTEXT;
            ui::shutdown_context();
        }
        RA_LOGD("GL renderer: context %p destroyed while not current; GPU objects released with context",
                reinterpret_cast<void *>(ctx));
    }
}

GLuint GlRenderer::intercept_bind_framebuffer(GLenum target, GLuint fb) {
    if (!g_gl.BindFramebuffer) return fb;
    auto state = get_current_state();
    if (!state) return fb;

    if (fb == state->captureFbo) fb = 0;

    const bool touchesDraw = (target == GL_FRAMEBUFFER || target == GL_DRAW_FRAMEBUFFER);
    const bool touchesRead = (target == GL_FRAMEBUFFER || target == GL_READ_FRAMEBUFFER);
    if (!touchesDraw && !touchesRead) return fb;

    if (touchesDraw) state->appDrawFb = fb;
    if (touchesRead) state->appReadFb = fb;

    if (fb == 0) {
        if (!ensure_capture_available(*state)) {
            // Fall back to the real default framebuffer; swap handling will be
            // skipped for frames rendered this way (no black-screen risk).
            return 0;
        }
        return state->captureFbo;
    }
    return fb;
}

void GlRenderer::intercept_get_integerv(GLenum pname, GLint *params) {
    if (!params) return;
    if (pname != GL_FRAMEBUFFER_BINDING && pname != GL_DRAW_FRAMEBUFFER_BINDING &&
        pname != GL_READ_FRAMEBUFFER_BINDING) {
        return;
    }
    auto state = get_current_state();
    if (!state || !state->captureFbo) return;
    if (static_cast<GLuint>(*params) == state->captureFbo) {
        *params = 0;
    }
}

void GlRenderer::intercept_viewport(GLint x, GLint y, GLsizei w, GLsizei h) {
    auto state = get_current_state();
    if (!state) return;
    state->lastViewportX = x;
    state->lastViewportY = y;
    state->lastViewportW = w;
    state->lastViewportH = h;

    // Detect surface size changes as early as possible (for example on rotation)
    // so the capture framebuffer is resized before the application draws.
    if (!state->captureFbo || state->appDrawFb != 0 || w <= 0 || h <= 0) return;
    if (w == state->width && h == state->height) return;
    int sw = 0, sh = 0;
    if (!query_surface_size(*state, &sw, &sh)) return;
    if (sw == state->width && sh == state->height) return;
    ensure_resources_preserving_gl_state(*state, sw, sh, state->captureHasContent);
}

void GlRenderer::prepare_app_gl_call() {
    auto state = get_current_state();
    if (!state) return;
    if (state->appDrawFb != 0) return;
    if (!state->captureFbo) {
        if (!ensure_capture_available(*state)) return;
    }
    if (state->captureFbo && g_gl.BindFramebuffer) {
        g_gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, state->captureFbo);
    }
}

void GlRenderer::intercept_clear(GLbitfield mask) {
    auto state = get_current_state();
    if (!state) return;
    if ((mask & GL_COLOR_BUFFER_BIT) && state->captureFbo && state->appDrawFb == 0) {
        state->captureHasContent = true;
    }
}

void GlRenderer::intercept_clear_buffer(GLenum buffer) {
    auto state = get_current_state();
    if (!state) return;
    if (!state->captureFbo || state->appDrawFb != 0) return;
    if (buffer == GL_COLOR ||
        (buffer >= GL_COLOR_ATTACHMENT0 && buffer < GL_COLOR_ATTACHMENT0 + 16)) {
        state->captureHasContent = true;
    }
}

void GlRenderer::intercept_blit_framebuffer(GLbitfield mask) {
    auto state = get_current_state();
    if (!state) return;
    if ((mask & GL_COLOR_BUFFER_BIT) && state->captureFbo && state->appDrawFb == 0) {
        state->captureHasContent = true;
    }
}

void GlRenderer::intercept_draw() {
    auto state = get_current_state();
    if (!state) return;
    if (state->captureFbo && state->appDrawFb == 0) {
        state->captureHasContent = true;
    }
}

bool GlRenderer::has_active_context() const {
    if (!tls_current || tls_current->ctx == EGL_NO_CONTEXT) return false;
    if (g_gl.eglGetCurrentContext) {
        return g_gl.eglGetCurrentContext() == tls_current->ctx;
    }
    return true;
}

bool GlRenderer::on_swap_buffers(EGLDisplay dpy, EGLSurface surface) {
    (void)dpy;
    load_gl_api();
    if (gl_hooks_installed()) refresh_gl_api_hooked_fields();

    auto state = get_current_state();
    if (!state) return false;

    if (g_gl.eglGetCurrentSurface) {
        EGLSurface curDraw = g_gl.eglGetCurrentSurface(EGL_DRAW);
        if (curDraw != surface) return false;
    }
    if (surface && surface != EGL_NO_SURFACE) state->drawSurface = surface;

    int w = 0, h = 0;
    if (!query_surface_size(*state, &w, &h)) return false;

    ScopedInternalGuard guard;
    if (!ensure_gl_initialized(*state)) return false;

    Engine &engine = Engine::get();
    if (!engine.initialized()) engine.init();
    engine.pollExternalConfig();
    engine.ensureResolution(w, h);
    engine.setRendererName("OpenGL ES 3.x");
    engine.tick();

    GlStateSnapshot snap;
    take_snapshot(*state, snap);

    if (!ensure_sized_resources(*state, w, h, state->captureHasContent)) {
        RA_LOGE("GL renderer: failed to prepare %dx%d render resources", w, h);
        if (state->captureFbo && state->captureHasContent) {
            g_gl.BindFramebuffer(GL_READ_FRAMEBUFFER, state->captureFbo);
            g_gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
            g_gl.ReadBuffer(GL_COLOR_ATTACHMENT0);
            g_gl.Disable(GL_SCISSOR_TEST);
            g_gl.BlitFramebuffer(0, 0, state->width, state->height, 0, 0, w, h, GL_COLOR_BUFFER_BIT,
                                 GL_NEAREST);
            restore_app_state(snap, *state);
            return true;
        }
        restore_app_state(snap, *state);
        return false;
    }

    if (!state->captureHasContent) {
        // The application has not rendered into the default framebuffer (for
        // example it only renders to custom FBOs). Do not overwrite the real
        // default framebuffer with an empty capture.
        restore_app_state(snap, *state);
        return false;
    }

    reset_internal_gl_state(snap);

    // 1. Copy the captured frame into sceneTex[0], flipping it into ReShade's
    //    row-0-at-top orientation.
    const int rw = state->width;
    const int rh = state->height;
    {
        g_gl.BindFramebuffer(GL_READ_FRAMEBUFFER, state->captureFbo);
        g_gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, state->blitFbo);
        g_gl.ReadBuffer(GL_COLOR_ATTACHMENT0);
        GLenum att = GL_COLOR_ATTACHMENT0;
        g_gl.DrawBuffers(1, &att);
        bool depthCopied = false;
        if (state->sceneDepthTex) {
            while (g_gl.GetError && g_gl.GetError() != GL_NO_ERROR) {
            }
            g_gl.BlitFramebuffer(0, 0, rw, rh, 0, rh, rw, 0, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT,
                                 GL_NEAREST);
            GLenum err = g_gl.GetError ? g_gl.GetError() : GL_NO_ERROR;
            while (g_gl.GetError && g_gl.GetError() != GL_NO_ERROR) {
            }
            if (err == GL_NO_ERROR) {
                depthCopied = true;
            } else {
                // Depth format mismatch between capture (DEPTH24_STENCIL8) and
                // depth texture (DEPTH_COMPONENT24): clear depth and copy color only.
                g_gl.BindFramebuffer(GL_FRAMEBUFFER, state->blitFbo);
                g_gl.Disable(GL_SCISSOR_TEST);
                g_gl.DepthMask(GL_TRUE);
                g_gl.ClearDepthf(1.0f);
                g_gl.Clear(GL_DEPTH_BUFFER_BIT);
                g_gl.DepthMask(GL_FALSE);
                g_gl.BindFramebuffer(GL_READ_FRAMEBUFFER, state->captureFbo);
                g_gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, state->blitFbo);
                g_gl.ReadBuffer(GL_COLOR_ATTACHMENT0);
                g_gl.DrawBuffers(1, &att);
                g_gl.BlitFramebuffer(0, 0, rw, rh, 0, rh, rw, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
                if (!state->depthBlitFailedLogged) {
                    state->depthBlitFailedLogged = true;
                    RA_LOGW("GL renderer: depth blit from capture to scene failed (err=0x%x); depth effects will see cleared depth",
                            static_cast<unsigned>(err));
                }
            }
        } else {
            g_gl.BlitFramebuffer(0, 0, rw, rh, 0, rh, rw, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
        (void)depthCopied;
    }
    state->sceneVersion[0]++;
    state->sceneDepthVersion++;
    state->stencilCleared = false;
    int currentScene = 0;

    // 2. Build the overlay UI for this frame first so UI interactions (effect
    //    toggles, uniform edits) are already applied when effects are executed.
    bool overlay_ready = false;
    if (!g_imgui_backend_active) {
        ui::create_context();
        if (ImGui_ImplOpenGL3_Init("#version 300 es")) {
            g_imgui_backend_active = true;
            g_imgui_ctx = state->ctx;
            RA_LOGI("GL renderer: ImGui OpenGL3 backend initialized");
        } else {
            RA_LOGE("GL renderer: ImGui_ImplOpenGL3_Init failed");
        }
    }
    if (g_imgui_backend_active && g_imgui_ctx == state->ctx) {
        ImGui_ImplOpenGL3_NewFrame();
        ui::begin_frame(static_cast<float>(w), static_cast<float>(h));
        ui::draw();
        ImGui::Render();
        overlay_ready = true;
    }

    // 3. Execute the enabled ReShade effects chain.
    {
        std::lock_guard<std::recursive_mutex> lock(engine.mutex());
        sync_gpu_cache(*state, engine);
        if (engine.globalEnabled()) {
            for (EffectSlot &slot : engine.effects()) {
                if (!slot.enabled || !slot.compiled.ok) continue;
                const uint64_t key = slot.compiled.revisionHash;
                auto it = state->gpuEffects.find(key);
                if (it == state->gpuEffects.end()) {
                    std::shared_ptr<GpuEffect> gpu;
                    create_gpu_effect(*state, slot.compiled, gpu);
                    if (!gpu) {
                        gpu = std::make_shared<GpuEffect>();
                        gpu->hash = key;
                    }
                    it = state->gpuEffects.emplace(key, std::move(gpu)).first;
                }
                if (it != state->gpuEffects.end() && it->second && it->second->valid) {
                    execute_effect(*state, slot, *it->second, currentScene);
                }
            }
        }
    }

    // 4. Composite the final scene to the real default framebuffer. The scene
    //    texture stores row 0 at the top, so the composite shader flips Y.
    composite_to_default_fb(*state, state->sceneTex[currentScene], true, w, h);

    // 5. Render the ImGui draw lists on top of the composite.
    if (overlay_ready) {
        if (ImDrawData *drawData = ImGui::GetDrawData()) {
            ImGui_ImplOpenGL3_RenderDrawData(drawData);
        }
    }

    restore_app_state(snap, *state);
    state->frameCount++;
    return true;
}

} // namespace ra::gl
