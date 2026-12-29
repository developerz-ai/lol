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

// Apple's object identifier of the policy for TLS, and the name that tells its server's side.
constexpr std::string_view kTlsPolicy = "1.2.840.113635.100.1.3";
constexpr std::string_view kTlsServer = "sslServer";

std::string_view
value_of(const os::TrustSetting& setting, const char* name, std::string_view otherwise) {
    const auto it = setting.find(name);
    return it == setting.end() ? otherwise : std::string_view(it->second);
}

TlsTrust result_of(const os::TrustSetting& setting) {
    const auto result = value_of(setting, "kSecTrustSettingsResult", "1");
    return result == "1"   ? TlsTrust::root
           : result == "2" ? TlsTrust::as_root
           : result == "3" ? TlsTrust::denied
                           : TlsTrust::none;
}

// What the settings of one certificate by one person come to. The keys and their meaning:
// Security/SecTrustSettings.h.
TlsTrust tls_trust_of(const std::vector<os::TrustSetting>& settings) {
    if (settings.empty()) {
        return TlsTrust::root; // trusted for every use
    }
    std::optional<TlsTrust> first;
    bool doubt = false;
    for (const auto& setting : settings) {
        const auto policy = value_of(setting, "kSecTrustSettingsPolicy", kTlsPolicy);
        const auto side = value_of(setting, "kSecTrustSettingsPolicyName", kTlsServer);
        if ((policy != kTlsPolicy && policy != os::kUnreadable) ||
            (side != kTlsServer && side != os::kUnreadable)) {
            continue; // about another use
        }
        const auto result = result_of(setting);
        if (result == TlsTrust::denied) {
            return result;
        }
        // An error that the setting lets pass (an old date, another name) lol never lets pass: that
        // key takes nothing from the trust. Any other is a condition: one host, one program.
        const bool everywhere = policy == kTlsPolicy && side == kTlsServer &&
                                std::ranges::all_of(setting, [](const auto& entry) {
                                    return entry.first == "kSecTrustSettingsPolicy" ||
                                           entry.first == "kSecTrustSettingsPolicyName" ||
                                           entry.first == "kSecTrustSettingsAllowedError" ||
                                           entry.first == "kSecTrustSettingsResult";
                                });
        if (!everywhere) {
            doubt = doubt || result == TlsTrust::none;
        } else if (!first) {
            first = result;
        }
    }
    return doubt ? TlsTrust::none : first.value_or(TlsTrust::none);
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

std::map<std::string, TlsTrust> tls_trust(std::span<const os::TrustRecord> records) {
    struct Said {
        std::optional<TlsTrust> user;
        std::optional<TlsTrust> admin;
    };

    std::map<std::string, Said> said;
    for (const auto& record : records) {
        auto& by = said[record.certificate];
        (record.admin ? by.admin : by.user) =
            record.settings ? tls_trust_of(*record.settings) : TlsTrust::none;
    }
    // The administrator's first: what macOS does (trustd's SecCertificateSource.c), and not what
    // its header SecTrustSettings.h says.
    std::map<std::string, TlsTrust> out;
    for (const auto& [certificate, by] : said) {
        const bool denied = by.user == TlsTrust::denied || by.admin == TlsTrust::denied;
        out.emplace(certificate,
                    denied ? TlsTrust::denied
                           : by.admin.value_or(by.user.value_or(TlsTrust::none)));
    }
    return out;
}

bool path_exists(const std::string& path, bool dir) {
    std::error_code ec;
    const auto status = std::filesystem::status(path, ec);
    return !ec &&
           (dir ? std::filesystem::is_directory(status) : std::filesystem::is_regular_file(status));
}

} // namespace lol::net
