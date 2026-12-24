#include "lol/config/refs.hpp"

#include "lol/config/config.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <ranges>

namespace lol::config {

namespace {

bool is_alnum(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

bool is_digit(char c) {
    return c >= '0' && c <= '9';
}

char lower(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

std::string lowercase(std::string_view s) {
    std::string out{s};
    std::ranges::transform(out, out.begin(), lower);
    return out;
}

bool iequals(std::string_view a, std::string_view b) {
    return std::ranges::equal(a, b, [](char x, char y) { return lower(x) == lower(y); });
}

// Lowercase letters and digits only: "Z.ai" → "zai".
std::string compact(std::string_view s) {
    std::string out;
    for (const char c : s) {
        if (is_alnum(c)) {
            out += lower(c);
        }
    }
    return out;
}

// Lowercase runs of letters and digits: "claude-opus-5-5" → claude, opus, 5, 5.
std::vector<std::string> tokens(std::string_view s) {
    std::vector<std::string> out;
    std::string current;
    for (const char c : s) {
        if (is_alnum(c)) {
            current += lower(c);
        } else if (!current.empty()) {
            out.push_back(std::move(current));
            current.clear();
        }
    }
    if (!current.empty()) {
        out.push_back(std::move(current));
    }
    return out;
}

std::string_view trim(std::string_view s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) {
        return {};
    }
    return s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
}

// Splits "<name> from <words>" at the last " from ".
std::pair<std::string_view, std::string_view> split_from(std::string_view query) {
    const auto lowered = lowercase(query);
    const auto at = lowered.rfind(" from ");
    if (at == std::string::npos) {
        return {query, {}};
    }
    return {trim(query.substr(0, at)), trim(query.substr(at + 6))};
}

// The words after "from", compacted, without articles: "the router's openrouter" → router,
// openrouter.
std::vector<std::string> narrowing_words(std::string_view from) {
    static constexpr std::array<std::string_view, 5> kArticles{"the", "a", "an", "my", "our"};
    std::vector<std::string> out;
    for (auto&& part : std::views::split(from, ' ')) {
        std::string_view word{part.begin(), part.end()};
        for (const std::string_view suffix :
             {std::string_view{"'s"}, std::string_view{"\u2019s"}}) {
            if (word.size() > suffix.size() && word.ends_with(suffix)) {
                word.remove_suffix(suffix.size());
            }
        }
        auto compacted = compact(word);
        if (!compacted.empty() && std::ranges::find(kArticles, compacted) == kArticles.end()) {
            out.push_back(std::move(compacted));
        }
    }
    return out;
}

// The host of a URL: "https://api.z.ai/v4" → "api.z.ai".
std::string_view host_of(std::string_view url) {
    if (const auto scheme = url.find("://"); scheme != std::string_view::npos) {
        url.remove_prefix(scheme + 3);
    }
    url = url.substr(0, url.find_first_of("/:?#"));
    if (const auto at = url.rfind('@'); at != std::string_view::npos) {
        url.remove_prefix(at + 1);
    }
    return url;
}

// What a "from" word can name about a provider: its name segments, host labels and registrable
// domain ("api.z.ai" → "zai").
std::vector<std::string> provider_terms(const CatalogProvider& provider) {
    std::vector<std::string> terms;
    for (auto&& part : std::views::split(std::string_view{provider.name}, '.')) {
        terms.push_back(compact(std::string_view{part.begin(), part.end()}));
    }
    std::vector<std::string> labels;
    for (auto&& part : std::views::split(host_of(provider.url), '.')) {
        labels.push_back(compact(std::string_view{part.begin(), part.end()}));
    }
    terms.insert(terms.end(), labels.begin(), labels.end());
    if (labels.size() >= 2) {
        terms.push_back(labels.at(labels.size() - 2) + labels.back());
    }
    return terms;
}

// The segments of an id's path prefix: a router's `zai/glm-5.4` → "zai".
std::vector<std::string> id_prefix_terms(std::string_view id) {
    std::vector<std::string> terms;
    if (const auto slash = id.rfind('/'); slash != std::string_view::npos) {
        for (auto&& part : std::views::split(id.substr(0, slash), '/')) {
            terms.push_back(compact(std::string_view{part.begin(), part.end()}));
        }
    }
    return terms;
}

struct Candidate {
    const CatalogProvider* provider;
    const CatalogModel* model;
    std::size_t order; // position in the catalog
};

// Each "from" word scores 2 when it names the provider itself and 1 when it names the id's
// prefix: "from z.ai" prefers provider `zai` over a router's `zai/…` id; "the router's
// openrouter" prefers the router's `openrouter/…` ids over OpenRouter itself.
std::size_t narrowing_score(const Candidate& c, const std::vector<std::string>& words) {
    const auto own = provider_terms(*c.provider);
    const auto prefix = id_prefix_terms(c.model->id);
    std::size_t score = 0;
    for (const auto& word : words) {
        if (std::ranges::find(own, word) != own.end()) {
            score += 2;
        } else if (std::ranges::find(prefix, word) != prefix.end()) {
            score += 1;
        }
    }
    return score;
}

// Keeps the candidates that match the most "from" words; none match → empty.
std::vector<Candidate> narrow(std::vector<Candidate> candidates,
                              const std::vector<std::string>& words) {
    if (words.empty() || candidates.empty()) {
        return candidates;
    }
    std::vector<std::size_t> scores;
    scores.reserve(candidates.size());
    for (const auto& c : candidates) {
        scores.push_back(narrowing_score(c, words));
    }
    const auto best = std::ranges::max(scores);
    if (best == 0) {
        return {};
    }
    std::vector<Candidate> kept;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        if (scores.at(i) == best) {
            kept.push_back(candidates.at(i));
        }
    }
    return kept;
}

// Numbers in the id, for "newest": "claude-opus-4-1-20250805" → 4, 1, 20250805.
std::vector<std::int64_t> version_of(std::string_view id) {
    std::vector<std::int64_t> out;
    std::int64_t current = 0;
    std::size_t digits = 0;
    for (const char c : id) {
        if (is_digit(c)) {
            if (digits < 18) { // stays inside int64
                current = (current * 10) + (c - '0');
            }
            ++digits;
        } else if (digits > 0) {
            out.push_back(current);
            current = 0;
            digits = 0;
        }
    }
    if (digits > 0) {
        out.push_back(current);
    }
    return out;
}

using Match = bool (*)(std::string_view name, std::string_view id);

bool exact_id(std::string_view name, std::string_view id) {
    return iequals(name, id);
}

bool path_suffix(std::string_view name, std::string_view id) {
    return id.size() > name.size() && id.at(id.size() - name.size() - 1) == '/' &&
           iequals(id.substr(id.size() - name.size()), name);
}

// The whole id, or its end after a slash, spelled another way: "zai/glm-4.6" → "z-ai/glm-4.6", and
// never "z-ai/glm-4.6v", which only starts the same.
bool same_letters(std::string_view name, std::string_view id) {
    const auto wanted = compact(name);
    while (compact(id) != wanted) {
        const auto slash = id.find('/');
        if (slash == std::string_view::npos) {
            return false;
        }
        id.remove_prefix(slash + 1);
    }
    return true;
}

// Every word of the name is a token of the id, or its vendor's name: "kimi k3" →
// "moonshotai/kimi-k3", "glm/zai" → "z-ai/glm-5.4". Numbers in a row are one version: "opus 5.5" is
// not "claude-opus-5.6".
bool all_tokens(std::string_view name, std::string_view id) {
    const auto have = tokens(id);
    const auto vendor = id_prefix_terms(id);
    const auto wanted = tokens(name);
    // "k3.1" is k3, 1: one version. "70b" is a size and "0731" a date, wherever they stand.
    const auto goes_on = [](const std::string& t) {
        return is_digit(t.front()) && t.back() != 'b' && std::ranges::count_if(t, is_digit) < 3;
    };
    for (auto at = wanted.begin(); at != wanted.end();) {
        const bool version = std::ranges::any_of(*at, is_digit) && at->back() != 'b';
        const auto end =
            version ? std::find_if_not(std::next(at), wanted.end(), goes_on) : std::next(at);
        if (std::search(have.begin(), have.end(), at, end) == have.end() &&
            !std::ranges::contains(vendor, *at)) {
            return false;
        }
        at = end;
    }
    return true;
}

// The name's letters and digits are a run of the id's: "opus5" → "claude-opus-5-5".
bool compact_run(std::string_view name, std::string_view id) {
    return compact(id).contains(compact(name));
}

Error no_match(std::string_view what) {
    return Error{.code = Code::no_match,
                 .message = std::format("no model matches \"{}\"", what),
                 .fix = "lol models"};
}

Resolution pick(std::vector<Candidate> candidates, std::string_view default_profile) {
    const bool any_default = std::ranges::any_of(
        candidates, [&](const Candidate& c) { return c.provider->profile == default_profile; });
    if (any_default) {
        std::erase_if(candidates,
                      [&](const Candidate& c) { return c.provider->profile != default_profile; });
    }
    const auto newer = [](const Candidate& a, const Candidate& b) {
        if (a.model->created != b.model->created) {
            return a.model->created > b.model->created;
        }
        const auto va = version_of(a.model->id);
        const auto vb = version_of(b.model->id);
        if (va != vb) {
            return va > vb;
        }
        if (a.model->id.size() != b.model->id.size()) {
            return a.model->id.size() < b.model->id.size();
        }
        return a.order < b.order;
    };
    const auto& best = std::ranges::min(candidates, newer);
    return Resolution{.provider = best.provider->name, .model = best.model->id};
}

} // namespace

std::expected<Resolution, Error> resolve(std::string_view name,
                                         std::span<const CatalogProvider> catalog,
                                         std::string_view default_profile) {
    // Plain locals, not structured bindings: the lambda below captures them.
    const auto split = split_from(trim(name));
    const std::string_view model_part = split.first;
    const std::string_view from_part = split.second;
    if (compact(model_part).empty()) {
        return std::unexpected(no_match(name));
    }

    const auto words = narrowing_words(from_part);
    const auto candidates_for = [&](Match match) {
        std::vector<Candidate> candidates;
        std::size_t order = 0;
        for (const auto& provider : catalog) {
            for (const auto& model : provider.models) {
                if (match(model_part, model.id)) {
                    candidates.push_back(
                        Candidate{.provider = &provider, .model = &model, .order = order});
                }
                ++order;
            }
        }
        return narrow(std::move(candidates), words);
    };

    // 1. A full ref is exact: `<provider>/<id>`, or `<profile>/<provider>/<id>` as the picker
    //    shows it (`personal/zai/glm-5.1` = `personal.zai/glm-5.1`, `default/` the unnamed
    //    profile), or else an exact id that contains a slash (a router's `openai/gpt-6`). The
    //    two-part reading wins when its first part names a provider. Never fuzzy.
    if (const auto slash = model_part.find('/'); slash != std::string_view::npos) {
        const auto provider_name = model_part.substr(0, slash);
        auto id = model_part.substr(slash + 1);
        auto provider = std::ranges::find_if(
            catalog, [&](const CatalogProvider& p) { return iequals(p.name, provider_name); });
        if (const auto second = id.find('/');
            provider == catalog.end() && second != std::string_view::npos) {
            // The provider's own name: "personal.zai", or "mar" in the unnamed profile.
            const auto bare = id.substr(0, second);
            const auto full = iequals(provider_name, "default")
                                  ? std::string{bare}
                                  : std::format("{}.{}", provider_name, bare);
            provider = std::ranges::find_if(
                catalog, [&](const CatalogProvider& p) { return iequals(p.name, full); });
            if (provider != catalog.end()) {
                id = id.substr(second + 1);
            }
        }
        if (provider == catalog.end() && candidates_for(exact_id).empty()) {
            // A key from the env only: `openrouter/…` names `env.openrouter`, as people write it.
            // Only for a model it lists exactly: a router's exact id (`openai/gpt-6`) and the
            // fuzzy levels below (`openai/gpt`) keep their answer.
            const auto from_env = std::format("{}.{}", kEnvProfile, provider_name);
            const auto env = std::ranges::find_if(
                catalog, [&](const CatalogProvider& p) { return iequals(p.name, from_env); });
            if (env != catalog.end()) {
                const auto model = std::ranges::find_if(
                    env->models, [&](const CatalogModel& m) { return iequals(m.id, id); });
                // "from <words>" that rule it out leave the levels below to answer.
                if (model != env->models.end() &&
                    !narrow({Candidate{.provider = &*env, .model = &*model, .order = 0}}, words)
                         .empty()) {
                    provider = env;
                }
            }
        }
        if (provider != catalog.end()) {
            const auto model = std::ranges::find_if(
                provider->models, [&](const CatalogModel& m) { return iequals(m.id, id); });
            if (model != provider->models.end()) {
                // "from <words>" must agree with the provider the ref names.
                if (narrow({Candidate{.provider = &*provider, .model = &*model, .order = 0}}, words)
                        .empty()) {
                    return std::unexpected(no_match(name));
                }
                return Resolution{.provider = provider->name, .model = model->id};
            }
            if (auto exact = candidates_for(exact_id); !exact.empty()) {
                return pick(std::move(exact), default_profile);
            }
            return std::unexpected(
                Error{.code = Code::no_match,
                      .message = std::format("{} lists no model \"{}\"", provider->name, id),
                      .fix = std::format("lol models {}", provider->profile)});
        }
    }

    // 2–3. Exact id, path suffix, the same letters, tokens, compact run: the first level with a
    // (narrowed) match wins, so a precise match never loses to a looser one.
    for (const Match match :
         std::array<Match, 5>{exact_id, path_suffix, same_letters, all_tokens, compact_run}) {
        if (auto candidates = candidates_for(match); !candidates.empty()) {
            return pick(std::move(candidates), default_profile);
        }
    }
    return std::unexpected(no_match(name));
}

std::string describe(std::string_view name, const Resolution& resolution) {
    return std::format("{} → {}", trim(name), resolution.ref());
}

} // namespace lol::config
