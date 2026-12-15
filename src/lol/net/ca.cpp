#include "lol/net/ca.hpp"

#include <array>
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

bool path_exists(const std::string& path, bool dir) {
    std::error_code ec;
    const auto status = std::filesystem::status(path, ec);
    return !ec &&
           (dir ? std::filesystem::is_directory(status) : std::filesystem::is_regular_file(status));
}

} // namespace lol::net
