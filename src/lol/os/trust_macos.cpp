#include "lol/os/trust.hpp"

#if defined(__APPLE__)

#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#include <dlfcn.h>

#include <array>
#include <cstddef>
#include <format>
#include <memory>
#include <type_traits>
#include <utility>

namespace lol::os {

namespace {

// What dlsym found, as the function that it is asked to be.
struct Symbol {
    void* at;

    template <typename F>
    operator F*() const { // NOLINT(google-explicit-constructor): the type is on the other side
        return reinterpret_cast<F*>(at);
    }
};

// Security.framework and the CoreFoundation it brings, looked up and not linked: every start of lol
// would load them (docs/decisions/022-macos-arm64.md).
class Security {
public:
    explicit Security(void* library) : library_{library} {}

    [[nodiscard]] bool whole() const { return whole_; }

private:
    Symbol find(const char* name) {
        void* const at = ::dlsym(library_, name); // in the library and in what it depends on
        whole_ = whole_ && at != nullptr;
        return {at};
    }

    void* library_;
    bool whole_ = true; // these two come first: what follows is made with them

public:
    decltype(&::CFRelease) release = find("CFRelease");
    decltype(&::CFGetTypeID) kind_of = find("CFGetTypeID");
    decltype(&::CFArrayGetCount) array_count = find("CFArrayGetCount");
    decltype(&::CFArrayGetValueAtIndex) array_at = find("CFArrayGetValueAtIndex");
    decltype(&::CFDictionaryGetTypeID) dictionary_kind = find("CFDictionaryGetTypeID");
    decltype(&::CFDictionaryGetCount) dictionary_count = find("CFDictionaryGetCount");
    decltype(&::CFDictionaryGetKeysAndValues) dictionary_all = find("CFDictionaryGetKeysAndValues");
    decltype(&::CFDictionaryGetValue) dictionary_at = find("CFDictionaryGetValue");
    decltype(&::CFStringGetTypeID) string_kind = find("CFStringGetTypeID");
    decltype(&::CFStringGetCString) string_text = find("CFStringGetCString");
    decltype(&::CFNumberGetTypeID) number_kind = find("CFNumberGetTypeID");
    decltype(&::CFNumberGetValue) number_value = find("CFNumberGetValue");
    decltype(&::CFDataGetBytePtr) data_bytes = find("CFDataGetBytePtr");
    decltype(&::CFDataGetLength) data_length = find("CFDataGetLength");
    decltype(&::SecPolicyGetTypeID) policy_kind = find("SecPolicyGetTypeID");
    decltype(&::SecPolicyCopyProperties) policy_properties = find("SecPolicyCopyProperties");
    const CFStringRef* policy_oid = static_cast<const CFStringRef*>(find("kSecPolicyOid").at);
    decltype(&::SecCertificateCopyData) certificate_data = find("SecCertificateCopyData");
    decltype(&::SecTrustSettingsCopyCertificates) certificates =
        find("SecTrustSettingsCopyCertificates");
    decltype(&::SecTrustSettingsCopyTrustSettings) settings =
        find("SecTrustSettingsCopyTrustSettings");

    struct Release {
        decltype(&::CFRelease) release;

        void operator()(CFTypeRef object) const { release(object); }
    };

    // An object that is lol's to release.
    template <typename Ref>
    [[nodiscard]] auto own(Ref ref) const {
        return std::unique_ptr<std::remove_pointer_t<Ref>, Release>(ref, Release{release});
    }

    [[nodiscard]] std::string text(CFTypeRef value) const;
    [[nodiscard]] TrustSetting setting(CFTypeRef value) const;
};

std::string Security::text(CFTypeRef value) const {
    const CFTypeID kind = kind_of(value);
    if (kind == string_kind()) {
        std::array<char, 1024> text{};
        if (string_text(static_cast<CFStringRef>(value),
                        text.data(),
                        static_cast<CFIndex>(text.size()),
                        kCFStringEncodingUTF8) != 0) {
            return text.data();
        }
    } else if (kind == number_kind()) {
        long long number = 0;
        if (number_value(static_cast<CFNumberRef>(value), kCFNumberLongLongType, &number) != 0) {
            return std::to_string(number);
        }
    } else if (kind == policy_kind()) {
        const auto properties =
            own(policy_properties(static_cast<SecPolicyRef>(const_cast<void*>(value))));
        const void* oid = properties ? dictionary_at(properties.get(), *policy_oid) : nullptr;
        if (oid != nullptr && kind_of(oid) == string_kind()) {
            return text(oid);
        }
    }
    return std::string(kUnreadable);
}

TrustSetting Security::setting(CFTypeRef value) const {
    if (kind_of(value) != dictionary_kind()) {
        return {{std::string(kUnreadable), std::string(kUnreadable)}};
    }
    const auto* dictionary = static_cast<CFDictionaryRef>(value);
    const auto count = static_cast<std::size_t>(dictionary_count(dictionary));
    std::vector<const void*> names(count);
    std::vector<const void*> values(count);
    dictionary_all(dictionary, names.data(), values.data());
    TrustSetting out;
    for (std::size_t i = 0; i < count; ++i) {
        out.emplace(text(names[i]), text(values[i]));
    }
    return out;
}

} // namespace

std::expected<std::vector<TrustRecord>, std::string> trust_records() {
    // Never closed: Objective-C's libraries cannot be unloaded.
    static void* const library =
        ::dlopen("/System/Library/Frameworks/Security.framework/Security", RTLD_LAZY | RTLD_LOCAL);
    if (library == nullptr) {
        return std::unexpected("Security.framework does not load");
    }
    const Security security{library};
    if (!security.whole()) {
        return std::unexpected("Security.framework is not the one lol knows");
    }
    std::vector<TrustRecord> out;
    for (const auto domain : {kSecTrustSettingsDomainUser, kSecTrustSettingsDomainAdmin}) {
        const bool admin = domain == kSecTrustSettingsDomainAdmin;
        CFArrayRef listed = nullptr;
        const OSStatus status = security.certificates(domain, &listed);
        const auto certificates = security.own(listed);
        if (status == errSecNoTrustSettings) {
            continue;
        }
        if (status != errSecSuccess || !certificates) {
            return std::unexpected(std::format("the {} trust settings give the error {}",
                                               admin ? "administrator's" : "user's",
                                               status));
        }
        for (CFIndex i = 0; i < security.array_count(certificates.get()); ++i) {
            auto* const certificate = static_cast<SecCertificateRef>(
                const_cast<void*>(security.array_at(certificates.get(), i)));
            const auto der = security.own(security.certificate_data(certificate));
            if (!der) {
                return std::unexpected("a certificate with trust settings has no content");
            }
            TrustRecord record;
            record.admin = admin;
            record.certificate.assign(reinterpret_cast<const char*>(security.data_bytes(der.get())),
                                      static_cast<std::size_t>(security.data_length(der.get())));
            // Any error is one: this certificate has settings, or it would not be listed. macOS
            // itself refuses to give those it cannot read, for this one certificate.
            CFArrayRef found = nullptr;
            const bool read = security.settings(certificate, domain, &found) == errSecSuccess;
            const auto settings = security.own(found);
            if (read && settings) {
                auto& all = record.settings.emplace();
                for (CFIndex k = 0; k < security.array_count(settings.get()); ++k) {
                    all.push_back(security.setting(security.array_at(settings.get(), k)));
                }
            }
            out.push_back(std::move(record));
        }
    }
    return out;
}

} // namespace lol::os

#endif
