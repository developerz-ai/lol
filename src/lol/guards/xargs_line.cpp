#include "lol/guards/xargs_line.hpp"

#include "lol/guards/shell.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <utility>

namespace lol::guards {

XargsLine::XargsLine(const Words& args) {
    static constexpr std::array<std::string_view, 6> kWithValue{"--arg-file",
                                                                "--delimiter",
                                                                "--max-args",
                                                                "--max-chars",
                                                                "--max-procs",
                                                                "--process-slot-var"};
    static constexpr std::array<std::string_view, 8> kPlain{"--exit",
                                                            "--eof",
                                                            "--interactive",
                                                            "--max-lines",
                                                            "--no-run-if-empty",
                                                            "--open-tty",
                                                            "--show-limits",
                                                            "--verbose"};
    std::optional<std::string> delimiter;
    bool null = false;
    auto& k = program;
    while (k < args.size() && args[k].size() > 1 && args[k].starts_with('-')) {
        const std::string_view a = args[k++];
        if (a == "--") {
            break;
        }
        const auto value = [&](std::string_view own) { // `-n1`, or the next word
            return own.empty() && k < args.size() ? args[k++] : std::string(own);
        };
        if (a.starts_with("--")) {
            const auto name = a.substr(0, a.find('='));
            const auto own = name == a ? std::string_view{} : a.substr(name.size() + 1);
            const auto given =
                std::ranges::contains(kWithValue, name) ? value(own) : std::string(own);
            if (name == "--null") {
                null = true;
            } else if (name == "--delimiter") {
                delimiter = given;
            } else if (name == "--replace") {
                marker = given.empty() ? "{}" : given;
            } else if (name == "--arg-file" || (!std::ranges::contains(kWithValue, name) &&
                                                !std::ranges::contains(kPlain, name))) {
                known = false; // `--delim` is one of them, too
            }
            continue;
        }
        for (std::size_t i = 1; i < a.size(); ++i) {
            const auto own = a.substr(i + 1);
            null = null || a[i] == '0';
            if (a[i] == 'd') {
                delimiter = value(own);
            } else if (a[i] == 'I' || a[i] == 'J') {
                marker = value(own);
            } else if (a[i] == 'i') {
                marker = own.empty() ? "{}" : own;
            } else if (std::string_view("aELnPRSs").contains(a[i])) {
                known = known && a[i] != 'a';
                (void)value(own);
            } else if (a[i] != 'e' && a[i] != 'l') {
                continue;
            }
            break; // the rest of the word was its value
        }
    }
    if (null || delimiter == "\\0") {
        cuts = "";
    } else if (delimiter) {
        cuts = "\n";
        known = known && (delimiter == "\\n" || delimiter == "\n");
    } else if (!marker.empty()) {
        cuts = "\n";
    }
    quotes = !null && !delimiter;
}

std::vector<std::string> XargsLine::words_of(std::string_view name) const {
    Words out;
    std::string word;
    bool in_word = false;
    char quote = '\0';
    for (std::size_t k = 0; k <= name.size(); ++k) {
        const char c = k < name.size() ? name[k] : '\n';
        if (quotes && (quote != '\0' ? c == quote : c == '\'' || c == '"')) {
            quote = quote == '\0' ? c : '\0';
            in_word = true;
        } else if (k == name.size() || (quote == '\0' && cuts.contains(c))) {
            if (std::exchange(in_word, false)) {
                out.push_back(std::exchange(word, {}));
            }
        } else {
            k += quotes && quote == '\0' && c == '\\' && k + 1 < name.size() ? 1U : 0U;
            word += name[k];
            in_word = true;
        }
    }
    return out;
}

bool passes_lines(const Words& w, std::size_t i) {
    struct Filter {
        std::string_view name;
        std::string_view letters;
        std::string_view with_value;
    };

    static constexpr std::array<Filter, 5> kFilters{{{"grep", "viwxEFPze", "e"},
                                                     {"sort", "runfzVhdbgMs", ""},
                                                     {"head", "nqz0123456789", "n"},
                                                     {"tail", "nqz0123456789", "n"},
                                                     {"uniq", "uidz", ""}}};
    const auto* const filter = std::ranges::find(kFilters, basename(w[i]), &Filter::name);
    if (filter == kFilters.end()) {
        return false;
    }
    bool pattern = filter->name != "grep"; // its first word is none of its files
    for (std::size_t k = i + 1; k < w.size(); ++k) {
        const std::string_view a = w[k];
        if (!a.starts_with('-') || a.size() == 1) {
            if (std::exchange(pattern, true)) {
                return false;
            }
            continue;
        }
        for (std::size_t at = 1; at < a.size(); ++at) {
            if (!filter->letters.contains(a[at])) {
                return false;
            }
            if (filter->with_value.contains(a[at])) {
                pattern = true;
                k += at + 1 == a.size() ? 1U : 0U;
                break;
            }
        }
    }
    return true;
}

} // namespace lol::guards
