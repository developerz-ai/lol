#include "lol/config/host_order.hpp"

#include <algorithm>
#include <array>
#include <cstddef>

namespace lol::config {

namespace {

constexpr std::string_view kDefaultSort = "price";
constexpr std::string_view kBalanced = "balanced";
constexpr std::array<std::string_view, 4> kSorts{kDefaultSort, "throughput", "latency", kBalanced};

struct Ending {
    std::string_view text;
    bool orders = true; // the hosts; `:online` adds a web search
};

constexpr std::array<Ending, 4> kEndings{{{.text = ":floor"},
                                          {.text = ":nitro"},
                                          {.text = ":exacto"},
                                          {.text = ":online", .orders = false}}};

struct Word {
    std::string_view text;
    std::string_view ending;
};

constexpr std::array<Word, 2> kWords{
    {{.text = "cheapest", .ending = ":floor"}, {.text = "fastest", .ending = ":nitro"}}};

std::string lowercase(std::string_view s) {
    std::string out{s};
    std::ranges::transform(out, out.begin(), [](char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    });
    return out;
}

bool parts_words(char c) {
    return c == ' ' || c == '\t' || c == ',';
}

std::string_view trimmed(std::string_view s) {
    while (!s.empty() && parts_words(s.front())) {
        s.remove_prefix(1);
    }
    while (!s.empty() && parts_words(s.back())) {
        s.remove_suffix(1);
    }
    return s;
}

// The ending that `text` starts with, whole; nullptr: none.
const Ending* ending_at(std::string_view text) {
    const auto* const it = std::ranges::find_if(kEndings, [&](const Ending& e) {
        const auto size = e.text.size();
        return lowercase(text.substr(0, size)) == e.text &&
               (text.size() == size || text[size] == ':' || parts_words(text[size]));
    });
    return it == kEndings.end() ? nullptr : it;
}

// Hands each ending in `text` to `each`, and returns the rest.
template <class Each>
std::string without_endings(std::string_view text, Each each) {
    std::string out;
    while (!text.empty()) {
        const auto* const ending = text.front() == ':' ? ending_at(text) : nullptr;
        if (ending != nullptr) {
            each(*ending);
        } else {
            out += text.front();
        }
        text.remove_prefix(ending != nullptr ? ending->text.size() : 1);
    }
    return out;
}

// Takes `word` out of `name`, with the comma and the spaces before it. False: it is not there.
bool take_word(std::string& name, std::string_view word) {
    const auto lowered = lowercase(name);
    for (auto at = lowered.find(word); at != std::string::npos; at = lowered.find(word, at + 1)) {
        const auto end = at + word.size();
        if ((at > 0 && !parts_words(lowered[at - 1])) ||
            (end < lowered.size() && !parts_words(lowered[end]))) {
            continue; // a part of another word
        }
        auto begin = at;
        while (begin > 0 && parts_words(lowered[begin - 1])) {
            --begin;
        }
        name.erase(begin, end - begin);
        return true;
    }
    return false;
}

} // namespace

std::string_view host_of(std::string_view url) {
    if (const auto scheme = url.find("://"); scheme != std::string_view::npos) {
        url.remove_prefix(scheme + 3);
    }
    url = url.substr(0, url.find_first_of("/?#"));
    if (const auto at = url.rfind('@'); at != std::string_view::npos) {
        url.remove_prefix(at + 1);
    }
    return url.substr(0, url.find(':'));
}

bool at_openrouter(std::string_view url) {
    const auto host = lowercase(host_of(url));
    return host == "openrouter.ai" || host.ends_with(".openrouter.ai");
}

bool is_sort(std::string_view word) {
    return std::ranges::contains(kSorts, word);
}

std::string_view sort_at(std::string_view url, std::string_view sort) {
    if (sort == kBalanced || !at_openrouter(url)) {
        return {};
    }
    return sort.empty() ? kDefaultSort : sort;
}

std::string listed_id(std::string_view id) {
    return without_endings(id, [](const Ending&) {});
}

bool has_own_order(std::string_view id) {
    bool orders = false;
    (void)without_endings(id, [&](const Ending& e) { orders = orders || e.orders; });
    return orders;
}

bool is_host_word(std::string_view word) {
    return std::ranges::contains(kWords, lowercase(word), &Word::text);
}

HostWish host_wish(std::string_view text) {
    HostWish out;
    out.name = without_endings(text, [&](const Ending& e) { out.ending += e.text; });
    for (const auto& word : kWords) {
        while (take_word(out.name, word.text)) {
            out.word = word.text;
        }
    }
    if (const auto* const said = std::ranges::find(kWords, out.word, &Word::text);
        said != kWords.end()) {
        out.ending += said->ending; // last, so it is the one that counts
    }
    out.name = std::string{trimmed(out.name)};
    return out;
}

} // namespace lol::config
