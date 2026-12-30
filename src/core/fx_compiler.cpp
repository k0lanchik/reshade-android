#include "core/fx_compiler.hpp"

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <sstream>
#include <unordered_map>

#include "core/config.hpp"
#include "core/log.hpp"

#include "effect_codegen.hpp"
#include "effect_parser.hpp"
#include "effect_preprocessor.hpp"

#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <SPIRV/GlslangToSpv.h>
#include <spirv_glsl.hpp>

namespace ra {

namespace {

std::once_flag g_glslang_once;

void ensure_glslang() {
    std::call_once(g_glslang_once, []() {
        glslang::InitializeProcess();
    });
}

std::string lower(std::string s) {
    for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string find_case_insensitive(const std::string &dir, const std::string &fileName) {
    std::string direct = dir + "/" + fileName;
    if (file_exists(direct)) return direct;
    DIR *d = ::opendir(dir.c_str());
    if (!d) return {};
    std::string lowerName = lower(fileName);
    std::string found;
    while (dirent *e = ::readdir(d)) {
        if (lower(e->d_name) == lowerName) {
            found = dir + "/" + e->d_name;
            break;
        }
    }
    ::closedir(d);
    return found;
}

std::string resolve_shader_file(const std::string &name, const std::string &fxDir,
                                const std::vector<std::string> &dirs) {
    if (name.empty()) return {};
    if (name[0] == '/') return file_exists(name) ? name : std::string();
    auto tryDir = [&](const std::string &dir) -> std::string {
        if (dir.empty()) return {};
        std::string r = find_case_insensitive(dir, name);
        if (!r.empty()) return r;
        size_t slash = name.find('/');
        if (slash != std::string::npos) {
            std::string sub = dir + "/" + name.substr(0, slash);
            r = find_case_insensitive(sub, name.substr(slash + 1));
            if (!r.empty()) return r;
        }
        return {};
    };
    if (std::string r = tryDir(fxDir); !r.empty()) return r;
    for (const auto &dir : dirs) {
        if (std::string r = tryDir(dir); !r.empty()) return r;
    }
    // Also try the parent directory of the effect (common layout: Shaders/../Textures).
    if (std::string r = tryDir(fxDir + "/../Textures"); !r.empty()) return r;
    if (std::string r = tryDir(fxDir + "/../Shaders"); !r.empty()) return r;
    return {};
}

const reshadefx::effect::annotation *find_annotation(const std::vector<reshadefx::effect::annotation> &list,
                                                      const char *name) {
    for (const auto &a : list) {
        if (a.name == name) return &a;
    }
    return nullptr;
}

std::string annotation_string(const std::vector<reshadefx::effect::annotation> &list, const char *name) {
    const auto *a = find_annotation(list, name);
    if (!a) return {};
    if (a->type.is_string()) return a->value.string_data;
    if (a->type.is_floating_point()) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%g", a->value.as_float[0]);
        return buf;
    }
    if (a->type.is_signed()) return std::to_string(a->value.as_int[0]);
    return std::to_string(a->value.as_uint[0]);
}

bool annotation_numbers(const std::vector<reshadefx::effect::annotation> &list, const char *name,
                        std::array<float, 4> &out, int &count) {
    const auto *a = find_annotation(list, name);
    if (!a) return false;
    count = static_cast<int>(std::min<unsigned int>(a->type.components(), 4));
    if (count <= 0) count = 1;
    out = {0, 0, 0, 0};
    for (int i = 0; i < count; ++i) {
        if (a->type.is_floating_point()) out[i] = a->value.as_float[i];
        else if (a->type.is_signed()) out[i] = static_cast<float>(a->value.as_int[i]);
        else out[i] = static_cast<float>(a->value.as_uint[i]);
    }
    return true;
}

UniformDesc::Base map_uniform_base(reshadefx::type::datatype base) {
    switch (base) {
        case reshadefx::type::t_bool: return UniformDesc::Base::Bool;
        case reshadefx::type::t_int:
        case reshadefx::type::t_min16int: return UniformDesc::Base::Int;
        case reshadefx::type::t_uint:
        case reshadefx::type::t_min16uint: return UniformDesc::Base::UInt;
        default: return UniformDesc::Base::Float;
    }
}

void fill_minmax(std::array<float, 4> &dst, const std::array<float, 4> &src, int count, int components) {
    for (int i = 0; i < 4; ++i) {
        int si = (components > 1 && count >= components) ? std::min(i, count - 1) : 0;
        if (count == 1) dst[i] = src[0];
        else if (i < count) dst[i] = src[i];
        else dst[i] = src[si];
    }
}

uint32_t align16(uint32_t v) { return (v + 15u) & ~15u; }

uint32_t uniform_component_offset(const UniformDesc &u, int comp) {
    if (comp < 0) comp = 0;
    int totalComponents = u.components();
    if (totalComponents <= 0) totalComponents = 1;
    int a = comp / totalComponents;
    int inside = comp % totalComponents;
    if (u.isArray && a >= u.arrayLength) a = u.arrayLength - 1;
    if (u.isMatrix) {
        int row = inside / u.cols;
        int col = inside % u.cols;
        return u.offset + static_cast<uint32_t>((a * u.rows * 4 + row * 4 + col) * 4);
    }
    if (u.isArray) {
        // Every array element is padded to a 16 byte boundary by ReShade's std140 layout.
        return u.offset + static_cast<uint32_t>((a * 4 + inside) * 4);
    }
    return u.offset + static_cast<uint32_t>(inside * 4);
}

uint32_t read_u32(const std::vector<uint8_t> &data, uint32_t off) {
    uint32_t v = 0;
    if (off + 4 <= data.size()) std::memcpy(&v, data.data() + off, 4);
    return v;
}

void write_u32(std::vector<uint8_t> &data, uint32_t off, uint32_t v) {
    if (off + 4 <= data.size()) std::memcpy(data.data() + off, &v, 4);
}

void pack_constant_element(const UniformDesc &u, int elementIndex, const reshadefx::constant &c,
                           std::vector<uint8_t> &data) {
    auto raw = [&](int comp) -> uint32_t {
        if (u.base == UniformDesc::Base::Float) {
            float f = comp < 16 ? c.as_float[comp] : 0.0f;
            uint32_t bits = 0;
            std::memcpy(&bits, &f, 4);
            return bits;
        }
        if (u.base == UniformDesc::Base::Bool) {
            return c.as_uint[comp] != 0 ? 1u : 0u;
        }
        return c.as_uint[comp];
    };
    if (u.isMatrix) {
        for (int row = 0; row < u.rows; ++row) {
            for (int col = 0; col < u.cols; ++col) {
                uint32_t off = u.offset + static_cast<uint32_t>(((elementIndex * u.rows * 4) + row * 4 + col) * 4);
                write_u32(data, off - (u.isArray ? 0 : 0), raw(row * u.cols + col));
            }
        }
        // For non-array matrices elementIndex == 0 and formula reduces to offset + (row*4+col)*4.
        return;
    }
    if (u.isArray) {
        for (int k = 0; k < u.components(); ++k) {
            uint32_t off = u.offset + static_cast<uint32_t>((elementIndex * 4 + k) * 4);
            write_u32(data, off, raw(k));
        }
    } else {
        for (int k = 0; k < u.components(); ++k) {
            write_u32(data, u.offset + static_cast<uint32_t>(k * 4), raw(k));
        }
    }
}

uint64_t fnv1a(uint64_t h, const void *data, size_t len) {
    const auto *p = static_cast<const uint8_t *>(data);
    for (size_t i = 0; i < len; ++i) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

std::string entry_name(const std::pair<std::string, reshadefx::shader_type> &ep) { return ep.first; }

// The GLSL code generator escapes every symbol name through its local 'escape_name'
// helper (see effect_codegen_glsl.cpp), which turns namespace separators "__" into
// "_x" and avoids trailing underscores. The native SPIR-V code generator leaves the
// unique names untouched, so map them back to the GLSL spelling for metadata lookups.
std::string glsl_escaped_name(std::string name) {
    if (name.empty()) return name;
    for (size_t pos = 0; (pos = name.find("__", pos)) != std::string::npos;) {
        name.replace(pos, 2, "_x");
    }
    if (name.back() == '_') name.push_back('x');
    return name;
}

reshadefx::shader_type find_stage(const reshadefx::effect::effect_module &mod, const std::string &name) {
    for (const auto &ep : mod.entry_points) {
        if (ep.first == name) return ep.second;
    }
    return reshadefx::shader_type::unknown;
}

} // namespace

int CompiledEffect::findTexture(const std::string &uniqueName) const {
    for (size_t i = 0; i < textures.size(); ++i) {
        if (textures[i].uniqueName == uniqueName || textures[i].name == uniqueName) return static_cast<int>(i);
    }
    return -1;
}

int CompiledEffect::findEntryPoint(const std::string &name) const {
    for (size_t i = 0; i < entryPoints.size(); ++i) {
        if (entryPoints[i].name == name) return static_cast<int>(i);
    }
    return -1;
}

float uniform_read_float(const UniformDesc &u, const std::vector<uint8_t> &data, int compIndex) {
    uint32_t bits = read_u32(data, uniform_component_offset(u, compIndex));
    float f = 0.0f;
    std::memcpy(&f, &bits, 4);
    return f;
}

int32_t uniform_read_int(const UniformDesc &u, const std::vector<uint8_t> &data, int compIndex) {
    uint32_t bits = read_u32(data, uniform_component_offset(u, compIndex));
    int32_t v = 0;
    std::memcpy(&v, &bits, 4);
    return v;
}

bool uniform_read_bool(const UniformDesc &u, const std::vector<uint8_t> &data, int compIndex) {
    return read_u32(data, uniform_component_offset(u, compIndex)) != 0;
}

void uniform_write_float(const UniformDesc &u, std::vector<uint8_t> &data, int compIndex, float value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, 4);
    write_u32(data, uniform_component_offset(u, compIndex), bits);
}

void uniform_write_int(const UniformDesc &u, std::vector<uint8_t> &data, int compIndex, int32_t value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, 4);
    write_u32(data, uniform_component_offset(u, compIndex), bits);
}

void uniform_write_bool(const UniformDesc &u, std::vector<uint8_t> &data, int compIndex, bool value) {
    write_u32(data, uniform_component_offset(u, compIndex), value ? 1u : 0u);
}

bool compile_glsl_to_spirv(bool vertexStage, const std::string &glsl, const std::string &debugName,
                           std::vector<uint8_t> &spirvOut, std::string &error) {
    ensure_glslang();
    const EShLanguage stage = vertexStage ? EShLangVertex : EShLangFragment;
    glslang::TShader shader(stage);
    const char *src = glsl.c_str();
    shader.setStrings(&src, 1);
    shader.setEnvInput(glslang::EShSourceGlsl, stage, glslang::EShClientVulkan, 100);
    shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_0);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
    if (!shader.parse(GetDefaultResources(), 450, false, EShMsgDefault)) {
        error = "glslang failed for " + debugName + ": " + shader.getInfoLog();
        return false;
    }
    // Linking is mandatory before SPIR-V generation: it resolves implicitly
    // sized arrays (including built-in blocks) and validates the single stage.
    // Skipping it can leave unsized array types in the module, which makes
    // glslang emit SPV_EXT_descriptor_indexing / RuntimeDescriptorArrayEXT for
    // otherwise trivial shaders and breaks SPIRV-Cross GLSL ES output.
    glslang::TProgram program;
    program.addShader(&shader);
    if (!program.link(EShMsgDefault)) {
        error = "glslang link failed for " + debugName + ": " + program.getInfoLog();
        return false;
    }
    std::vector<uint32_t> words;
    spv::SpvBuildLogger logger;
    glslang::GlslangToSpv(*program.getIntermediate(stage), words, &logger);
    if (words.empty()) {
        error = "glslang produced no SPIR-V for " + debugName + ": " + logger.getAllMessages();
        return false;
    }
    if (!logger.getAllMessages().empty()) {
        RA_LOGD("glslang %s: %s", debugName.c_str(), logger.getAllMessages().c_str());
    }
    spirvOut.resize(words.size() * 4);
    std::memcpy(spirvOut.data(), words.data(), spirvOut.size());
    return true;
}

static bool compile_glsl_to_gles(const std::string &glsl430, bool vertex, const std::string &debugName,
                                 std::string &glesOut, std::vector<uint8_t> *spirvOut, std::string &error) {
    std::string src = glsl430;
    size_t ver = src.find("#version 430");
    if (ver != std::string::npos) src.replace(ver, 12, "#version 450");

    std::vector<uint8_t> tmpSpirv;
    std::vector<uint8_t> &spv = spirvOut ? *spirvOut : tmpSpirv;
    if (!compile_glsl_to_spirv(vertex, src, debugName, spv, error)) return false;

    ensure_glslang();
    std::vector<uint32_t> words(spv.size() / 4);
    std::memcpy(words.data(), spv.data(), words.size() * 4);
    try {
        spirv_cross::CompilerGLSL cross(std::move(words));
        spirv_cross::CompilerGLSL::Options opts = cross.get_common_options();
        opts.version = 320;
        opts.es = true;
        opts.vulkan_semantics = false;
        opts.emit_push_constant_as_uniform_buffer = false;
        opts.enable_420pack_extension = false;
        cross.set_common_options(opts);
        glesOut = cross.compile();
    } catch (const std::exception &e) {
        error = "SPIRV-Cross failed for " + debugName + ": " + e.what();
        return false;
    }
    return true;
}

static bool append_preprocessed(const std::string &fxPath, const std::string &fxSource,
                                const CompileOptions &options, const std::vector<std::string> &includeDirs,
                                std::string &preprocessed, std::string &errors) {
    reshadefx::preprocessor pp;
    pp.add_macro_definition("__RESHADE__", "61001");
    pp.add_macro_definition("__RESHADE_PERMUTATION__", "0");
    pp.add_macro_definition("__RESHADE_PERFORMANCE_MODE__", "0");
    pp.add_macro_definition("__VENDOR__", std::to_string(options.vendorId));
    pp.add_macro_definition("__DEVICE__", std::to_string(options.deviceId));
    pp.add_macro_definition("__RENDERER__", std::to_string(options.rendererId));
    pp.add_macro_definition("__APPLICATION__", std::to_string(options.applicationId));
    pp.add_macro_definition("BUFFER_WIDTH", std::to_string(options.bufferWidth));
    pp.add_macro_definition("BUFFER_HEIGHT", std::to_string(options.bufferHeight));
    pp.add_macro_definition("BUFFER_RCP_WIDTH", "(1.0 / BUFFER_WIDTH)");
    pp.add_macro_definition("BUFFER_RCP_HEIGHT", "(1.0 / BUFFER_HEIGHT)");
    pp.add_macro_definition("BUFFER_COLOR_SPACE", "0");
    pp.add_macro_definition("BUFFER_COLOR_FORMAT", "28");
    pp.add_macro_definition("BUFFER_COLOR_BIT_DEPTH", "8");
    for (const auto &dir : includeDirs) pp.add_include_path(dir);
    pp.append_string(
        "#define tex2Doffset(s, coords, offset) tex2D(s, coords, offset)\n"
        "#define tex2Dlodoffset(s, coords, offset) tex2Dlod(s, coords, offset)\n"
        "#define tex2Dgather(s, t, c) tex2Dgather##c(s, t)\n"
        "#define tex2Dgatheroffset(s, t, o, c) tex2Dgather##c(s, t, o)\n"
        "#define tex2Dgather0 tex2DgatherR\n"
        "#define tex2Dgather1 tex2DgatherG\n"
        "#define tex2Dgather2 tex2DgatherB\n"
        "#define tex2Dgather3 tex2DgatherA\n");
    bool ok = false;
    if (!fxSource.empty() || fxPath.empty()) {
        ok = pp.append_string(fxSource);
    } else {
        ok = pp.append_file(fxPath);
    }
    errors = pp.errors();
    preprocessed = pp.output();
    return ok;
}

static bool extract_module_metadata(const reshadefx::effect::effect_module &mod, const std::string &fxDir,
                                    const CompileOptions &options, CompiledEffect &out, std::string &error) {
    // ---- textures ----
    for (const auto &t : mod.textures) {
        TextureDesc d;
        d.name = t.name;
        d.uniqueName = t.unique_name.empty() ? t.name : t.unique_name;
        d.semantic = t.semantic;
        d.renderTarget = t.render_target;
        d.width = t.width;
        d.height = t.height;
        d.levels = t.levels;
        d.format = static_cast<int>(t.format);
        d.source = annotation_string(t.annotations, "source");
        if (!d.renderTarget && d.semantic.empty() && !d.source.empty()) {
            std::vector<std::string> dirs = options.textureDirs;
            dirs.insert(dirs.end(), options.includeDirs.begin(), options.includeDirs.end());
            d.sourcePath = resolve_shader_file(d.source, fxDir, dirs);
            if (d.sourcePath.empty()) {
                error = "texture source '" + d.source + "' for texture '" + d.name + "' not found";
                return false;
            }
        }
        out.textures.push_back(std::move(d));
    }

    // ---- samplers ----
    for (const auto &s : mod.samplers) {
        SamplerDesc d;
        d.name = s.name;
        d.uniqueName = s.unique_name.empty() ? s.name : s.unique_name;
        d.textureName = s.texture_name;
        d.filter = static_cast<int>(s.filter);
        d.addressU = static_cast<int>(s.address_u);
        d.addressV = static_cast<int>(s.address_v);
        d.addressW = static_cast<int>(s.address_w);
        d.minLod = s.min_lod;
        d.maxLod = s.max_lod;
        d.lodBias = s.lod_bias;
        d.srgb = s.srgb;
        d.textureIndex = out.findTexture(d.textureName);
        out.samplers.push_back(std::move(d));
    }

    // ---- uniforms ----
    out.uniformBufferSize = align16(mod.total_uniform_size);
    if (out.uniformBufferSize == 0) out.uniformBufferSize = 16;
    out.initialUniformData.assign(out.uniformBufferSize, 0);
    for (const auto &u : mod.uniforms) {
        if (!u.type.is_numeric()) continue;
        UniformDesc d;
        d.name = u.unique_name.empty() ? u.name : u.unique_name;
        d.sourceName = u.name;
        d.base = map_uniform_base(u.type.base);
        d.rows = static_cast<int>(u.type.rows);
        d.cols = static_cast<int>(u.type.cols);
        d.isArray = u.type.is_array();
        d.isMatrix = u.type.is_matrix();
        d.arrayLength = d.isArray ? static_cast<int>(u.type.array_length) : 1;
        d.offset = u.offset;
        d.size = u.size;

        const int comps = std::max(1, d.components());
        d.ui.category = annotation_string(u.annotations, "ui_category");
        d.ui.label = annotation_string(u.annotations, "ui_label");
        d.ui.tooltip = annotation_string(u.annotations, "ui_tooltip");
        d.ui.type = annotation_string(u.annotations, "ui_type");
        d.ui.items = annotation_string(u.annotations, "ui_items");
        if (d.ui.type.empty() && !d.ui.items.empty()) d.ui.type = "combo";
        std::array<float, 4> vals {};
        int cnt = 0;
        if (annotation_numbers(u.annotations, "ui_min", vals, cnt)) {
            d.ui.hasMin = true;
            fill_minmax(d.ui.minv, vals, cnt, comps);
        }
        if (annotation_numbers(u.annotations, "ui_max", vals, cnt)) {
            d.ui.hasMax = true;
            fill_minmax(d.ui.maxv, vals, cnt, comps);
        }
        if (annotation_numbers(u.annotations, "ui_step", vals, cnt)) {
            d.ui.hasStep = true;
            fill_minmax(d.ui.step, vals, cnt, comps);
        }
        d.displayName = !d.ui.label.empty() ? d.ui.label : (!d.sourceName.empty() ? d.sourceName : d.name);
        out.uniforms.push_back(d);

        if (u.has_initializer_value) {
            const reshadefx::constant &init = u.initializer_value;
            if (d.isArray) {
                for (int a = 0; a < d.arrayLength; ++a) {
                    if (static_cast<size_t>(a) < init.array_data.size()) {
                        pack_constant_element(d, a, init.array_data[a], out.initialUniformData);
                    } else {
                        pack_constant_element(d, a, init, out.initialUniformData);
                    }
                }
            } else {
                pack_constant_element(d, 0, init, out.initialUniformData);
            }
        }
    }

    // ---- techniques / passes ----
    for (const auto &t : mod.techniques) {
        TechniqueDesc td;
        td.name = t.name;
        for (const auto &p : t.passes) {
            PassDesc pd;
            pd.name = p.name;
            pd.vsEntry = p.vs_entry_point;
            pd.psEntry = p.ps_entry_point;
            pd.csEntry = p.cs_entry_point;
            for (int i = 0; i < 8; ++i) {
                pd.renderTargets[i] = p.render_target_names[i];
                if (!pd.renderTargets[i].empty()) pd.hasRenderTarget = true;
                pd.blendEnable[i] = p.blend_enable[i];
                pd.sourceColorBlend[i] = static_cast<int>(p.source_color_blend_factor[i]);
                pd.destColorBlend[i] = static_cast<int>(p.dest_color_blend_factor[i]);
                pd.colorBlendOp[i] = static_cast<int>(p.color_blend_op[i]);
                pd.sourceAlphaBlend[i] = static_cast<int>(p.source_alpha_blend_factor[i]);
                pd.destAlphaBlend[i] = static_cast<int>(p.dest_alpha_blend_factor[i]);
                pd.alphaBlendOp[i] = static_cast<int>(p.alpha_blend_op[i]);
                pd.renderTargetWriteMask[i] = p.render_target_write_mask[i];
            }
            pd.generateMipmaps = p.generate_mipmaps;
            pd.clearRenderTargets = p.clear_render_targets;
            pd.srgbWriteEnable = p.srgb_write_enable;
            pd.stencilEnable = p.stencil_enable;
            pd.stencilReadMask = p.stencil_read_mask;
            pd.stencilWriteMask = p.stencil_write_mask;
            pd.stencilReference = p.stencil_reference_value;
            pd.stencilFunc = static_cast<int>(p.stencil_comparison_func);
            pd.stencilPassOp = static_cast<int>(p.stencil_pass_op);
            pd.stencilFailOp = static_cast<int>(p.stencil_fail_op);
            pd.stencilDepthFailOp = static_cast<int>(p.stencil_depth_fail_op);
            pd.topology = static_cast<int>(p.topology);
            pd.numVertices = p.num_vertices;
            pd.viewportWidth = p.viewport_width;
            pd.viewportHeight = p.viewport_height;
            for (const auto &b : p.texture_bindings) {
                TextureBindingDesc tb;
                tb.samplerIndex = static_cast<int>(b.index);
                tb.binding = b.entry_point_binding;
                tb.srgb = b.srgb;
                pd.textureBindings.push_back(tb);
            }
            for (const auto &b : p.sampler_bindings) {
                SamplerBindingDesc sb;
                sb.samplerIndex = static_cast<int>(b.index);
                sb.binding = b.entry_point_binding;
                pd.samplerBindings.push_back(sb);
            }
            for (const auto &b : p.storage_bindings) {
                pd.storageBindings.push_back(b.entry_point_binding);
            }
            if (p.generate_mipmaps) {
                for (int i = 0; i < 8; ++i) {
                    int ti = out.findTexture(pd.renderTargets[i]);
                    if (ti >= 0) out.textures[ti].mipmapped = true;
                }
            }
            td.passes.push_back(std::move(pd));
        }
        if (out.techniqueName.empty()) out.techniqueName = td.name;
        out.techniques.push_back(std::move(td));
    }
    if (out.techniques.empty() || out.techniques[0].passes.empty()) {
        error = "effect contains no technique with a render pass";
        return false;
    }
    return true;
}

static bool compile_internal(const std::string &fxName, const std::string &fxPath, const std::string &fxSource,
                             const CompileOptions &options, CompiledEffect &out) {
    out = CompiledEffect();
    out.name = fxName;
    out.filePath = fxPath;

    const std::string fxDir = fxPath.empty() ? std::string(".") : dir_name(fxPath);
    std::vector<std::string> includeDirs;
    if (!fxPath.empty()) includeDirs.push_back(fxDir);
    for (const auto &d : options.includeDirs) includeDirs.push_back(d);
    for (const auto &d : options.textureDirs) includeDirs.push_back(d);

    std::string preprocessed, ppErrors;
    if (!append_preprocessed(fxPath, fxSource, options, includeDirs, preprocessed, ppErrors)) {
        out.error = "preprocessor: " + ppErrors;
        return false;
    }
    if (!ppErrors.empty()) {
        // ReShade's preprocessor warnings are still useful, but only fail on actual append failure.
        RA_LOGD("FX preprocess %s: %s", fxName.c_str(), ppErrors.c_str());
    }

    // ---- GLSL codegen pass: metadata + GLSL ES 3.20 via glslang/SPIRV-Cross ----
    {
        reshadefx::parser parser;
        // vulkan_semantics=true gives explicit descriptor bindings, which survive the
        // GLSL -> SPIR-V -> GLSL ES 3.20 round-trip as layout(binding=N).
        parser.set_codegen_glsl(true, false, false, false, true);
        if (!parser.parse(preprocessed)) {
            out.error = "parser: " + parser.errors();
            return false;
        }
        const reshadefx::codegen *cg = parser.output();
        if (!cg) {
            out.error = "parser produced no codegen output";
            return false;
        }
        const auto &mod = cg->module();
        std::string metaErr;
        if (!extract_module_metadata(mod, fxDir, options, out, metaErr)) {
            out.error = metaErr;
            return false;
        }

        for (const auto &ep : mod.entry_points) {
            EntryPointDesc desc;
            desc.name = ep.first;
            desc.stage = ep.second == reshadefx::shader_type::vertex ? EntryPointDesc::Stage::Vertex
                       : ep.second == reshadefx::shader_type::pixel ? EntryPointDesc::Stage::Pixel
                       : ep.second == reshadefx::shader_type::compute ? EntryPointDesc::Stage::Compute
                       : EntryPointDesc::Stage::Unknown;
            std::string glsl, assembly, errs;
            if (!cg->assemble_code_for_entry_point(ep.first, glsl, assembly, errs)) {
                out.error = "assemble GLSL failed for " + ep.first + ": " + errs;
                return false;
            }
            if (desc.stage == EntryPointDesc::Stage::Unknown) {
                out.error = "unsupported entry point stage for " + ep.first;
                return false;
            }
            const bool vertex = desc.stage == EntryPointDesc::Stage::Vertex;
            std::string err;
            if (!compile_glsl_to_gles(glsl, vertex, fxName + ":" + ep.first, desc.glesSource, nullptr, err)) {
                out.error = err;
                return false;
            }
            if (desc.stage == EntryPointDesc::Stage::Compute) {
                // GLSL ES compute shaders need ES 3.10+; SPIRV-Cross 320 output remains valid there.
                RA_LOGW("effect %s uses compute entry point %s (not executed by this renderer)",
                        fxName.c_str(), ep.first.c_str());
            }
            out.entryPoints.push_back(std::move(desc));
        }
    }

    // ---- Native SPIR-V codegen pass (Vulkan 1.0 compatible SPIR-V) ----
    {
        reshadefx::parser parser;
        parser.set_codegen_spirv(true, false, false, false, false);
        if (!parser.parse(preprocessed)) {
            out.error = "SPIR-V parser: " + parser.errors();
            return false;
        }
        const reshadefx::codegen *cg = parser.output();
        if (!cg) {
            out.error = "SPIR-V parser produced no codegen output";
            return false;
        }
        const auto &mod = cg->module();
        for (const auto &ep : mod.entry_points) {
            std::string binary, assembly, errs;
            if (!cg->assemble_code_for_entry_point(ep.first, binary, assembly, errs)) {
                out.error = "assemble SPIR-V failed for " + ep.first + ": " + errs;
                return false;
            }
            const std::string canonical = glsl_escaped_name(ep.first);
            int idx = out.findEntryPoint(canonical);
            if (idx < 0) {
                EntryPointDesc desc;
                desc.name = canonical;
                desc.spirvEntry = ep.first;
                desc.stage = ep.second == reshadefx::shader_type::vertex ? EntryPointDesc::Stage::Vertex
                           : ep.second == reshadefx::shader_type::pixel ? EntryPointDesc::Stage::Pixel
                           : ep.second == reshadefx::shader_type::compute ? EntryPointDesc::Stage::Compute
                           : EntryPointDesc::Stage::Unknown;
                out.entryPoints.push_back(std::move(desc));
                idx = static_cast<int>(out.entryPoints.size() - 1);
            }
            auto &entry = out.entryPoints[static_cast<size_t>(idx)];
            entry.spirvEntry = ep.first;
            entry.spirv.assign(binary.begin(), binary.end());
            if (entry.spirv.empty() || (entry.spirv.size() % 4) != 0) {
                out.error = "SPIR-V codegen produced invalid data for " + ep.first;
                return false;
            }
        }
    }

    uint64_t hash = 1469598103934665603ULL;
    hash = fnv1a(hash, fxName.data(), fxName.size());
    hash = fnv1a(hash, &options.bufferWidth, sizeof(options.bufferWidth));
    hash = fnv1a(hash, &options.bufferHeight, sizeof(options.bufferHeight));
    for (const auto &ep : out.entryPoints) {
        hash = fnv1a(hash, ep.glesSource.data(), ep.glesSource.size());
        if (!ep.spirv.empty()) hash = fnv1a(hash, ep.spirv.data(), ep.spirv.size());
    }
    out.revisionHash = hash;
    out.ok = true;
    return true;
}

bool compile_fx_file(const std::string &fxPath, const CompileOptions &options, CompiledEffect &out) {
    if (!file_exists(fxPath)) {
        out = CompiledEffect();
        out.name = base_name(fxPath);
        out.filePath = fxPath;
        out.error = "effect file not found: " + fxPath;
        return false;
    }
    return compile_internal(base_name(fxPath), fxPath, std::string(), options, out);
}

bool compile_fx_source(const std::string &fxName, const std::string &source, const CompileOptions &options,
                       CompiledEffect &out) {
    return compile_internal(fxName, std::string(), source, options, out);
}

} // namespace ra
