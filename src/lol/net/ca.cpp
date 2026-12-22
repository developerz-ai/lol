#include "lol/net/ca.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <ranges>
#include <string_view>
#include <system_error>

namespace lol::net {

namespace {

constexpr std::array<std::string_view, 5> kBundles = {
    "/etc/ssl/certs/ca-certificates.crt",                // Debian, Ubuntu, Alpine, Arch, Gentoo
    "/etc/pki/tls/certs/ca-bundle.crt",                  // Fedora, RHEL
    "/etc/ssl/ca-bundle.pem",                            // openSUSE
    "/etc/ssl/cert.pem",                                 // Alpine, BSD, macOS
    "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem", // RHEL ca-trust
};

constexpr std::array<std::string_view, 2> kHashedDirs = {
    "/etc/ssl/certs",                                // Debian, Ubuntu, Alpine, Arch, openSUSE
    "/etc/pki/ca-trust/extracted/pem/directory-hash" // Fedora, RHEL
};

// `<8 hex digits>.0`: what OpenSSL opens for a subject.
bool is_hash_name(std::string_view name) {
    constexpr std::size_t kHash = 8;
    return name.size() == kHash + 2 && name.ends_with(".0") &&
           std::ranges::all_of(name.substr(0, kHash),
                               [](unsigned char c) { return std::isxdigit(c) != 0; });
}

} // namespace

std::optional<CaSource>
find_ca_bundle(const std::string& configured, const EnvLookup& env, const PathProbe& exists) {
    if (!configured.empty()) {
        // An explicit setting wins even when missing: loading it then fails loudly.
        return CaSource{.kind = CaSource::Kind::file, .path = configured};
    }
    if (const char* file = env("SSL_CERT_FILE"); file != nullptr && *file != '\0') {
        if (exists(file, false)) {
            return CaSource{.kind = CaSource::Kind::file, .path = file};
        }
    }
    if (const char* dirs = env("SSL_CERT_DIR"); dirs != nullptr && *dirs != '\0') {
        // A ':'-separated list, as OpenSSL reads it: keep every directory that exists.
        std::string found;
        for (const auto part : std::views::split(std::string_view(dirs), ':')) {
            std::string dir(part.begin(), part.end());
            if (!dir.empty() && exists(dir, true)) {
                found += found.empty() ? dir : ":" + dir;
            }
        }
        if (!found.empty()) {
            return CaSource{.kind = CaSource::Kind::dir, .path = std::move(found)};
        }
    }
    for (const std::string_view bundle : kBundles) {
        std::string path(bundle);
        if (exists(path, false)) {
            return CaSource{.kind = CaSource::Kind::file, .path = std::move(path)};
        }
    }
    return std::nullopt;
}

bool names_ca(const EnvLookup& env) {
    return std::ranges::any_of(std::array{"SSL_CERT_FILE", "SSL_CERT_DIR"}, [&](const char* name) {
        const char* value = env(name);
        return value != nullptr && *value != '\0';
    });
}

std::optional<std::string> find_ca_dir(const std::function<bool(const std::string& dir)>& hashed) {
    for (const std::string_view candidate : kHashedDirs) {
        if (std::string dir(candidate); hashed(dir)) {
            return dir;
        }
    }
    return std::nullopt;
}

bool holds_hashed_certificates(const std::string& dir) {
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (is_hash_name(it->path().filename().string())) {
            return true;
        }
    }
    return false; // unreadable, or none in it: the bundle answers
}

bool path_exists(const std::string& path, bool dir) {
    std::error_code ec;
    const auto status = std::filesystem::status(path, ec);
    return !ec &&
           (dir ? std::filesystem::is_directory(status) : std::filesystem::is_regular_file(status));
}

} // namespace lol::net
