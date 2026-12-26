#include "lol/ui/links.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <optional>
#include <system_error>
#include <utility>

namespace lol::ui {

namespace {

constexpr std::string_view kNoWord = " \t,;()[]{}<>\"'`|";
constexpr std::string_view kNoUrl = " \t<>\"`\x1b"; // the last: a colour ends there

bool digits(std::string_view s) {
    return !s.empty() && std::ranges::all_of(s, [](char c) { return c >= '0' && c <= '9'; });
}

// `3.4` → 304, `1.22.1` → 122: enough to compare a major and a minor.
int version(std::string_view s) {
    int major = 0;
    int minor = 0;
    const auto* const first = s.data();
    const auto* const end = first + s.size();
    const auto r = std::from_chars(first, end, major);
    if (r.ec == std::errc{} && r.ptr != end && *r.ptr == '.') {
        std::from_chars(r.ptr + 1, end, minor);
    }
    return (major * 100) + std::min(minor, 99);
}

// A target as it may stand in the sequence: printable ASCII only.
std::string encoded(std::string_view s, std::string_view also) {
    std::string out;
    for (const char c : s) {
        const auto b = static_cast<unsigned char>(c);
        if (b <= 0x20 || b >= 0x7F || also.contains(c)) {
            out += std::format("%{:02X}", b);
        } else {
            out += c;
        }
    }
    return out;
}

// The URL at the start of `s`, without the punctuation of the sentence around it.
std::string_view url_at(std::string_view s) {
    const std::string_view scheme = s.starts_with("https://") ? "https://" : "http://";
    if (!s.starts_with(scheme)) {
        return {};
    }
    auto url = s.substr(0, s.find_first_of(kNoUrl));
    while (!url.empty()) {
        const char last = url.back();
        const bool closes =
            last == ')' && std::ranges::count(url, ')') > std::ranges::count(url, '(');
        if (!closes && !std::string_view{".,;:!?'*_]"}.contains(last)) {
            break;
        }
        url.remove_suffix(1);
    }
    return url.size() > scheme.size() ? url : std::string_view{};
}

struct FileLine {
    std::string_view path;
    std::string_view line;
};

// `src/a.cpp:12`, `src/a.cpp:12:5`.
std::optional<FileLine> file_line(std::string_view word) {
    std::string_view line;
    auto path = word;
    for (int i = 0; i < 2; ++i) {
        const auto colon = path.rfind(':');
        if (colon == std::string_view::npos || !digits(path.substr(colon + 1))) {
            break;
        }
        line = path.substr(colon + 1);
        path = path.substr(0, colon);
    }
    if (line.empty() || path.find_first_of("./") == std::string_view::npos) {
        return std::nullopt;
    }
    return FileLine{.path = path, .line = line};
}

void add_link(std::string& out, std::string_view target, std::string_view shown) {
    out += "\x1b]8;;";
    out += target;
    out += "\x1b\\";
    out += shown;
    out += "\x1b]8;;\x1b\\";
}

} // namespace

namespace {

// An environment variable; empty when it is not set.
auto reader(const std::function<const char*(const char*)>& env) {
    return [&env](const char* name) -> std::string_view {
        const char* const value = env(name);
        return value == nullptr ? std::string_view{} : std::string_view{value};
    };
}

} // namespace

bool wraps_anew(const std::function<const char*(const char*)>& env) {
    const auto get = reader(env);
    if (!get("TMUX").empty()) {
        return true; // whatever it runs in
    }
    const auto term = get("TERM");
    // A terminal started from an xterm inherits that one's variable, and says who it is.
    const bool xterm = !get("XTERM_VERSION").empty() && term.starts_with("xterm") &&
                       term != "xterm-kitty" && term != "xterm-ghostty" &&
                       get("TERM_PROGRAM").empty() && get("VTE_VERSION").empty() &&
                       get("KONSOLE_VERSION").empty();
    return !xterm && term != "linux" && !term.starts_with("screen") && get("STY").empty();
}

LinkSupport link_support(const std::function<const char*(const char*)>& env) {
    const auto get = reader(env);
    const auto term = get("TERM");
    const auto program = get("TERM_PROGRAM");
    if (term.empty() || term == "dumb") {
        return {};
    }
    // Another machine's terminal, or Windows', cannot open this one's files.
    const bool here =
        get("SSH_CONNECTION").empty() && get("SSH_TTY").empty() && get("WSL_DISTRO_NAME").empty();
    if (!get("TMUX").empty()) { // it passes them on where the terminal around it takes them
        const bool takes = program == "tmux" && version(get("TERM_PROGRAM_VERSION")) >= 304;
        return {.urls = takes, .files = takes && here};
    }
    if (!get("STY").empty() || term.starts_with("screen")) {
        return {}; // GNU screen, whatever terminal's variables it inherited
    }
    if (term == "xterm-kitty") {
        return {.urls = true, .files = here, .lines = here};
    }
    if (program == "vscode" || program == "zed") {
        return {.urls = true}; // they find `path:line` themselves, and open it at the line
    }
    static constexpr std::array<std::string_view, 5> kTerms{
        "alacritty", "foot", "foot-extra", "wezterm", "xterm-ghostty"};
    const bool known = std::ranges::contains(kTerms, term) || program == "WezTerm" ||
                       program == "ghostty" ||
                       (program == "iTerm.app" && version(get("TERM_PROGRAM_VERSION")) >= 301) ||
                       !get("WT_SESSION").empty() || version(get("VTE_VERSION")) >= 5002 * 100 ||
                       version(get("KONSOLE_VERSION")) >= 201200 * 100;
    return {.urls = known, .files = known && here};
}

Links::Links(LinkSupport support, const std::filesystem::path& cwd) : support_(support) {
    if (!support.files) {
        return;
    }
    roots_.push_back(cwd);
    std::error_code ec;
    for (auto at = cwd;; at = at.parent_path()) {
        if (std::filesystem::exists(at / ".git", ec)) {
            if (at != cwd) {
                roots_.push_back(at);
            }
            break;
        }
        if (at == at.parent_path()) {
            break;
        }
    }
}

void Links::learn(std::string name, std::string url) {
    if (support_.urls && url_at(url) == url) {
        known_.insert_or_assign(std::move(name), std::move(url));
    }
}

std::string Links::target_of(std::string_view word) const {
    if (const auto known = known_.find(word); known != known_.end()) {
        return encoded(known->second, {});
    }
    const auto at = support_.files ? file_line(word) : std::nullopt;
    if (!at) {
        return {};
    }
    for (const auto& root : roots_) {
        std::error_code ec;
        const auto file = (root / std::filesystem::path{at->path}).lexically_normal();
        if (std::filesystem::is_regular_file(file, ec)) {
            return "file://" + encoded(file.string(), "%#?") +
                   (support_.lines ? std::format("#{}", at->line) : "");
        }
    }
    return {};
}

std::string Links::linked(std::string_view line) const {
    if (!support_.urls) {
        return std::string{line};
    }
    // A table's cell can hold a piece of a URL, whose rest is in the next row.
    const bool cells = line.contains(" │ ");
    std::string out;
    out.reserve(line.size());
    while (!line.empty()) {
        if (line.front() == '\x1b') { // a colour: lol's own, `ESC [ … m`
            const auto end = std::min(line.find('m'), line.size() - 1) + 1;
            out += line.substr(0, end);
            line.remove_prefix(end);
            continue;
        }
        if (const auto url = url_at(line); !url.empty()) {
            if (cells) {
                out += url;
            } else {
                add_link(out, encoded(url, {}), url);
            }
            line.remove_prefix(url.size());
            continue;
        }
        const auto end = std::min(line.find_first_of("\x1b"), line.find_first_of(kNoWord));
        auto word = line.substr(0, end);
        if (word.empty()) {
            out += line.front();
            line.remove_prefix(1);
            continue;
        }
        while (word.size() > 1 && std::string_view{".:!?"}.contains(word.back())) {
            word.remove_suffix(1);
        }
        if (const auto target = target_of(word); target.empty()) {
            out += word;
        } else {
            add_link(out, target, word);
        }
        line.remove_prefix(word.size());
    }
    return out;
}

} // namespace lol::ui
