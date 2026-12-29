#pragma once

#include <string>

namespace ra {

void log_init();
void log_shutdown();
void log_set_file(const std::string &path);
void log_write(int priority, const char *tag, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

} // namespace ra

#define RA_LOGI(...) ::ra::log_write(4, "ReShadeAndroid", __VA_ARGS__)
#define RA_LOGW(...) ::ra::log_write(5, "ReShadeAndroid", __VA_ARGS__)
#define RA_LOGE(...) ::ra::log_write(6, "ReShadeAndroid", __VA_ARGS__)
#define RA_LOGD(...) ::ra::log_write(3, "ReShadeAndroid", __VA_ARGS__)
