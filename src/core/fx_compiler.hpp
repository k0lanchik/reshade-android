#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace ra {

struct UniformUi {
    std::string label;
    std::string category;
    std::string tooltip;
    std::string type;
    std::string items;
    bool hasMin = false;
    bool hasMax = false;
    bool hasStep = false;
    std::array<float, 4> minv {0, 0, 0, 0};
    std::array<float, 4> maxv {1, 1, 1, 1};
    std::array<float, 4> step {0, 0, 0, 0};
};

struct UniformDesc {
    std::string name;       // unique_name (stable key, e.g. V_xContrast)
    std::string sourceName; // original ReShade name (e.g. Contrast)
    std::string displayName;
    enum class Base { Bool, Int, UInt, Float } base = Base::Float;
    int rows = 1;
    int cols = 1;
    bool isArray = false;
    bool isMatrix = false;
    int arrayLength = 1;
    uint32_t offset = 0;
    uint32_t size = 0;
    UniformUi ui;

    int components() const { return rows * cols; }
    bool isFloatingPoint() const { return base == Base::Float; }
    bool isBool() const { return base == Base::Bool; }
    bool isIntegral() const { return base != Base::Float; }
};

struct TextureDesc {
    std::string name;
    std::string uniqueName;
    std::string semantic;
    std::string source;
    std::string sourcePath;
    bool renderTarget = false;
    uint32_t width = 1;
    uint32_t height = 1;
    uint32_t levels = 1;
    int format = 0;
    bool mipmapped = false;
};

struct SamplerDesc {
    std::string name;
    std::string uniqueName;
    std::string textureName;
    int textureIndex = -1;
    int filter = 0x15;
    int addressU = 3;
    int addressV = 3;
    int addressW = 3;
    float minLod = -3.402823466e+38f;
    float maxLod = 3.402823466e+38f;
    float lodBias = 0.0f;
    bool srgb = false;
};

struct TextureBindingDesc {
    int samplerIndex = -1;
    uint32_t binding = 0;
    bool srgb = false;
};

struct SamplerBindingDesc {
    int samplerIndex = -1;
    uint32_t binding = 0;
};

struct PassDesc {
    std::string name;
    std::string vsEntry;
    std::string psEntry;
    std::string csEntry;
    std::string renderTargets[8];
    bool hasRenderTarget = false; // any renderTargets entry non-empty (final pass writes backbuffer when none)
    bool generateMipmaps = true;
    bool clearRenderTargets = false;
    bool blendEnable[8] = {};
    int sourceColorBlend[8] = {};
    int destColorBlend[8] = {};
    int colorBlendOp[8] = {};
    int sourceAlphaBlend[8] = {};
    int destAlphaBlend[8] = {};
    int alphaBlendOp[8] = {};
    bool srgbWriteEnable = false;
    uint32_t renderTargetWriteMask[8] = {};
    bool stencilEnable = false;
    uint8_t stencilReadMask = 0xFF;
    uint8_t stencilWriteMask = 0xFF;
    uint8_t stencilReference = 0;
    int stencilFunc = 7; // always
    int stencilPassOp = 1; // keep
    int stencilFailOp = 1;
    int stencilDepthFailOp = 1;
    int topology = 4;
    uint32_t numVertices = 3;
    uint32_t viewportWidth = 0;
    uint32_t viewportHeight = 0;
    std::vector<TextureBindingDesc> textureBindings;
    std::vector<SamplerBindingDesc> samplerBindings;
    std::vector<uint32_t> storageBindings;
};

struct TechniqueDesc {
    std::string name;
    std::vector<PassDesc> passes;
};

struct EntryPointDesc {
    // Canonical name in the style of the GLSL code generator (e.g. "E_xCASPass").
    // Technique passes in the parsed effect module refer to entry points by this name.
    std::string name;
    // Accurate entry point name embedded in the SPIR-V binary (e.g. "E__CASPass").
    // The native SPIR-V code generator does not apply the GLSL identifier escaping.
    std::string spirvEntry;
    enum class Stage { Vertex, Pixel, Compute, Unknown } stage = Stage::Unknown;
    std::vector<uint8_t> spirv;
    std::string glesSource;
};

struct CompiledEffect {
    bool ok = false;
    std::string error;
    std::string name;
    std::string filePath;
    std::string techniqueName;

    std::vector<UniformDesc> uniforms;
    uint32_t uniformBufferSize = 0; // aligned to 16
    std::vector<uint8_t> initialUniformData;

    std::vector<TextureDesc> textures;
    std::vector<SamplerDesc> samplers;
    std::vector<TechniqueDesc> techniques;
    std::vector<EntryPointDesc> entryPoints;

    int findTexture(const std::string &uniqueName) const;
    int findEntryPoint(const std::string &name) const;

    // 32-byte shader hash used for caching/logging.
    uint64_t revisionHash = 0;
};

struct CompileOptions {
    int bufferWidth = 1920;
    int bufferHeight = 1080;
    std::vector<std::string> includeDirs;
    std::vector<std::string> textureDirs;
    int rendererId = 0x20000; // Vulkan-style renderer id so shaders select textureGather / modern paths
    int vendorId = 0x13B5;    // ARM
    int deviceId = 0;
    int applicationId = 0;
};

// Full real compilation pipeline:
//   .fx -> ReShade FX preprocessor/parser -> ReShade GLSL codegen
//       -> glslang (GLSL 450 -> SPIR-V) -> SPIRV-Cross (GLSL ES 3.20)
//   .fx -> ReShade FX parser -> ReShade native SPIR-V codegen (Vulkan 1.0)
bool compile_fx_file(const std::string &fxPath, const CompileOptions &options, CompiledEffect &out);
bool compile_fx_source(const std::string &fxName, const std::string &source, const CompileOptions &options,
                       CompiledEffect &out);

// Compiles a plain GLSL 450 shader (used for the Vulkan full-screen composite) to SPIR-V.
bool compile_glsl_to_spirv(bool vertexStage, const std::string &glsl, const std::string &debugName,
                           std::vector<uint8_t> &spirvOut, std::string &error);

// Uniform buffer accessors implementing ReShade's std140 packing rules.
// compIndex counts logical scalar components over all array elements.
float uniform_read_float(const UniformDesc &u, const std::vector<uint8_t> &data, int compIndex);
int32_t uniform_read_int(const UniformDesc &u, const std::vector<uint8_t> &data, int compIndex);
bool uniform_read_bool(const UniformDesc &u, const std::vector<uint8_t> &data, int compIndex);
void uniform_write_float(const UniformDesc &u, std::vector<uint8_t> &data, int compIndex, float value);
void uniform_write_int(const UniformDesc &u, std::vector<uint8_t> &data, int compIndex, int32_t value);
void uniform_write_bool(const UniformDesc &u, std::vector<uint8_t> &data, int compIndex, bool value);

} // namespace ra
