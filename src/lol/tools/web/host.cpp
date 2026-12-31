#include "lol/tools/web/host.hpp"

#include "lol/simd/utf8.hpp"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <system_error>

namespace lol::tools::web {

namespace {

constexpr std::size_t kMaxLabel = 63; // characters: in the DNS it is one of bytes

// The small letter of a capital one; anything else as it is.
char32_t small(char32_t c) {
    const auto in = [c](char32_t first, char32_t last) { return c >= first && c <= last; };
    if (in(U'A', U'Z') || (in(0xC0, 0xDE) && c != 0xD7) || in(0x391, 0x3A9) || in(0x410, 0x42F)) {
        return c + 0x20; // Latin, Greek, Cyrillic
    }
    if (in(0x400, 0x40F)) {
        return c + 0x50;
    }
    // Latin Extended-A has them in pairs, the capital first.
    if ((in(0x100, 0x12F) || in(0x132, 0x137) || in(0x14A, 0x177)) && c % 2 == 0) {
        return c + 1;
    }
    if ((in(0x139, 0x148) || in(0x179, 0x17E)) && c % 2 == 1) {
        return c + 1;
    }
    return c == 0x178 ? 0xFF : c;
}

// RFC 3492 § 6.3, of a label of at most kMaxLabel characters: no sum here passes 32 bits.
std::string punycode(const std::u32string& label) {
    constexpr std::uint32_t kBase = 36;
    constexpr std::uint32_t kMax = 26;
    constexpr std::uint32_t kSkew = 38;
    constexpr std::uint32_t kDamp = 700;
    const auto digit = [](std::uint32_t d) {
        return static_cast<char>(d < 26 ? 'a' + d : '0' + (d - 26));
    };
    std::string out;
    for (const auto c : label) {
        if (c < 0x80) {
            out.push_back(static_cast<char>(c));
        }
    }
    const auto basic = out.size();
    if (basic > 0) {
        out.push_back('-');
    }
    std::uint32_t n = 0x80;
    std::uint32_t delta = 0;
    std::uint32_t bias = 72;
    for (auto done = static_cast<std::uint32_t>(basic); done < label.size(); ++n, ++delta) {
        std::uint32_t next = 0x10FFFF;
        for (const auto c : label) {
            next = c >= n ? std::min<std::uint32_t>(next, c) : next;
        }
        delta += (next - n) * (done + 1);
        n = next;
        for (const auto c : label) {
            delta += c < n ? 1U : 0U;
            if (c != n) {
                continue;
            }
            auto q = delta;
            for (auto k = kBase;; k += kBase) {
                const auto t = k <= bias ? 1 : std::min(k - bias, kMax);
                if (q < t) {
                    break;
                }
                out.push_back(digit(t + (q - t) % (kBase - t)));
                q = (q - t) / (kBase - t);
            }
            out.push_back(digit(q));
            delta /= done == basic ? kDamp : 2;
            ++done;
            delta += delta / done;
            bias = 0;
            for (; delta > (kBase - 1) * kMax / 2; delta /= kBase - 1) {
                bias += kBase;
            }
            bias += kBase * delta / (delta + kSkew);
            delta = 0;
        }
    }
    return out;
}

// The host without percent-encoding, and without the line breaks a browser drops from a URL.
std::string decoded(std::string_view host) {
    std::string out;
    for (std::size_t i = 0; i < host.size(); ++i) {
        unsigned byte = 0;
        const auto hex = host.substr(i).substr(0, 3);
        if (hex.size() == 3 && hex.front() == '%' &&
            std::from_chars(hex.data() + 1, hex.data() + 3, byte, 16).ptr == hex.data() + 3) {
            out.push_back(static_cast<char>(byte));
            i += 2;
        } else if (host[i] != '\t' && host[i] != '\n' && host[i] != '\r') {
            out.push_back(host[i]);
        }
    }
    return out;
}

// How much of `text`, which starts where the host of a URL would, is a login with its `@`.
std::size_t login_size(std::string_view text) {
    const auto authority = text.substr(0, text.find_first_of("/?# \t\r\n\"<>\\`"));
    return authority.rfind('@') + 1; // none: npos + 1 is 0
}

} // namespace

std::optional<std::string> ascii_host(std::string_view host) {
    const auto name = decoded(host);
    const auto is_ascii = [](char32_t c) { return c < 0x80; };
    if (std::ranges::all_of(name, [](unsigned char c) { return c < 0x80; })) {
        return std::nullopt;
    }
    std::string out;
    std::u32string label;
    const auto add_label = [&] {
        if (label.size() > kMaxLabel) {
            return false;
        }
        if (std::ranges::all_of(label, is_ascii)) {
            for (const auto c : label) {
                out.push_back(static_cast<char>(c));
            }
        } else {
            out.append("xn--").append(punycode(label));
        }
        label.clear();
        return true;
    };
    for (std::string_view rest = name; !rest.empty();) {
        const auto next = simd::character_at(rest);
        if (next.size == 0) {
            return std::nullopt;
        }
        rest.remove_prefix(next.size);
        const auto c = small(next.code);
        // The full stops of Chinese and Japanese part labels as well.
        if (c == U'.' || c == 0x3002 || c == 0xFF0E || c == 0xFF61) {
            if (!add_label()) {
                return std::nullopt;
            }
            out.push_back('.');
            continue;
        }
        const bool in_a_name = !is_ascii(c) || (c >= U'a' && c <= U'z') ||
                               (c >= U'0' && c <= U'9') || c == U'-' || c == U'_';
        if (!in_a_name) {
            return std::nullopt;
        }
        label.push_back(c);
    }
    return add_label() ? std::optional(std::move(out)) : std::nullopt;
}

std::string take_login(std::string& url) {
    const auto scheme = url.find("://");
    if (scheme == std::string::npos) {
        return {};
    }
    const auto from = scheme + 3;
    const auto size = login_size(std::string_view(url).substr(from));
    std::string login = url.substr(from, size == 0 ? 0 : size - 1);
    url.erase(from, size);
    return login;
}

std::string without_login(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    // What `to` ends goes over, and the login behind it does not.
    const auto pass = [&](std::size_t to) {
        out += text.substr(0, to);
        text.remove_prefix(to);
        text.remove_prefix(login_size(text));
    };
    if (text.starts_with("//")) { // a redirect may name no scheme
        pass(2);
    }
    for (auto at = text.find("://"); at != std::string_view::npos; at = text.find("://")) {
        pass(at + 3);
    }
    out += text;
    return out;
}

} // namespace lol::tools::web
