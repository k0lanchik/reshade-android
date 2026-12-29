#include "core/log.hpp"

#include <android/log.h>

#include <cstdarg>
#include <cstdio>
#include <mutex>

namespace ra {
namespace {

std::mutex g_log_mutex;
FILE *g_log_file = nullptr;

} // namespace

void log_init() {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    __android_log_print(ANDROID_LOG_INFO, "ReShadeAndroid", "logger initialised (version %s)", RESHADE_ANDROID_VERSION);
}

void log_shutdown() {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (g_log_file) {
        std::fclose(g_log_file);
        g_log_file = nullptr;
    }
}

void log_set_file(const std::string &path) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (g_log_file) {
        std::fclose(g_log_file);
        g_log_file = nullptr;
    }
    if (!path.empty()) {
        g_log_file = std::fopen(path.c_str(), "a");
    }
}

void log_write(int priority, const char *tag, const char *fmt, ...) {
    char message[2048];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(message, sizeof(message), fmt, args);
    va_end(args);

    __android_log_print(priority, tag, "%s", message);

    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (g_log_file) {
        static const char *levels[] = {"?", "?", "V", "D", "I", "W", "E", "F"};
        const int level = (priority >= 2 && priority <= 7) ? priority : 4;
        std::fprintf(g_log_file, "%s/%s: %s\n", tag, levels[level], message);
        std::fflush(g_log_file);
    }
}

} // namespace ra
