#pragma once

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace ra {

// Small flat UTF-8 "key=value" INI replacement used by all native components.
class Config {
public:
    bool load_file(const std::string &path);
    bool load_string(const std::string &text);
    bool save_file(const std::string &path) const;

    bool has(const std::string &key) const;
    std::string get_string(const std::string &key, const std::string &def = {}) const;
    bool get_bool(const std::string &key, bool def = false) const;
    int get_int(const std::string &key, int def = 0) const;
    float get_float(const std::string &key, float def = 0.0f) const;

    void set_string(const std::string &key, const std::string &value);
    void set_bool(const std::string &key, bool value);
    void set_int(const std::string &key, int value);
    void set_float(const std::string &key, float value, int precision = 6);
    void erase(const std::string &key);

    const std::map<std::string, std::string> &all() const { return values_; }
    void clear() { values_.clear(); }

private:
    std::map<std::string, std::string> values_;
};

std::string trim(const std::string &s);
bool file_exists(const std::string &path);
bool dir_exists(const std::string &path);
bool make_dirs(const std::string &path);
std::string dir_name(const std::string &path);
std::string base_name(const std::string &path);
std::string resolve_path(const std::string &base, const std::string &path);
long long file_mtime_ns(const std::string &path);

// Package list entries are separated by ';', ',', whitespace or newlines.
// Entries may be exact package names, "com.foo.*" prefixes, or "*".
bool package_list_contains(const std::string &list, const std::string &package);

} // namespace ra
