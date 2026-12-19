#pragma once

namespace lol::test {

// True in an ASan or TSan build (GCC defines __SANITIZE_*__, Clang answers __has_feature).
// Their quarantine keeps freed memory back on purpose, so an RSS figure says nothing there.
constexpr bool sanitized() {
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
    return true;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
    return true;
#else
    return false;
#endif
#else
    return false;
#endif
}

} // namespace lol::test
