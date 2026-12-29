#include "core/engine.hpp"

#include <android/log.h>
#include <dirent.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

#include "core/log.hpp"

namespace ra {

namespace {

int64_t now_us() {
    using namespace std::chrono;
    return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
}

std::string to_lower(std::string s) {
    for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool ends_with(const std::string &s, const std::string &suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string strip_trailing_slashes(std::string s) {
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
}

std::vector<std::string> split_paths(const std::string &value) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : value) {
        if (c == ';' || c == '\n' || c == '\r') {
            std::string t = trim(cur);
            if (!t.empty()) out.push_back(t);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    std::string t = trim(cur);
    if (!t.empty()) out.push_back(t);
    return out;
}

void add_unique(std::vector<std::string> &list, const std::string &value) {
    if (value.empty()) return;
    if (std::find(list.begin(), list.end(), value) == list.end()) list.push_back(value);
}

std::string read_cmdline_package() {
    std::ifstream in("/proc/self/cmdline", std::ios::binary);
    if (!in) return {};
    std::string s;
    std::getline(in, s, '\0');
    size_t colon = s.find(':');
    if (colon != std::string::npos) s.resize(colon);
    return s;
}

std::string uniform_config_key(const std::string &effect, const std::string &uniformName) {
    return "uniform." + effect + "." + uniformName;
}

std::string format_uniform_value(const UniformDesc &u, const std::vector<uint8_t> &data, int compIndex) {
    char buf[64];
    if (u.base == UniformDesc::Base::Float) {
        std::snprintf(buf, sizeof(buf), "%.7g", static_cast<double>(uniform_read_float(u, data, compIndex)));
    } else if (u.base == UniformDesc::Base::Bool) {
        return uniform_read_bool(u, data, compIndex) ? "1" : "0";
    } else if (u.base == UniformDesc::Base::UInt) {
        std::snprintf(buf, sizeof(buf), "%u", static_cast<unsigned>(uniform_read_int(u, data, compIndex)));
    } else {
        std::snprintf(buf, sizeof(buf), "%d", uniform_read_int(u, data, compIndex));
    }
    return buf;
}

void parse_uniform_token(const UniformDesc &u, const std::string &token, std::vector<uint8_t> &data, int compIndex) {
    if (u.base == UniformDesc::Base::Float) {
        uniform_write_float(u, data, compIndex, std::strtof(token.c_str(), nullptr));
    } else if (u.base == UniformDesc::Base::Bool) {
        std::string t = to_lower(token);
        uniform_write_bool(u, data, compIndex, t == "1" || t == "true" || t == "yes" || t == "on");
    } else if (u.base == UniformDesc::Base::UInt) {
        uniform_write_int(u, data, compIndex, static_cast<int32_t>(std::strtoul(token.c_str(), nullptr, 0)));
    } else {
        uniform_write_int(u, data, compIndex, static_cast<int32_t>(std::strtol(token.c_str(), nullptr, 0)));
    }
}

} // namespace

Engine &Engine::get() {
    static Engine instance;
    return instance;
}

void Engine::configure(const std::string &moduleDir, const std::string &appDataRoot, const std::string &packageName,
                       bool zygisk) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (initialized_) {
        // Late-discovered app data directory: update config location and reload if it was unknown before.
        if (filesDir_.empty() && !appDataRoot.empty()) {
            moduleDir_ = moduleDir.empty() ? moduleDir_ : strip_trailing_slashes(moduleDir);
            appDataRoot_ = strip_trailing_slashes(appDataRoot);
            filesDir_ = ends_with(appDataRoot_, "/files") ? appDataRoot_ : appDataRoot_ + "/files";
            configPath_ = filesDir_ + "/reshade/reshade.ini";
            buildPaths(config_);
            reloadConfigValues();
        }
        return;
    }
    moduleDir_ = strip_trailing_slashes(moduleDir);
    appDataRoot_ = strip_trailing_slashes(appDataRoot);
    packageName_ = packageName.empty() ? read_cmdline_package() : packageName;
    zygisk_ = zygisk;
    configured_ = true;
    configureLocked();
}

void Engine::configureLocked() {
    if (!packageName_.empty() || configPath_.size() > 0) {
        // Still recompute filesDir/configPath from the latest values.
    }
    if (packageName_.empty()) packageName_ = read_cmdline_package();
    if (!appDataRoot_.empty()) {
        filesDir_ = ends_with(appDataRoot_, "/files") ? appDataRoot_ : appDataRoot_ + "/files";
    } else if (!filesDir_.empty()) {
        appDataRoot_ = dir_name(filesDir_);
    }
    configPath_ = filesDir_.empty() ? "/data/local/tmp/reshade/reshade.ini" : filesDir_ + "/reshade/reshade.ini";
    if (moduleDir_.empty()) moduleDir_ = "/data/adb/modules/reshade_android";
}

void Engine::loadMergedConfig(Config &fresh) const {
    fresh.clear();
    auto add = [&](const std::string &p) {
        if (p.empty() || !file_exists(p)) return;
        fresh.load_file(p);
    };
    // Low to high priority.
    if (!moduleDir_.empty()) add(moduleDir_ + "/reshade.ini");
    add("/data/local/tmp/reshade/reshade.ini");
    add("/sdcard/ReShade/reshade.ini");
    add("/storage/emulated/0/ReShade/reshade.ini");
    if (!packageName_.empty()) {
        add("/sdcard/Android/data/" + packageName_ + "/files/reshade/reshade.ini");
    }
    if (!filesDir_.empty()) add(filesDir_ + "/reshade/reshade.ini");
}

void Engine::buildPaths(const Config &cfg) {
    shaderDirs_.clear();
    textureDirs_.clear();

    auto addShader = [&](const std::string &p) {
        if (p.empty()) return;
        add_unique(shaderDirs_, strip_trailing_slashes(p));
    };
    auto addTexture = [&](const std::string &p) {
        if (p.empty()) return;
        add_unique(textureDirs_, strip_trailing_slashes(p));
    };

    for (const auto &p : split_paths(cfg.get_string("paths.shaders"))) {
        addShader(p[0] == '/' ? p : resolve_path(filesDir_.empty() ? "/data/local/tmp/reshade" : filesDir_, p));
    }
    for (const auto &p : split_paths(cfg.get_string("paths.textures"))) {
        addTexture(p[0] == '/' ? p : resolve_path(filesDir_.empty() ? "/data/local/tmp/reshade" : filesDir_, p));
    }

    addShader("/data/local/tmp/reshade/Shaders");
    addShader("/data/local/tmp/reshade/shaders");
    if (!moduleDir_.empty()) addShader(moduleDir_ + "/reshade/Shaders");
    if (!filesDir_.empty()) addShader(filesDir_ + "/reshade/Shaders");
    if (!packageName_.empty()) addShader("/sdcard/Android/data/" + packageName_ + "/files/reshade/Shaders");
    addShader("/sdcard/ReShade/Shaders");
    addShader("/storage/emulated/0/ReShade/Shaders");

    addTexture("/data/local/tmp/reshade/Textures");
    addTexture("/data/local/tmp/reshade/textures");
    if (!moduleDir_.empty()) addTexture(moduleDir_ + "/reshade/Textures");
    if (!filesDir_.empty()) addTexture(filesDir_ + "/reshade/Textures");
    if (!packageName_.empty()) addTexture("/sdcard/Android/data/" + packageName_ + "/files/reshade/Textures");
    addTexture("/sdcard/ReShade/Textures");
    addTexture("/storage/emulated/0/ReShade/Textures");
    for (const auto &sd : shaderDirs_) {
        addTexture(sd + "/../Textures");
        addTexture(sd + "/Textures");
    }
}

std::string Engine::defaultForEffect(const std::string &name) const {
    const std::string lower = to_lower(name);
    // Keep the lightweight post-processing effects active out of the box; the
    // expensive multi-pass effects (SMAA, Bloom) are opt-in.
    return (lower == "vibrance" || lower == "cas") ? "1" : "0";
}

void Engine::discoverEffects() {
    std::vector<EffectSlot> slots;
    std::vector<std::string> seen;
    for (const auto &dir : shaderDirs_) {
        DIR *d = ::opendir(dir.c_str());
        if (!d) continue;
        std::vector<std::string> names;
        while (dirent *e = ::readdir(d)) {
            std::string n = e->d_name;
            if (n.size() > 3 && to_lower(n.substr(n.size() - 3)) == ".fx") {
                names.push_back(n);
            }
        }
        ::closedir(d);
        std::sort(names.begin(), names.end());
        for (const auto &n : names) {
            std::string stem = n.substr(0, n.size() - 3);
            std::string key = to_lower(stem);
            if (std::find(seen.begin(), seen.end(), key) != seen.end()) continue;
            std::string path = dir + "/" + n;
            if (!file_exists(path)) continue;
            seen.push_back(key);
            EffectSlot slot;
            slot.name = stem;
            slot.filePath = path;
            std::string cfgKey = "effect." + slot.name + ".enabled";
            if (config_.has(cfgKey)) {
                slot.enabled = config_.get_bool(cfgKey, false);
            } else {
                slot.enabled = defaultForEffect(slot.name) == "1";
            }
            slots.push_back(std::move(slot));
        }
    }
    std::sort(slots.begin(), slots.end(), [](const EffectSlot &a, const EffectSlot &b) {
        return to_lower(a.name) < to_lower(b.name);
    });
    effects_.swap(slots);
    RA_LOGI("discovered %zu effect(s)", effects_.size());
}

void Engine::init() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (initialized_) return;
    if (!configured_) {
        configured_ = true;
        configureLocked();
    }
    loadMergedConfig(config_);
    globalEnabled_ = config_.get_bool("global.enabled", true);
    showFps_ = config_.get_bool("global.show_fps", true);
    menuVisible_.store(false);
    buildPaths(config_);
    discoverEffects();
    loadedConfigMtime_ = file_mtime_ns(configPath_);
    initialized_ = true;
    RA_LOGI("engine initialized: pkg=%s files=%s config=%s shaders=%zu textures=%zu",
            packageName_.c_str(), filesDir_.c_str(), configPath_.c_str(), shaderDirs_.size(), textureDirs_.size());
}

void Engine::applyUniformConfigLocked(EffectSlot &slot, const Config &cfg) {
    if (!slot.compiled.ok) return;
    for (const auto &u : slot.compiled.uniforms) {
        std::string key = uniform_config_key(slot.name, u.name);
        if (!cfg.has(key)) continue;
        std::istringstream in(cfg.get_string(key));
        std::string tok;
        int comps = u.components() * (u.isArray ? u.arrayLength : 1);
        for (int i = 0; i < comps && (in >> tok); ++i) {
            parse_uniform_token(u, tok, slot.uniformData, i);
        }
    }
}

void Engine::ensureCompiledLocked(EffectSlot &slot) {
    int w = compileWidth_ > 0 ? compileWidth_ : 1920;
    int h = compileHeight_ > 0 ? compileHeight_ : 1080;
    CompileOptions opt;
    opt.bufferWidth = w;
    opt.bufferHeight = h;
    opt.includeDirs = shaderDirs_;
    opt.textureDirs = textureDirs_;
    slot.compileAttempted = true;
    int64_t t0 = now_us();
    CompiledEffect result;
    bool ok = compile_fx_file(slot.filePath, opt, result) && result.ok;
    slot.compiled = std::move(result);
    slot.uniformData = slot.compiled.initialUniformData;
    if (!slot.compiled.ok) {
        RA_LOGE("effect '%s' failed to compile: %s", slot.name.c_str(), slot.compiled.error.c_str());
        lastStatus_ = "Compile failed: " + slot.name;
    } else {
        applyUniformConfigLocked(slot, config_);
        int64_t ms = (now_us() - t0) / 1000;
        RA_LOGI("effect '%s' compiled in %lld ms (%d passes, %zu shaders, %u byte UBO) at %dx%d",
                slot.name.c_str(), static_cast<long long>(ms),
                slot.compiled.techniques.empty() ? 0 : static_cast<int>(slot.compiled.techniques[0].passes.size()),
                slot.compiled.entryPoints.size(), slot.compiled.uniformBufferSize, w, h);
    }
    slot.dataRevision++;
}

void Engine::ensureResolution(int width, int height, bool forceReload) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!initialized_) init();
    if (width <= 0 || height <= 0) return;
    if (!forceReload && width == compileWidth_ && height == compileHeight_) return;
    if (forceReload) {
        // Caller requested recompilation of every effect even if the resolution is unchanged.
    }
    compileWidth_ = width;
    compileHeight_ = height;
    for (auto &slot : effects_) {
        if (slot.enabled) {
            ensureCompiledLocked(slot);
        } else {
            // Invalidate old-resolution shaders / metadata.
            slot.compileAttempted = false;
            slot.compiled = CompiledEffect();
            slot.uniformData.clear();
        }
    }
    shaderRevision_.fetch_add(1);
}

void Engine::reloadEffects() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!initialized_) init();
    discoverEffects();
    for (auto &slot : effects_) {
        slot.compiled = CompiledEffect();
        slot.uniformData.clear();
        slot.compileAttempted = false;
        if (slot.enabled && compileWidth_ > 0) {
            ensureCompiledLocked(slot);
        }
    }
    shaderRevision_.fetch_add(1);
    lastStatus_ = "Effects reloaded: " + std::to_string(effects_.size()) + " found";
}

bool Engine::setEffectEnabled(int index, bool enabled) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (index < 0 || static_cast<size_t>(index) >= effects_.size()) return false;
    EffectSlot &slot = effects_[static_cast<size_t>(index)];
    if (slot.enabled == enabled) return true;
    slot.enabled = enabled;
    config_.set_bool("effect." + slot.name + ".enabled", enabled);
    if (enabled && (!slot.compileAttempted || !slot.compiled.ok)) {
        ensureCompiledLocked(slot);
    }
    shaderRevision_.fetch_add(1);
    markDirtyLocked();
    return true;
}

void Engine::writeUniformConfigKey(int effectIndex, int uniformIndex) {
    if (effectIndex < 0 || static_cast<size_t>(effectIndex) >= effects_.size()) return;
    EffectSlot &slot = effects_[static_cast<size_t>(effectIndex)];
    if (!slot.compiled.ok || uniformIndex < 0 || static_cast<size_t>(uniformIndex) >= slot.compiled.uniforms.size()) return;
    const UniformDesc &u = slot.compiled.uniforms[static_cast<size_t>(uniformIndex)];
    int comps = u.components() * (u.isArray ? u.arrayLength : 1);
    std::string value;
    for (int i = 0; i < comps; ++i) {
        if (i) value.push_back(' ');
        value += format_uniform_value(u, slot.uniformData, i);
    }
    config_.set_string(uniform_config_key(slot.name, u.name), value);
}

void Engine::writeAllUniformConfigKeys(int effectIndex) {
    if (effectIndex < 0 || static_cast<size_t>(effectIndex) >= effects_.size()) return;
    const auto &uniforms = effects_[static_cast<size_t>(effectIndex)].compiled.uniforms;
    for (size_t i = 0; i < uniforms.size(); ++i) writeUniformConfigKey(effectIndex, static_cast<int>(i));
}

void Engine::setUniformFloat(int effectIndex, int uniformIndex, int component, float value) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (effectIndex < 0 || static_cast<size_t>(effectIndex) >= effects_.size()) return;
    EffectSlot &slot = effects_[static_cast<size_t>(effectIndex)];
    if (!slot.compiled.ok || uniformIndex < 0 || static_cast<size_t>(uniformIndex) >= slot.compiled.uniforms.size()) return;
    UniformDesc &u = slot.compiled.uniforms[static_cast<size_t>(uniformIndex)];
    if (component < 0 || component >= u.components() * (u.isArray ? u.arrayLength : 1)) return;
    uniform_write_float(u, slot.uniformData, component, value);
    slot.dataRevision++;
    writeUniformConfigKey(effectIndex, uniformIndex);
    markDirtyLocked();
}

void Engine::setUniformInt(int effectIndex, int uniformIndex, int component, int32_t value) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (effectIndex < 0 || static_cast<size_t>(effectIndex) >= effects_.size()) return;
    EffectSlot &slot = effects_[static_cast<size_t>(effectIndex)];
    if (!slot.compiled.ok || uniformIndex < 0 || static_cast<size_t>(uniformIndex) >= slot.compiled.uniforms.size()) return;
    UniformDesc &u = slot.compiled.uniforms[static_cast<size_t>(uniformIndex)];
    if (component < 0 || component >= u.components() * (u.isArray ? u.arrayLength : 1)) return;
    uniform_write_int(u, slot.uniformData, component, value);
    slot.dataRevision++;
    writeUniformConfigKey(effectIndex, uniformIndex);
    markDirtyLocked();
}

void Engine::setUniformBool(int effectIndex, int uniformIndex, int component, bool value) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (effectIndex < 0 || static_cast<size_t>(effectIndex) >= effects_.size()) return;
    EffectSlot &slot = effects_[static_cast<size_t>(effectIndex)];
    if (!slot.compiled.ok || uniformIndex < 0 || static_cast<size_t>(uniformIndex) >= slot.compiled.uniforms.size()) return;
    UniformDesc &u = slot.compiled.uniforms[static_cast<size_t>(uniformIndex)];
    if (component < 0 || component >= u.components() * (u.isArray ? u.arrayLength : 1)) return;
    uniform_write_bool(u, slot.uniformData, component, value);
    slot.dataRevision++;
    writeUniformConfigKey(effectIndex, uniformIndex);
    markDirtyLocked();
}

void Engine::resetUniforms(int effectIndex) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (effectIndex < 0 || static_cast<size_t>(effectIndex) >= effects_.size()) return;
    EffectSlot &slot = effects_[static_cast<size_t>(effectIndex)];
    if (!slot.compiled.ok) return;
    slot.uniformData = slot.compiled.initialUniformData;
    slot.dataRevision++;
    writeAllUniformConfigKeys(effectIndex);
    markDirtyLocked();
}

void Engine::markUniformsDirty(int effectIndex) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (effectIndex < 0 || static_cast<size_t>(effectIndex) >= effects_.size()) return;
    effects_[static_cast<size_t>(effectIndex)].dataRevision++;
}

void Engine::setGlobalEnabled(bool enabled) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (globalEnabled_ == enabled) return;
    globalEnabled_ = enabled;
    config_.set_bool("global.enabled", enabled);
    markDirtyLocked();
    shaderRevision_.fetch_add(1);
}

void Engine::setShowFps(bool show) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (showFps_ == show) return;
    showFps_ = show;
    config_.set_bool("global.show_fps", show);
    markDirtyLocked();
}

void Engine::markDirtyLocked() {
    if (!configDirty_) {
        configDirty_ = true;
        lastDirtyUs_ = now_us();
    }
}

void Engine::markConfigDirty() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    markDirtyLocked();
}

void Engine::saveConfig(bool force) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!force && !configDirty_) return;
    config_.set_bool("global.enabled", globalEnabled_);
    config_.set_bool("global.show_fps", showFps_);
    if (configPath_.empty()) return;
    if (config_.save_file(configPath_)) {
        loadedConfigMtime_ = file_mtime_ns(configPath_);
        configDirty_ = false;
    } else {
        RA_LOGW("failed to save config to %s", configPath_.c_str());
    }
}

void Engine::tick() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (configDirty_ && now_us() - lastDirtyUs_ > 300000) {
        saveConfig(true);
    }
}

void Engine::reloadConfigValues() {
    Config fresh;
    loadMergedConfig(fresh);
    bool shaderChanged = false;
    bool newGlobal = fresh.get_bool("global.enabled", globalEnabled_);
    bool newShowFps = fresh.get_bool("global.show_fps", showFps_);
    if (newGlobal != globalEnabled_) {
        globalEnabled_ = newGlobal;
        shaderChanged = true;
    }
    showFps_ = newShowFps;

    for (auto &slot : effects_) {
        std::string key = "effect." + slot.name + ".enabled";
        bool desired = fresh.has(key) ? fresh.get_bool(key, false) : defaultForEffect(slot.name) == "1";
        if (desired != slot.enabled) {
            slot.enabled = desired;
            shaderChanged = true;
            if (desired && compileWidth_ > 0) {
                ensureCompiledLocked(slot);
            }
        }
        if (slot.compiled.ok) {
            std::vector<uint8_t> next = slot.compiled.initialUniformData;
            std::vector<uint8_t> saved;
            // Apply values from the fresh config into a temporary copy through the slot.
            slot.uniformData.swap(next);
            applyUniformConfigLocked(slot, fresh);
            if (slot.uniformData != next) {
                // 'next' holds the previous buffer; any difference means uniforms changed.
                slot.dataRevision++;
            }
        }
    }
    config_ = std::move(fresh);
    loadedConfigMtime_ = file_mtime_ns(configPath_);
    if (shaderChanged) shaderRevision_.fetch_add(1);
}

void Engine::pollExternalConfig() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!initialized_ || configPath_.empty()) return;
    long long mtime = file_mtime_ns(configPath_);
    if (mtime <= 0 || mtime == loadedConfigMtime_) return;
    RA_LOGI("config changed on disk, applying external changes");
    reloadConfigValues();
}

void Engine::setRendererName(const std::string &name) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (rendererName_ != name) {
        rendererName_ = name;
        RA_LOGI("renderer: %s", name.c_str());
    }
}

} // namespace ra
