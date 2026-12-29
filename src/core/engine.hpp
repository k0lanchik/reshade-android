#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "core/config.hpp"
#include "core/fx_compiler.hpp"

namespace ra {

struct EffectSlot {
    std::string name;     // effect name (file stem, also config key)
    std::string filePath; // resolved .fx path
    bool enabled = false;
    bool compileAttempted = false;
    CompiledEffect compiled;
    std::vector<uint8_t> uniformData;
    uint64_t dataRevision = 1;
};

class Engine {
public:
    static Engine &get();

    // Configure search/config locations. Safe to call before init. appDataRoot may be
    // /data/user/0/<pkg>, /data/data/<pkg> or the app's files directory itself.
    void configure(const std::string &moduleDir, const std::string &appDataRoot, const std::string &packageName,
                   bool zygisk);
    void init();
    bool initialized() const { return initialized_; }

    // Must be called from the render thread before drawing. Recompiles enabled effects when
    // the output resolution changes (BUFFER_WIDTH/HEIGHT are compile-time macros in ReShade FX).
    void ensureResolution(int width, int height, bool forceReload = false);

    // Rediscover effect files on disk and recompile enabled effects at the current resolution.
    void reloadEffects();

    std::vector<EffectSlot> &effects() { return effects_; }
    const std::vector<EffectSlot> &effects() const { return effects_; }
    std::recursive_mutex &mutex() { return mutex_; }

    bool setEffectEnabled(int index, bool enabled);
    void setUniformFloat(int effectIndex, int uniformIndex, int component, float value);
    void setUniformInt(int effectIndex, int uniformIndex, int component, int32_t value);
    void setUniformBool(int effectIndex, int uniformIndex, int component, bool value);
    void resetUniforms(int effectIndex);
    // Apply an existing effect's stored uniform buffer again (used after reloading).
    void markUniformsDirty(int effectIndex);

    bool globalEnabled() const { return globalEnabled_; }
    void setGlobalEnabled(bool enabled);
    bool showFps() const { return showFps_; }
    void setShowFps(bool show);
    bool menuVisible() const { return menuVisible_.load(); }
    void setMenuVisible(bool visible) { menuVisible_.store(visible); }

    uint64_t shaderRevision() const { return shaderRevision_.load(); }
    int compileWidth() const { return compileWidth_; }
    int compileHeight() const { return compileHeight_; }

    const std::vector<std::string> &shaderDirs() const { return shaderDirs_; }
    const std::vector<std::string> &textureDirs() const { return textureDirs_; }
    const std::string &configPath() const { return configPath_; }
    const std::string &filesDir() const { return filesDir_; }
    const std::string &packageName() const { return packageName_; }
    const std::string &moduleDir() const { return moduleDir_; }
    const std::vector<std::string> &configCandidates() const { return configCandidates_; }
    const std::string &lastStatus() const { return lastStatus_; }

    // Debounced config persistence.
    void tick();
    void saveConfig(bool force = true);
    void markConfigDirty();
    // Used by the Vulkan layer copy of the engine to pick up UI changes written by the Zygisk copy.
    void pollExternalConfig();

    void reportFps(float fps) { fps_.store(fps); }
    float fps() const { return fps_.load(); }
    void setRendererName(const std::string &name);

    std::string &rendererName() { return rendererName_; }

private:
    Engine() = default;
    void configureLocked();
    void loadMergedConfig(Config &fresh) const;
    void buildPaths(const Config &cfg);
    void discoverEffects();
    void reloadConfigValues();
    void ensureCompiledLocked(EffectSlot &slot);
    void applyUniformConfigLocked(EffectSlot &slot, const Config &cfg);
    void writeUniformConfigKey(int effectIndex, int uniformIndex);
    void writeAllUniformConfigKeys(int effectIndex);
    void markDirtyLocked();
    void reloadFromDiskLocked(bool force);
    std::string defaultForEffect(const std::string &name) const;

    mutable std::recursive_mutex mutex_;
    bool configured_ = false;
    bool initialized_ = false;
    bool zygisk_ = false;
    bool globalEnabled_ = true;
    bool showFps_ = true;
    std::atomic<bool> menuVisible_ {false};

    std::string moduleDir_;
    std::string appDataRoot_;
    std::string filesDir_;
    std::string packageName_;
    std::string configPath_;
    std::vector<std::string> configCandidates_;
    std::vector<std::string> shaderDirs_;
    std::vector<std::string> textureDirs_;
    std::string rendererName_ = "detecting...";
    std::string lastStatus_;

    Config config_;
    std::vector<EffectSlot> effects_;
    int compileWidth_ = 0;
    int compileHeight_ = 0;
    std::atomic<uint64_t> shaderRevision_ {1};
    std::atomic<float> fps_ {0.0f};

    bool configDirty_ = false;
    int64_t lastDirtyUs_ = 0;
    long long loadedConfigMtime_ = -1;
    long long fileScanMtime_ = -1;
};

} // namespace ra
