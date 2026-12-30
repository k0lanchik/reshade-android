// Zygisk module entry point (packaged as zygisk/arm64-v8a.so inside the module
// zip). The whole graphics core is linked into this single shared object, so
// postAppSpecialize only has to start the overlay thread and install the GL
// hooks; no second dlopen() from the app sandbox is required.
//
// Target selection:
//   /data/adb/modules/reshade_android/targets.conf
// contains one package per line (or "pkg.*" prefix / "*" wildcard). The file is
// opened in preAppSpecialize through the module-directory fd returned by the
// Zygisk API, before SELinux domain transitions, so it is readable even when
// /data/adb is not accessible to the target application sandbox.
//
// Shader/texture delivery:
//   reshade_assets.pack is a tiny uncompressed archive (format below) inside the
// module. preAppSpecialize opens it and asks Zygisk to keep the descriptor
// across specialization. postAppSpecialize then extracts it into the app's own
// private files/reshade directory, where the engine looks for it. This works
// without storage permissions and without needing access to /data/adb from the
// sandboxed game process.

#include <errno.h>
#include <fcntl.h>
#include <jni.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zygisk.hpp>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "android/overlay.hpp"
#include "core/config.hpp"
#include "core/log.hpp"
#include "gl/gl_hooks.hpp"

namespace {

constexpr const char *kManagerPackage = "com.reshade.android.manager";
constexpr size_t kMaxTargetsConfig = 64 * 1024;
constexpr char kPackMagic[8] = {'R', 'S', 'H', 'A', 'P', 'K', '1', '\0'};

// Pack format (all integers little-endian):
//   char     magic[8] = "RSHAPK1\0"
//   uint32   entry_count
//   repeated entry_count times:
//     uint16 path_len
//     char   path[path_len]      (relative, e.g. "Shaders/Bloom.fx")
//     uint32 data_len
//     uint8  data[data_len]
constexpr uint32_t kMaxEntrySize = 16 * 1024 * 1024;
constexpr uint32_t kMaxEntries = 4096;
constexpr size_t kMaxAssetPackSize = 32 * 1024 * 1024;

std::string strip_process_suffix(std::string name) {
    const size_t colon = name.find(':');
    if (colon != std::string::npos) name.resize(colon);
    return name;
}

std::string read_targets_from_module_dir(int dir_fd) {
    if (dir_fd < 0) return {};
    int fd = openat(dir_fd, "targets.conf", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return {};
    std::string data;
    char buf[4096];
    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        if (data.size() + static_cast<size_t>(n) > kMaxTargetsConfig) {
            data.append(buf, kMaxTargetsConfig - data.size());
            break;
        }
        data.append(buf, static_cast<size_t>(n));
    }
    close(fd);
    return data;
}

bool make_dirs_for_file(const std::string &path) {
    const size_t slash = path.find_last_of('/');
    if (slash == std::string::npos) return true;
    const std::string dir = path.substr(0, slash);
    return ra::make_dirs(dir);
}

bool read_small_file(const std::string &path, std::string &out) {
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char buf[256];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return false;
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) --n;
    out.assign(buf, static_cast<size_t>(n));
    return true;
}

bool write_small_file(const std::string &path, const std::string &data) {
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    ssize_t written = write(fd, data.data(), data.size());
    fchmod(fd, 0644);
    close(fd);
    return written == static_cast<ssize_t>(data.size());
}

std::string sanitize_entry_path(const std::string &rel) {
    if (rel.empty() || rel[0] == '/' || rel.find('\\') != std::string::npos) return {};
    if (rel.find("..") != std::string::npos) return {};
    for (char c : rel) {
        if (c == '\0') return {};
    }
    return rel;
}

uint16_t load_u16(const uint8_t *p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t load_u32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

// Reads reshade_assets.pack into memory while the module directory fd is still
// usable in preAppSpecialize. Keeping the payload in our own process memory is
// independent from fd sanitization (exemptFd is not implemented consistently
// across Zygisk implementations).
std::vector<uint8_t> read_asset_pack_from_module(int dir_fd) {
    std::vector<uint8_t> data;
    if (dir_fd < 0) return data;
    int fd = openat(dir_fd, "reshade_assets.pack", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        RA_LOGW("zygisk: reshade_assets.pack is missing from the module");
        return data;
    }
    struct stat st {};
    if (fstat(fd, &st) != 0 || st.st_size <= 0 || static_cast<size_t>(st.st_size) > kMaxAssetPackSize) {
        RA_LOGW("zygisk: reshade_assets.pack has an invalid size (%lld)", static_cast<long long>(st.st_size));
        close(fd);
        return data;
    }
    data.resize(static_cast<size_t>(st.st_size));
    size_t done = 0;
    while (done < data.size()) {
        ssize_t n = read(fd, data.data() + done, data.size() - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            RA_LOGW("zygisk: failed to read reshade_assets.pack: %s", strerror(errno));
            close(fd);
            data.clear();
            return data;
        }
        if (n == 0) break;
        done += static_cast<size_t>(n);
    }
    close(fd);
    if (done != data.size()) {
        RA_LOGW("zygisk: short read on reshade_assets.pack (%zu/%zu)", done, data.size());
        data.clear();
    }
    return data;
}

// Extracts the in-memory asset pack into <app_data_dir>/files/reshade. Runs in
// the specialized app process (app uid), so all created files are readable and
// writable by the engine with no further permission fixes.
bool extract_asset_pack(const std::vector<uint8_t> &data, const std::string &app_data_dir) {
    if (data.empty()) return false;
    std::string base = app_data_dir;
    while (base.size() > 1 && base.back() == '/') base.pop_back();
    const std::string files_dir = base + "/files";
    const std::string reshade_dir = files_dir + "/reshade";
    const std::string stamp_path = reshade_dir + "/.stage_version";

    std::string current;
    if (read_small_file(stamp_path, current) && current == RESHADE_ANDROID_VERSION) {
        return true;
    }

    if (!ra::make_dirs(reshade_dir)) {
        RA_LOGW("zygisk: cannot create %s: %s", reshade_dir.c_str(), strerror(errno));
        return false;
    }

    size_t pos = 0;
    auto take = [&](void *dst, size_t len) -> bool {
        if (len > data.size() - pos) return false;
        std::memcpy(dst, data.data() + pos, len);
        pos += len;
        return true;
    };

    char magic[8];
    if (!take(magic, sizeof(magic)) || std::memcmp(magic, kPackMagic, sizeof(magic)) != 0) {
        RA_LOGE("zygisk: invalid reshade_assets.pack header");
        return false;
    }
    uint8_t count_buf[4];
    if (!take(count_buf, sizeof(count_buf))) {
        RA_LOGW("zygisk: truncated reshade_assets.pack header");
        return false;
    }
    const uint32_t count = load_u32(count_buf);
    if (count > kMaxEntries) {
        RA_LOGE("zygisk: asset pack has too many entries (%u)", count);
        return false;
    }

    bool ok = true;
    uint32_t extracted = 0;
    for (uint32_t i = 0; i < count; ++i) {
        uint8_t len_buf[2];
        if (!take(len_buf, sizeof(len_buf))) {
            ok = false;
            break;
        }
        const uint16_t path_len = load_u16(len_buf);
        if (path_len == 0 || path_len > 1024 || path_len > data.size() - pos) {
            ok = false;
            break;
        }
        std::string rel(reinterpret_cast<const char *>(data.data() + pos), path_len);
        pos += path_len;
        uint8_t size_buf[4];
        if (!take(size_buf, sizeof(size_buf))) {
            ok = false;
            break;
        }
        const uint32_t data_len = load_u32(size_buf);
        if (data_len > kMaxEntrySize || data_len > data.size() - pos) {
            ok = false;
            break;
        }
        rel = sanitize_entry_path(rel);
        if (rel.empty()) {
            ok = false;
            pos += data_len;
            continue;
        }
        const std::string dst = reshade_dir + "/" + rel;
        if (!make_dirs_for_file(dst)) {
            ok = false;
            pos += data_len;
            continue;
        }
        int out = open(dst.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (out < 0) {
            RA_LOGW("zygisk: cannot write %s: %s", dst.c_str(), strerror(errno));
            ok = false;
            pos += data_len;
            continue;
        }
        const uint8_t *payload = data.data() + pos;
        size_t off = 0;
        bool entry_ok = true;
        while (off < data_len) {
            ssize_t w = write(out, payload + off, data_len - off);
            if (w < 0) {
                if (errno == EINTR) continue;
                entry_ok = false;
                break;
            }
            off += static_cast<size_t>(w);
        }
        fchmod(out, 0644);
        close(out);
        pos += data_len;
        if (!entry_ok) {
            ok = false;
        } else {
            ++extracted;
        }
    }
    if (ok) {
        write_small_file(stamp_path, RESHADE_ANDROID_VERSION);
        RA_LOGI("zygisk: staged %u asset files into %s", extracted, reshade_dir.c_str());
    } else {
        RA_LOGW("zygisk: asset staging incomplete (%u files, %s)", extracted, reshade_dir.c_str());
    }
    return ok;
}

class ReShadeZygiskModule : public zygisk::ModuleBase {
public:
    void onLoad(zygisk::Api *api, JNIEnv *env) override {
        api_ = api;
        env_ = env;
        vm_ = nullptr;
        if (env_) env_->GetJavaVM(&vm_);
    }

    void preAppSpecialize(zygisk::AppSpecializeArgs *args) override {
        inject_ = false;
        package_.clear();
        assets_.clear();
        if (!api_ || !env_ || !args || !args->nice_name) return;

        const char *utf = env_->GetStringUTFChars(args->nice_name, nullptr);
        if (!utf) return;
        package_ = strip_process_suffix(utf);
        env_->ReleaseStringUTFChars(args->nice_name, utf);
        if (package_.empty() || package_ == kManagerPackage) return;

        // Skip isolated processes or names without a proper package form.
        if (package_.find('.') == std::string::npos) return;

        const int dir_fd = api_->getModuleDir();
        if (dir_fd < 0) {
            RA_LOGW("zygisk: getModuleDir failed for %s", package_.c_str());
            return;
        }
        const std::string targets = read_targets_from_module_dir(dir_fd);
        if (!ra::package_list_contains(targets, package_)) {
            close(dir_fd);
            return;
        }

        // Read the asset pack into our own memory while the module directory is
        // still accessible; it is written into the app sandbox after specialize.
        assets_ = read_asset_pack_from_module(dir_fd);
        close(dir_fd);

        inject_ = true;
        RA_LOGI("zygisk: selected target %s for ReShade injection", package_.c_str());
    }

    void postAppSpecialize(const zygisk::AppSpecializeArgs *args) override {
        if (!inject_) {
            assets_.clear();
            return;
        }

        ra::log_init();
        RA_LOGI("zygisk: injecting ReShade into %s (pid=%d)", package_.c_str(), static_cast<int>(getpid()));

        JNIEnv *env = nullptr;
        JavaVM *vm = vm_;
        if (!vm && env_) env_->GetJavaVM(&vm);
        if (vm) {
            if (vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6) == JNI_EDETACHED) {
                vm->AttachCurrentThread(&env, nullptr);
            }
        }

        // Extract the shader database into this app's private files directory.
        if (!assets_.empty()) {
            std::string data_dir;
            if (env && args && args->app_data_dir) {
                const char *p = env->GetStringUTFChars(args->app_data_dir, nullptr);
                if (p) {
                    data_dir = p;
                    env->ReleaseStringUTFChars(args->app_data_dir, p);
                }
            }
            if (!data_dir.empty()) {
                extract_asset_pack(assets_, data_dir);
            } else {
                RA_LOGW("zygisk: app_data_dir unavailable, cannot stage assets");
            }
            assets_.clear();
            assets_.shrink_to_fit();
        }

        // Install the inline EGL/GLES hooks in the specialized process. ShadowHook
        // loads libEGL/libGLES on demand if the game has not initialized them yet.
        ra::gl::install_gl_hooks();

        if (vm) {
            ra::android::overlay_start(vm, "", true);
        } else {
            RA_LOGE("zygisk: JavaVM is unavailable, overlay not started");
        }
        // The module library must stay mapped: the overlay thread and inline
        // hooks live in this shared object. Do not enable DLCLOSE_MODULE_LIBRARY.
    }

    void preServerSpecialize(zygisk::ServerSpecializeArgs *) override {}
    void postServerSpecialize(const zygisk::ServerSpecializeArgs *) override {}

private:
    zygisk::Api *api_ = nullptr;
    JNIEnv *env_ = nullptr;
    JavaVM *vm_ = nullptr;
    bool inject_ = false;
    std::vector<uint8_t> assets_;
    std::string package_;
};

} // namespace

REGISTER_ZYGISK_MODULE(ReShadeZygiskModule)
