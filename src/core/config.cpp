#include "core/config.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace ra {

std::string trim(const std::string &s) {
    size_t b = 0;
    size_t e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

bool Config::load_file(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    return load_string(ss.str());
}

bool Config::load_string(const std::string &text) {
    // Merge values (later calls override earlier ones) so multiple search paths can be layered.
    std::istringstream in(text);
    std::string line;
    bool first = true;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (first) {
            first = false;
            if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF &&
                static_cast<unsigned char>(line[1]) == 0xBB &&
                static_cast<unsigned char>(line[2]) == 0xBF) {
                line.erase(0, 3);
            }
        }
        std::string t = trim(line);
        if (t.empty() || t[0] == '#' || t[0] == ';' || (t.size() > 1 && t[0] == '/' && t[1] == '/')) continue;
        size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string key = trim(t.substr(0, eq));
        std::string val = trim(t.substr(eq + 1));
        if (!key.empty()) values_[key] = val;
    }
    return true;
}

bool Config::save_file(const std::string &path) const {
    std::string dir = dir_name(path);
    if (!dir.empty() && !make_dirs(dir)) return false;
    std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out << "# ReShade Android configuration v1\n";
        for (const auto &kv : values_) {
            out << kv.first << '=' << kv.second << '\n';
        }
        out.flush();
        if (!out.good()) return false;
    }
    if (::rename(tmp.c_str(), path.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

bool Config::has(const std::string &key) const {
    return values_.find(key) != values_.end();
}

std::string Config::get_string(const std::string &key, const std::string &def) const {
    auto it = values_.find(key);
    return it == values_.end() ? def : it->second;
}

bool Config::get_bool(const std::string &key, bool def) const {
    auto it = values_.find(key);
    if (it == values_.end()) return def;
    std::string v = it->second;
    for (char &c : v) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (v == "1" || v == "true" || v == "yes" || v == "on") return true;
    if (v == "0" || v == "false" || v == "no" || v == "off") return false;
    return def;
}

int Config::get_int(const std::string &key, int def) const {
    auto it = values_.find(key);
    if (it == values_.end()) return def;
    char *end = nullptr;
    long v = std::strtol(it->second.c_str(), &end, 0);
    return end == it->second.c_str() ? def : static_cast<int>(v);
}

float Config::get_float(const std::string &key, float def) const {
    auto it = values_.find(key);
    if (it == values_.end()) return def;
    char *end = nullptr;
    float v = std::strtof(it->second.c_str(), &end);
    return end == it->second.c_str() ? def : v;
}

void Config::set_string(const std::string &key, const std::string &value) {
    values_[key] = value;
}

void Config::set_bool(const std::string &key, bool value) {
    values_[key] = value ? "1" : "0";
}

void Config::set_int(const std::string &key, int value) {
    values_[key] = std::to_string(value);
}

void Config::set_float(const std::string &key, float value, int precision) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", precision, static_cast<double>(value));
    values_[key] = buf;
}

void Config::erase(const std::string &key) {
    values_.erase(key);
}

bool file_exists(const std::string &path) {
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool dir_exists(const std::string &path) {
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool make_dirs(const std::string &path) {
    if (path.empty()) return false;
    if (dir_exists(path)) return true;
    std::string current;
    size_t i = 0;
    if (path[0] == '/') {
        current = "/";
        i = 1;
    }
    while (i <= path.size()) {
        size_t slash = path.find('/', i);
        std::string part = path.substr(i, slash == std::string::npos ? std::string::npos : slash - i);
        if (!part.empty()) {
            if (!current.empty() && current.back() != '/') current += '/';
            current += part;
            if (::mkdir(current.c_str(), 0755) != 0 && errno != EEXIST) return false;
        }
        if (slash == std::string::npos) break;
        i = slash + 1;
    }
    return dir_exists(path);
}

std::string dir_name(const std::string &path) {
    size_t p = path.find_last_of('/');
    if (p == std::string::npos) return ".";
    if (p == 0) return "/";
    return path.substr(0, p);
}

std::string base_name(const std::string &path) {
    size_t p = path.find_last_of('/');
    return p == std::string::npos ? path : path.substr(p + 1);
}

std::string resolve_path(const std::string &base, const std::string &path) {
    if (path.empty() || path[0] == '/' || base.empty()) return path;
    if (base.back() == '/') return base + path;
    return base + "/" + path;
}

long long file_mtime_ns(const std::string &path) {
    struct stat st {};
    if (::stat(path.c_str(), &st) != 0) return -1;
    return static_cast<long long>(st.st_mtim.tv_sec) * 1000000000LL + st.st_mtim.tv_nsec;
}

bool package_list_contains(const std::string &list, const std::string &package) {
    if (list.empty() || package.empty()) return false;
    size_t pos = 0;
    while (pos <= list.size()) {
        size_t sep = list.find_first_of(";,\n\r \t", pos);
        std::string item = trim(list.substr(pos, sep == std::string::npos ? std::string::npos : sep - pos));
        if (!item.empty()) {
            if (item == "*") return true;
            if (item == package) return true;
            if (item.size() > 2 && item.compare(item.size() - 2, 2, ".*") == 0) {
                std::string prefix = item.substr(0, item.size() - 1);
                if (package.compare(0, prefix.size(), prefix) == 0) return true;
            }
        }
        if (sep == std::string::npos) break;
        pos = sep + 1;
    }
    return false;
}

} // namespace ra
