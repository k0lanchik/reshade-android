#pragma once

// Android NDK r27 libc++ ships floating-point std::to_chars but not
// std::from_chars(float/double). ReShade's FX lexer uses from_chars(float) to
// parse numeric literals, so provide the standard overload here.
#include <cerrno>
#include <charconv>
#include <cstdlib>
#include <cstring>

namespace std {

inline from_chars_result from_chars(const char *first, const char *last, float &value) noexcept {
    from_chars_result result{first, errc{}};
    if (!first || !last || first >= last) {
        result.ec = errc::invalid_argument;
        return result;
    }
    char stack[96];
    const size_t len = static_cast<size_t>(last - first);
    if (len < sizeof(stack)) {
        std::memcpy(stack, first, len);
        stack[len] = '\0';
        char *end = nullptr;
        errno = 0;
        const float parsed = std::strtof(stack, &end);
        if (end == stack) {
            result.ec = errno == ERANGE ? errc::result_out_of_range : errc::invalid_argument;
            return result;
        }
        result.ptr = first + (end - stack);
        value = parsed;
        if (errno == ERANGE) result.ec = errc::result_out_of_range;
        return result;
    }
    // FX numeric literals are never anywhere near this long, but keep a
    // correct fallback for arbitrary callers.
    char *heap = static_cast<char *>(std::malloc(len + 1));
    if (!heap) {
        result.ec = errc::invalid_argument;
        return result;
    }
    std::memcpy(heap, first, len);
    heap[len] = '\0';
    char *end = nullptr;
    errno = 0;
    const float parsed = std::strtof(heap, &end);
    if (end == heap) {
        result.ec = errno == ERANGE ? errc::result_out_of_range : errc::invalid_argument;
    } else {
        result.ptr = first + (end - heap);
        value = parsed;
        if (errno == ERANGE) result.ec = errc::result_out_of_range;
    }
    std::free(heap);
    return result;
}

} // namespace std
