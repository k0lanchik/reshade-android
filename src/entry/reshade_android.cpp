// Standalone entry point for libreshade_android.so.
//
// The library can be loaded in two ways:
//   * System.loadLibrary("reshade_android") from a patched APK (JNI_OnLoad is
//     called by the ART runtime right after the constructor below), or
//   * LD_PRELOAD / wrap.sh (the constructor detects the already created JavaVM
//     through JNI_GetCreatedJavaVMs and bootstraps the overlay).
//
// In both cases the graphics hooks are installed as early as possible, and the
// overlay starts on a detached worker thread that waits for the Application
// object. The worker never blocks the game's main/GL thread.

#include <android/log.h>
#include <dlfcn.h>
#include <jni.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>

#include "android/overlay.hpp"
#include "core/log.hpp"
#include "gl/gl_hooks.hpp"

namespace {

std::once_flag g_bootstrap_once;
std::once_flag g_start_once;

std::string find_library_dir() {
    // /proc/self/maps lines look like:
    //   7c... r-xp 00000000 fd:05 1234 /data/app/.../lib/arm64/libreshade_android.so
    std::ifstream maps("/proc/self/maps");
    if (!maps) return {};
    std::string line;
    while (std::getline(maps, line)) {
        const size_t marker = line.find("libreshade_android.so");
        if (marker == std::string::npos) continue;
        // The maps path is the first '/'-containing field; all preceding fields
        // (address, perms, offset, dev, inode) never contain a slash.
        const size_t path_start = line.find('/');
        if (path_start == std::string::npos || path_start > marker) continue;
        std::string path = line.substr(path_start);
        if (path.size() > 10 && path.compare(path.size() - 10, 10, " (deleted)") == 0) {
            path.erase(path.size() - 10);
        }
        const size_t slash = path.find_last_of('/');
        if (slash == std::string::npos) continue;
        return path.substr(0, slash);
    }
    return {};
}

void install_native_hooks() {
    // install_gl_hooks() is idempotent (std::call_once); calling it from the
    // constructor covers both System.loadLibrary and LD_PRELOAD paths.
    if (!ra::gl::install_gl_hooks()) {
        RA_LOGW("bootstrap: GL hooks were not installed (no EGL/GLES yet?)");
    }
}

void bootstrap_with_vm(JavaVM *vm) {
    if (!vm) return;
    std::call_once(g_bootstrap_once, []() {
        ra::log_init();
        install_native_hooks();
    });
    std::call_once(g_start_once, [vm]() {
        std::string module_dir = find_library_dir();
        RA_LOGI("standalone bootstrap: vm=%p moduleDir=%s", static_cast<void *>(vm), module_dir.c_str());
        ra::android::overlay_start(vm, module_dir, false);
    });
}

JavaVM *query_java_vm() {
    using GetCreatedVmsFn = jint (*)(JavaVM **, jsize, jsize *);
    static GetCreatedVmsFn fn = []() -> GetCreatedVmsFn {
        void *sym = dlsym(RTLD_DEFAULT, "JNI_GetCreatedJavaVMs");
        if (!sym) {
            void *art = dlopen("libart.so", RTLD_LAZY | RTLD_NOLOAD);
            if (art) sym = dlsym(art, "JNI_GetCreatedJavaVMs");
        }
        return reinterpret_cast<GetCreatedVmsFn>(sym);
    }();
    if (!fn) return nullptr;
    JavaVM *vm = nullptr;
    jsize count = 0;
    if (fn(&vm, 1, &count) != JNI_OK || count <= 0) return nullptr;
    return vm;
}

bool app_classpath_mapped() {
    // JNI_GetCreatedJavaVMs() exposes the VM while ART is still inside
    // JNI_CreateJavaVM(). Attaching a native thread at that point trips
    // CHECK(runtime->IsStarted()) and aborts the process. ART only maps the
    // application's base.apk once Runtime::Start() has returned and the app
    // class loader is being initialized, so use that as a safe readiness gate.
    std::ifstream maps("/proc/self/maps");
    if (!maps) return false;
    std::string line;
    while (std::getline(maps, line)) {
        if (line.find("/data/app/") != std::string::npos && line.find(".apk") != std::string::npos) {
            return true;
        }
    }
    return false;
}

void wait_for_vm_and_bootstrap() {
    // LD_PRELOAD / wrap.sh path: the ART runtime creates the JavaVM shortly
    // after loading the preloaded libraries, so poll for a few seconds.
    for (int i = 0; i < 300; ++i) {
        if (JavaVM *vm = query_java_vm()) {
            const auto vm_seen = std::chrono::steady_clock::now();
            RA_LOGI("bootstrap: JavaVM %p created, waiting for ART startup", static_cast<void *>(vm));
            // Wait until the app classpath is mapped (runtime started and the
            // main thread is running Java code) or a generous timeout expires.
            for (;;) {
                const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - vm_seen).count();
                if (app_classpath_mapped()) {
                    RA_LOGI("bootstrap: ART app classpath mapped after %lld ms", static_cast<long long>(elapsed));
                    break;
                }
                if (elapsed >= 3000) {
                    RA_LOGW("bootstrap: app classpath not mapped after %lld ms, proceeding",
                            static_cast<long long>(elapsed));
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            bootstrap_with_vm(vm);
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    RA_LOGE("bootstrap: JavaVM was not found after 30s; overlay disabled (GL hooks remain active)");
}

__attribute__((constructor)) static void reshade_android_constructor() {
    // If loaded through LD_PRELOAD / wrap.sh, do not leak the preload into shell
    // helpers and other child processes spawned by the host app.
    unsetenv("LD_PRELOAD");
    // Logging is safe to initialize here and is required before any RA_LOG*.
    ra::log_init();
    RA_LOGI("libreshade_android.so constructor (version %s)", RESHADE_ANDROID_VERSION);
    if (JavaVM *vm = query_java_vm()) {
        bootstrap_with_vm(vm);
    } else {
        // The VM can be created after the library constructor in rare
        // LD_PRELOAD setups. Do not block the loading thread.
        std::thread(wait_for_vm_and_bootstrap).detach();
    }
}

} // namespace

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void *reserved) {
    (void)reserved;
    RA_LOGI("JNI_OnLoad: attaching standalone overlay to JavaVM %p", static_cast<void *>(vm));
    bootstrap_with_vm(vm);
    return JNI_VERSION_1_6;
}

extern "C" JNIEXPORT void JNICALL JNI_OnUnload(JavaVM *vm, void *reserved) {
    (void)vm;
    (void)reserved;
    RA_LOGI("JNI_OnUnload");
}

// Small JNI helpers that the manager can call to verify the native library was
// packaged correctly without loading the full renderer.
extern "C" JNIEXPORT jstring JNICALL
Java_com_reshade_android_core_NativeBridge_nativeVersion(JNIEnv *env, jclass) {
    return env->NewStringUTF(RESHADE_ANDROID_VERSION);
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_reshade_android_core_NativeBridge_nativeHooksInstalled(JNIEnv *, jclass) {
    return ra::gl::gl_hooks_installed() ? JNI_TRUE : JNI_FALSE;
}
