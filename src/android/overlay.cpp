#include "android/overlay.hpp"

#include <android/log.h>
#include <jni.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include "android/overlay_dex.inc"
#include "core/config.hpp"
#include "core/engine.hpp"
#include "core/log.hpp"
#include "core/ui.hpp"

namespace ra::android {

namespace {

std::once_flag g_start_once;
JavaVM *g_vm = nullptr;

std::string read_package_from_cmdline() {
    FILE *f = std::fopen("/proc/self/cmdline", "rb");
    if (!f) return {};
    char buf[256];
    size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
    std::fclose(f);
    if (n == 0) return {};
    buf[n] = '\0';
    size_t len = std::strlen(buf);
    if (size_t colon = std::string(buf, len).find(':'); colon != std::string::npos) len = colon;
    return std::string(buf, len);
}

// JNI method table for com.reshade.android.OverlayController.
jboolean JNICALL jni_toggle_menu(JNIEnv *, jclass) {
    Engine &engine = Engine::get();
    bool next = !engine.menuVisible();
    engine.setMenuVisible(next);
    ui::touch_clear();
    return next ? JNI_TRUE : JNI_FALSE;
}

jboolean JNICALL jni_is_menu_visible(JNIEnv *, jclass) {
    return Engine::get().menuVisible() ? JNI_TRUE : JNI_FALSE;
}

void JNICALL jni_touch(JNIEnv *, jclass, jint action, jint pointerId, jfloat nx, jfloat ny) {
    ui::touch_event(static_cast<int>(action), static_cast<int>(pointerId), nx, ny);
}

void JNICALL jni_clear_touches(JNIEnv *, jclass) {
    ui::touch_clear();
}

std::string jstring_to_string(JNIEnv *env, jstring value) {
    if (!value) return {};
    const char *chars = env->GetStringUTFChars(value, nullptr);
    if (!chars) return {};
    std::string out(chars);
    env->ReleaseStringUTFChars(value, chars);
    return out;
}

bool check_exception(JNIEnv *env, const char *where) {
    if (!env->ExceptionCheck()) return false;
    env->ExceptionDescribe();
    env->ExceptionClear();
    RA_LOGE("JNI exception in %s", where);
    return true;
}

bool load_and_register_overlay(JNIEnv *env, jclass *outClass) {
    // Build an InMemoryDexClassLoader over the embedded DEX bytes.
    jclass byteBufferClass = env->FindClass("java/nio/ByteBuffer");
    if (!byteBufferClass) {
        check_exception(env, "FindClass ByteBuffer");
        return false;
    }
    jobject dexBuffer = env->NewDirectByteBuffer(const_cast<unsigned char *>(g_overlay_dex),
                                                 static_cast<jlong>(g_overlay_dex_size));
    if (!dexBuffer) {
        check_exception(env, "NewDirectByteBuffer");
        env->DeleteLocalRef(byteBufferClass);
        return false;
    }

    jclass classLoaderClass = env->FindClass("java/lang/ClassLoader");
    jmethodID getSystemClassLoader = classLoaderClass
        ? env->GetStaticMethodID(classLoaderClass, "getSystemClassLoader", "()Ljava/lang/ClassLoader;")
        : nullptr;
    jobject parentLoader = getSystemClassLoader ? env->CallStaticObjectMethod(classLoaderClass, getSystemClassLoader) : nullptr;
    if (check_exception(env, "getSystemClassLoader")) parentLoader = nullptr;

    jclass inMemoryClass = env->FindClass("dalvik/system/InMemoryDexClassLoader");
    if (!inMemoryClass) {
        check_exception(env, "FindClass InMemoryDexClassLoader");
        env->DeleteLocalRef(dexBuffer);
        if (parentLoader) env->DeleteLocalRef(parentLoader);
        if (classLoaderClass) env->DeleteLocalRef(classLoaderClass);
        env->DeleteLocalRef(byteBufferClass);
        return false;
    }
    jmethodID ctor = env->GetMethodID(inMemoryClass, "<init>", "(Ljava/nio/ByteBuffer;Ljava/lang/ClassLoader;)V");
    if (!ctor) {
        check_exception(env, "InMemoryDexClassLoader ctor");
        env->DeleteLocalRef(inMemoryClass);
        env->DeleteLocalRef(dexBuffer);
        if (parentLoader) env->DeleteLocalRef(parentLoader);
        if (classLoaderClass) env->DeleteLocalRef(classLoaderClass);
        env->DeleteLocalRef(byteBufferClass);
        return false;
    }
    jobject loader = env->NewObject(inMemoryClass, ctor, dexBuffer, parentLoader);
    if (!loader || env->ExceptionCheck()) {
        check_exception(env, "new InMemoryDexClassLoader");
        if (loader) env->DeleteLocalRef(loader);
        env->DeleteLocalRef(inMemoryClass);
        env->DeleteLocalRef(dexBuffer);
        if (parentLoader) env->DeleteLocalRef(parentLoader);
        if (classLoaderClass) env->DeleteLocalRef(classLoaderClass);
        env->DeleteLocalRef(byteBufferClass);
        return false;
    }

    jmethodID loadClass = env->GetMethodID(classLoaderClass, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
    jstring className = env->NewStringUTF("com.reshade.android.OverlayController");
    jobject clazz = loadClass ? env->CallObjectMethod(loader, loadClass, className) : nullptr;
    if (check_exception(env, "ClassLoader.loadClass(OverlayController)") || !clazz) {
        RA_LOGE("failed to load OverlayController from embedded DEX");
        env->DeleteLocalRef(className);
        env->DeleteLocalRef(loader);
        env->DeleteLocalRef(inMemoryClass);
        env->DeleteLocalRef(dexBuffer);
        if (parentLoader) env->DeleteLocalRef(parentLoader);
        if (classLoaderClass) env->DeleteLocalRef(classLoaderClass);
        env->DeleteLocalRef(byteBufferClass);
        return false;
    }
    env->DeleteLocalRef(className);
    env->DeleteLocalRef(loader);
    env->DeleteLocalRef(inMemoryClass);
    env->DeleteLocalRef(dexBuffer);
    if (parentLoader) env->DeleteLocalRef(parentLoader);
    env->DeleteLocalRef(classLoaderClass);
    env->DeleteLocalRef(byteBufferClass);

    jclass controllerClass = static_cast<jclass>(clazz);
    static const JNINativeMethod methods[] = {
        {const_cast<char *>("nativeToggleMenu"), const_cast<char *>("()Z"), reinterpret_cast<void *>(jni_toggle_menu)},
        {const_cast<char *>("nativeIsMenuVisible"), const_cast<char *>("()Z"), reinterpret_cast<void *>(jni_is_menu_visible)},
        {const_cast<char *>("nativeTouch"), const_cast<char *>("(IFFF)V"), reinterpret_cast<void *>(jni_touch)},
        {const_cast<char *>("nativeClearTouches"), const_cast<char *>("()V"), reinterpret_cast<void *>(jni_clear_touches)},
    };
    if (env->RegisterNatives(controllerClass, methods, sizeof(methods) / sizeof(methods[0])) != 0) {
        check_exception(env, "RegisterNatives");
        env->DeleteLocalRef(controllerClass);
        return false;
    }
    *outClass = controllerClass;
    return true;
}

void overlay_worker(JavaVM *vm, std::string moduleDir, bool zygisk) {
    JNIEnv *env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6) != JNI_OK) {
        if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK || !env) {
            RA_LOGE("overlay: failed to attach JNI thread");
            return;
        }
    }

    jclass controllerClass = nullptr;
    if (!load_and_register_overlay(env, &controllerClass)) {
        RA_LOGE("overlay: unable to register Java overlay controller");
        return;
    }

    jclass activityThreadClass = env->FindClass("android/app/ActivityThread");
    if (!activityThreadClass) {
        check_exception(env, "FindClass ActivityThread");
        RA_LOGE("overlay: ActivityThread class unavailable");
        return;
    }
    jmethodID currentApplication = env->GetStaticMethodID(activityThreadClass, "currentApplication",
                                                          "()Landroid/app/Application;");
    if (!currentApplication) {
        check_exception(env, "ActivityThread.currentApplication");
        RA_LOGE("overlay: ActivityThread.currentApplication missing");
        return;
    }

    jobject application = nullptr;
    int attempts = 0;
    while (!application) {
        application = env->CallStaticObjectMethod(activityThreadClass, currentApplication);
        if (check_exception(env, "currentApplication")) {
            application = nullptr;
            break;
        }
        if (application) break;
        ++attempts;
        if (attempts % 100 == 0) {
            RA_LOGI("overlay: waiting for Application object (%d s)", attempts / 10);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (!application) {
        RA_LOGE("overlay: no Application object, aborting");
        return;
    }

    // Discover files dir and package name from the Application context.
    std::string filesDir;
    std::string packageName;
    jclass contextClass = env->FindClass("android/content/Context");
    jmethodID getFilesDir = contextClass ? env->GetMethodID(contextClass, "getFilesDir", "()Ljava/io/File;") : nullptr;
    jmethodID getPackageName = contextClass ? env->GetMethodID(contextClass, "getPackageName", "()Ljava/lang/String;") : nullptr;
    if (getFilesDir) {
        jobject file = env->CallObjectMethod(application, getFilesDir);
        if (file && !env->ExceptionCheck()) {
            jclass fileClass = env->FindClass("java/io/File");
            jmethodID getAbsolutePath = fileClass ? env->GetMethodID(fileClass, "getAbsolutePath", "()Ljava/lang/String;") : nullptr;
            if (getAbsolutePath) {
                jstring path = static_cast<jstring>(env->CallObjectMethod(file, getAbsolutePath));
                if (path && !env->ExceptionCheck()) filesDir = jstring_to_string(env, path);
                if (path) env->DeleteLocalRef(path);
            }
            if (fileClass) env->DeleteLocalRef(fileClass);
            env->DeleteLocalRef(file);
        } else {
            env->ExceptionClear();
        }
    }
    if (getPackageName) {
        jstring pkg = static_cast<jstring>(env->CallObjectMethod(application, getPackageName));
        if (pkg && !env->ExceptionCheck()) packageName = jstring_to_string(env, pkg);
        if (pkg) env->DeleteLocalRef(pkg);
    }
    if (contextClass) env->DeleteLocalRef(contextClass);
    check_exception(env, "query Application context");

    std::string appDataRoot = filesDir.empty() ? std::string() : dir_name(filesDir);
    if (!filesDir.empty()) {
        const std::string logDir = filesDir + "/reshade";
        if (make_dirs(logDir)) log_set_file(logDir + "/reshade.log");
    }
    Engine &engine = Engine::get();
    engine.configure(moduleDir, appDataRoot, packageName, zygisk);
    engine.init();
    RA_LOGI("overlay: app=%s files=%s module=%s", packageName.c_str(), filesDir.c_str(), moduleDir.c_str());

    jmethodID install = env->GetStaticMethodID(controllerClass, "install", "(Landroid/app/Application;)V");
    if (!install) {
        check_exception(env, "OverlayController.install");
        return;
    }
    env->CallStaticVoidMethod(controllerClass, install, application);
    check_exception(env, "OverlayController.install call");
    RA_LOGI("overlay: Java controller install requested");

    // The controller polls native state and calls back into registered natives, so this
    // worker thread is no longer needed.
    env->DeleteLocalRef(application);
}

} // namespace

void overlay_start(JavaVM *vm, const std::string &moduleDir, bool zygisk) {
    if (!vm) return;
    std::call_once(g_start_once, [&]() {
        g_vm = vm;
        std::thread(overlay_worker, vm, moduleDir, zygisk).detach();
    });
}

void overlay_apply_touches(float, float) {
    // Touches are pushed directly into ra::ui's thread-safe queue by JNI, which
    // ui::begin_frame drains. Nothing to do here.
}

void overlay_clear_touches() {
    ui::touch_clear();
}

void layer_engine_bootstrap() {
    Engine &engine = Engine::get();
    if (engine.initialized()) return;

    std::string packageName = read_package_from_cmdline();
    std::string appDataRoot;
    if (!packageName.empty()) {
        std::string candidate = "/data/user/0/" + packageName;
        if (dir_exists(candidate)) appDataRoot = candidate;
        else if (dir_exists("/data/data/" + packageName)) appDataRoot = "/data/data/" + packageName;
    }
    engine.configure("", appDataRoot, packageName, false);
    engine.init();
    engine.setRendererName("Vulkan (layer)");
}

} // namespace ra::android
