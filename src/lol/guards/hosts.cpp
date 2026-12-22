#include "lol/guards/hosts.hpp"

#include "lol/guards/diff.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <format>
#include <optional>
#include <ranges>
#include <set>
#include <utility>

namespace lol::guards {

namespace {

constexpr std::size_t kLongLine = std::size_t{64} * 1024; // minified, or data
constexpr std::string_view kLetters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";

std::string lower(std::string_view s) {
    std::string out(s);
    std::ranges::transform(out, out.begin(), [](char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    });
    return out;
}

// Is `word` one of the space-separated `list`?
bool listed(std::string_view list, std::string_view word) {
    return !word.empty() && std::ranges::any_of(std::views::split(list, ' '), [word](auto part) {
        return std::string_view(part) == word;
    });
}

// --- files --------------------------------------------------------------------------------------

struct Syntax {
    bool code = true;
    bool slash = false;  // `//`, `/* */`
    bool hash = false;   // `#`
    bool dash = false;   // `--`
    bool semi = false;   // `;`
    bool markup = false; // `<!-- -->`
    bool quoted = false; // an address stands in a string there; bare it is a docstring's
};

Syntax syntax_of(std::string_view path) {
    static constexpr std::string_view kNoCode = // docs, data, what a tool writes
        "md mdx markdown rst adoc txt csv tsv jsonl ndjson geojson log svg map ipynb po pot lock "
        "lockb sum snap pdf patch diff";
    static constexpr std::string_view kNoCodeNames = // lockfiles, manifests, licences
        "package.json package-lock.json npm-shrinkwrap.json pnpm-lock.yaml deno.json bower.json "
        "pyproject.toml setup.py setup.cfg pipfile cargo.toml go.mod gemfile composer.json pom.xml "
        "build.gradle build.gradle.kts settings.gradle vcpkg.json vcpkg-configuration.json "
        "package.swift mix.exs pubspec.yaml license licence copying notice authors contributors "
        "changelog readme codeowners";
    static constexpr std::string_view kSlash =
        "c cc cpp cxx h hh hpp hxx m mm java kt kts scala groovy js jsx mjs cjs ts tsx mts cts go "
        "rs swift cs dart php zig sol v proto vue svelte";
    static constexpr std::string_view kHash = "py pyi rb pl pm r jl ex exs nim cr php";
    static constexpr std::string_view kMarkup =
        "html htm xhtml xml xsl vue svelte jsp erb ejs hbs twig astro";

    const auto name = lower(path.substr(path.rfind('/') + 1));
    const auto dot = name.rfind('.');
    const auto ext = dot == std::string::npos ? std::string{} : name.substr(dot + 1);
    const auto within = [path](std::string_view dir) {
        return path.starts_with(dir) || path.contains("/" + std::string(dir));
    };
    if (listed(kNoCode, ext) || listed(kNoCodeNames, name) ||
        listed(kNoCodeNames, name.substr(0, dot)) || name.contains(".min.") || test_file(path) ||
        std::ranges::any_of(
            std::array<std::string_view, 6>{
                "fixtures/", "mocks/", "__mocks__/", "node_modules/", "vendor/", "third_party/"},
            within)) {
        return {.code = false};
    }
    Syntax s{
        .slash = listed(kSlash, ext), .hash = listed(kHash, ext), .markup = listed(kMarkup, ext)};
    s.quoted = s.slash || s.hash || listed("lua hs elm clj cljs", ext);
    s.dash = listed("sql lua hs elm", ext);
    s.semi = listed("clj cljs lisp el ini", ext);
    if (listed("css scss sass less json5 jsonc", ext)) {
        s.slash = true;
    } else if (!s.quoted && !s.dash && !s.markup && ext != "json") {
        s.hash =
            true; // shell, YAML, TOML, Dockerfile, Makefile, .env and whatever has no name here
    }
    return s;
}

// --- a line -------------------------------------------------------------------------------------

struct Text {
    std::string_view code;                                    // up to the comment
    std::vector<std::pair<std::size_t, std::size_t>> strings; // [from, to) in it, quotes left out
};

Text read_line(const Syntax& s, std::string_view line) {
    const auto first = std::min(line.find_first_not_of(" \t"), line.size());
    const auto head = line.substr(first);
    const auto starts = [head](std::string_view what) { return head.starts_with(what); };
    if (head.empty() || starts("\"\"\"") || starts("'''") ||
        ((s.slash || s.markup) && (starts("* ") || starts("*/") || head == "*"))) {
        return {}; // a docstring's first line, a block comment's next one
    }
    Text out{.code = line, .strings = {}};
    for (std::size_t i = first; i < line.size(); ++i) {
        const char c = line[i];
        const auto rest = line.substr(i);
        const bool apart = i == first || line[i - 1] == ' ' || line[i - 1] == '\t';
        if ((s.slash && (rest.starts_with("/*") ||
                         (rest.starts_with("//") && (i == 0 || line[i - 1] != ':')))) ||
            (s.hash && c == '#' && apart) || (s.dash && rest.starts_with("--") && apart) ||
            (s.semi && c == ';' && apart) || (s.markup && rest.starts_with("<!--"))) {
            out.code = line.substr(0, i);
            break;
        }
        if (c != '"' && c != '\'' && c != '`') {
            continue;
        }
        auto end = i + 1;
        while (end < line.size() && line[end] != c) {
            end += line[end] == '\\' ? 2U : 1U;
        }
        if (end < line.size()) { // else an apostrophe, or a string that goes on below
            out.strings.emplace_back(i + 1, end);
            i = end;
        }
    }
    return out;
}

bool host_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
           c == '-' || c == '_' || static_cast<unsigned char>(c) >= 0x80;
}

// A name with a dot in it and no empty part; a bare `backend` is one of the user's own machines.
bool has_labels(std::string_view host) {
    return host.contains('.') && !host.contains("..") && !host.starts_with('.') &&
           !host.ends_with('.') && !host.ends_with('-');
}

std::optional<in6_addr> ipv6(std::string_view host) {
    in6_addr out{};
    return ::inet_pton(AF_INET6, std::string(host).c_str(), &out) == 1 ? std::optional(out)
                                                                       : std::nullopt;
}

// The host of a URL by what follows its `://`; empty when part of it is only known at run time. An
// address in brackets comes without them.
std::string host_at(std::string_view rest) {
    const auto authority = rest.substr(0, rest.find_first_of("/?#\\ \t<>"));
    if (const auto user = authority.rfind('@'); user != authority.npos) {
        rest.remove_prefix(user + 1); // a name and password: never shown
    }
    if (rest.starts_with('[')) {
        const auto address = rest.substr(1, std::min(rest.find(']'), rest.size()) - 1);
        return ipv6(address) ? lower(address) : std::string{};
    }
    const auto end =
        static_cast<std::size_t>(std::ranges::find_if_not(rest, host_char) - rest.begin());
    auto host = rest.substr(0, end);
    if (rest.substr(end).starts_with('{') || rest.substr(end).starts_with("${")) {
        const auto close = rest.find('}', end);
        if (close == rest.npos || (close + 1 < rest.size() && host_char(rest[close + 1]))) {
            return {}; // `https://eu.{zone}.acme.com`
        }
    } else if (rest.substr(end).starts_with('$') || rest.substr(end).starts_with('%')) {
        return {};
    }
    if (host.ends_with('.')) {
        host.remove_suffix(1);
    }
    return has_labels(host) ? lower(host) : std::string{};
}

// `rates.acme.com`, not `app.main` or `rates.py`: its last part is a domain's.
bool ends_in_domain(std::string_view host) {
    static constexpr std::string_view kDomains =
        "com org net edu gov mil int info biz dev app cloud online site tech xyz live page network "
        "systems services software tools store shop world zone run host internal local";
    static constexpr std::string_view kExtensions =
        "py js ts rb rs sh pl pm md cc hs kt cs so do ml ps vi mk tf";
    const auto last = host.substr(host.rfind('.') + 1);
    return listed(kDomains, last) ||
           (last.size() == 2 && last.find_first_of("0123456789") == last.npos &&
            !listed(kExtensions, last));
}

// Does the line, before the constant, call it a host: `RATES_HOST=`, `"server": `?
bool named_host(std::string_view before) {
    static constexpr std::array<std::string_view, 6> kNames{
        "host", "domain", "server", "endpoint", "origin", "url"};
    const auto text = lower(before);
    return std::ranges::any_of(kNames, [&text](std::string_view n) { return text.contains(n); });
}

std::optional<std::array<int, 4>> ipv4(std::string_view host) {
    std::array<int, 4> out{};
    std::size_t n = 0;
    for (const auto part : std::views::split(host, '.')) {
        const std::string_view s(part);
        int value = 0;
        const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), value);
        if (n == 4 || ec != std::errc{} || end != s.data() + s.size() || value < 0 || value > 255) {
            return std::nullopt;
        }
        out.at(n++) = value;
    }
    return n == 4 ? std::optional(out) : std::nullopt;
}

bool is_loopback(std::string_view host) {
    return host.starts_with("127.") || host == "0.0.0.0" || host == "::1" ||
           host.ends_with(".localhost");
}

} // namespace

std::vector<std::string> hosts_in(std::string_view file, std::string_view line) {
    std::vector<std::string> out;
    if (line.size() > kLongLine ||
        (!line.contains("://") && (!line.contains('.') || !named_host(line)))) {
        return out; // most lines of any diff
    }
    const auto syntax = syntax_of(file);
    if (!syntax.code) {
        return out;
    }
    const auto text = read_line(syntax, line);
    const auto add = [&out](std::string host) {
        if (!host.empty() && !std::ranges::contains(out, host)) {
            out.push_back(std::move(host));
        }
    };
    const auto in_string = [&text](std::size_t at) {
        return std::ranges::any_of(text.strings,
                                   [at](const auto& s) { return s.first <= at && at < s.second; });
    };
    // What follows `://` there, up to where the string or the `url(` it stands in ends.
    const auto url_from = [&](std::size_t at) {
        const auto rest = text.code.substr(at + 3);
        const auto string =
            std::ranges::find_if(text.strings, [at](const auto& s) { return at < s.second; });
        const auto scheme = text.code.find_last_not_of(kLetters, at - 1);
        return rest.substr(
            0,
            std::min(in_string(at) ? string->second - at - 3 : rest.find_first_of("\"'`"),
                     scheme != text.code.npos && text.code[scheme] == '(' ? rest.find(')')
                                                                          : rest.npos));
    };
    for (auto at = text.code.find("://"); at != text.code.npos;
         at = text.code.find("://", at + 3)) {
        const auto before =
            lower(text.code.substr(at - std::min<std::size_t>(at, 5), at < 5 ? at : 5));
        if ((before.ends_with("http") || before.ends_with("https") || before.ends_with("ws") ||
             before.ends_with("wss")) &&
            (!syntax.quoted || in_string(at))) {
            add(host_at(url_from(at)));
        }
    }
    const auto constant = [&](std::size_t from, std::size_t to) {
        auto value = text.code.substr(from, to - from);
        value = value.substr(0, value.find(':')); // its port
        if (has_labels(value) && std::ranges::all_of(value, host_char) &&
            ends_in_domain(lower(value)) && named_host(text.code.substr(0, from))) {
            add(lower(value));
        }
    };
    for (const auto& [from, to] : text.strings) {
        constant(from, to);
    }
    if (!syntax.quoted) { // `RATES_HOST=rates.acme.com`, `host: rates.acme.com`
        const auto sign = text.code.find_first_of("=:");
        const auto from =
            sign == text.code.npos ? sign : text.code.find_first_not_of(" \t", sign + 1);
        if (from != text.code.npos) {
            constant(from, std::min(text.code.find_first_of(" \t", from), text.code.size()));
        }
    }
    return out;
}

bool may_call_hosts(std::string_view file) {
    return syntax_of(file).code;
}

bool no_stranger(std::string_view host) {
    static constexpr std::string_view kSetAside =
        "local localhost internal intranet private lan corp home arpa test invalid example";
    static constexpr std::string_view kExamples = "example.com example.org example.net example.edu";
    static constexpr std::string_view kNames = // namespaces: written, never called
        "www.w3.org w3.org json-schema.org schema.org purl.org ns.adobe.com";
    if (const auto ip = ipv4(host)) {
        const auto [a, b, c, d] = *ip;
        return a == 0 || a == 10 || a == 127 || a >= 224 || (a == 100 && b >= 64 && b < 128) ||
               (a == 169 && b == 254) || (a == 172 && b >= 16 && b < 32) ||
               (a == 192 && b == 168) || (a == 192 && b == 0 && c == 2) ||
               (a == 198 && b == 51 && c == 100) || (a == 203 && b == 0 && c == 113);
    }
    if (const auto ip = ipv6(host)) {
        const auto& byte = ip->s6_addr;
        if (IN6_IS_ADDR_V4MAPPED(&*ip) != 0) {
            return no_stranger(std::format("{}.{}.{}.{}", byte[12], byte[13], byte[14], byte[15]));
        }
        return IN6_IS_ADDR_UNSPECIFIED(&*ip) != 0 || IN6_IS_ADDR_LOOPBACK(&*ip) != 0 ||
               byte[0] == 0xff || (byte[0] & 0xfeU) == 0xfc || // a group, a private network
               IN6_IS_ADDR_LINKLOCAL(&*ip) != 0 ||
               (byte[0] == 0x20 && byte[1] == 0x01 && byte[2] == 0x0d && byte[3] == 0xb8);
    }
    const auto dot = host.rfind('.');
    const auto before = dot == host.npos || dot == 0 ? host.npos : host.rfind('.', dot - 1);
    const auto domain = before == host.npos ? host : host.substr(before + 1);
    return dot == host.npos || listed(kSetAside, host.substr(dot + 1)) ||
           listed(kExamples, domain) || listed(kNames, host) || host.starts_with("schemas.");
}

struct HostScanner::Reader {
    std::vector<HostUse> added;
    std::vector<HostUse> gone;

    struct OnLine {
        Reader* self;

        void operator()(const DiffLine& l) const {
            for (auto& host : hosts_in(l.file, l.text)) {
                const bool out = l.kind == '-';
                (out ? self->gone : self->added)
                    .push_back({.host = std::move(host),
                                .file = std::string(l.file),
                                .line = out ? 0 : l.line});
            }
        }
    };

    struct OnFile {
        void operator()(const FileHeader& /*file*/) const {}
    };

    DiffReader<OnLine, OnFile> diff{OnLine{this}, OnFile{}};
};

HostScanner::HostScanner() : reader_(std::make_unique<Reader>()) {
}

HostScanner::~HostScanner() = default;

void HostScanner::line(std::string_view line) {
    reader_->diff.line(line);
}

HostScanner::Change HostScanner::finish() {
    reader_->diff.finish();
    Change out;
    std::set<std::string, std::less<>> seen;
    for (auto& use : reader_->added) {
        if (seen.insert(use.host).second) {
            out.added.push_back(std::move(use));
        }
    }
    for (auto& use : reader_->gone) {
        if (!is_loopback(use.host) && seen.insert(use.host).second) {
            out.removed.push_back(std::move(use));
        }
    }
    reader_ = std::make_unique<Reader>();
    return out;
}

} // namespace lol::guards
