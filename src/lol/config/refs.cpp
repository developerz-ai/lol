#include "lol/config/refs.hpp"

#include "lol/config/config.hpp"
#include "lol/config/host_order.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <iterator>
#include <optional>
#include <ranges>
#include <utility>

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

// The letters of a word that may go on with a version: "hy4" → "hy".
std::string_view stem(std::string_view word) {
    return word.substr(0, std::min(word.find_first_of("0123456789"), word.size()));
}

// What people write for a family that is no part of its name.
constexpr std::string_view kShort = "ds";
constexpr std::string_view kLong = "deepseek";

// The words of a name as people type it: "dsv4.1" → ds, 4, 1.
std::vector<std::string> said_tokens(std::string_view name) {
    std::vector<std::string> out;
    for (auto& word : tokens(name)) {
        const auto family = stem(word);
        if (family.size() < word.size() && (family == kShort || family == "dsv")) {
            out.emplace_back(kShort);
            word.erase(0, family.size());
        }
        out.push_back(std::move(word));
    }
    return out;
}

// A word of an id is the one somebody said: "v4" is "4" as well.
bool is_said(std::string_view have, std::string_view said) {
    return have == said || (said == kShort && have == kLong) ||
           (!said.empty() && is_digit(said.front()) && have.starts_with('v') &&
            have.substr(1) == said);
}

std::string_view trim(std::string_view s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) {
        return {};
    }
    return s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
}

// Splits "<name> from <words>" at the first " from ", " on " or " via ": "gpt from chatgpt on
// work".
std::pair<std::string_view, std::string_view> split_from(std::string_view query) {
    const auto lowered = lowercase(query);
    std::size_t at = std::string::npos;
    std::size_t end = 0;
    for (const std::string_view word : {" from ", " on ", " via "}) {
        if (const auto found = lowered.find(word); found < at) {
            at = found;
            end = found + word.size();
        }
    }
    if (at == std::string::npos) {
        return {query, {}};
    }
    return {trim(query.substr(0, at)), trim(query.substr(end))};
}

// The words after "from", compacted, without articles and further ones of its kind: "the router's
// openrouter" → router, openrouter.
std::vector<std::string> narrowing_words(std::string_view from) {
    static constexpr std::array<std::string_view, 8> kSmall{
        "the", "a", "an", "my", "our", "from", "on", "via"};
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
        if (!compacted.empty() && !std::ranges::contains(kSmall, compacted)) {
            out.push_back(std::move(compacted));
        }
    }
    return out;
}

// As people type it, and `lol use` shows it.
std::string_view profile_of(const CatalogProvider& provider) {
    return provider.profile.empty() ? "default" : std::string_view{provider.profile};
}

// What a "from" word can name about a provider: its name segments, host labels and registrable
// domain ("api.z.ai" → "zai").
std::vector<std::string> provider_terms(const CatalogProvider& provider) {
    std::vector<std::string> terms{
        compact(profile_of(provider)), compact(provider.name), compact(host_of(provider.url))};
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

// `word` is the model's vendor, or whose account serves it.
bool names_account(std::string_view word, const CatalogModel& model) {
    return std::ranges::contains(id_prefix_terms(model.id), word) ||
           std::ranges::contains(model.sold_as, word, compact);
}

// What `word` may say of a model beside its id: that, or a part of its provider's name.
bool names_seller(std::string_view word,
                  const CatalogProvider& provider,
                  const CatalogModel& model) {
    for (auto&& part : std::views::split(std::string_view{provider.name}, '.')) {
        if (compact(std::string_view{part.begin(), part.end()}) == word) {
            return true;
        }
    }
    return names_account(word, model);
}

// `name` without the words that names_seller() takes for this model: "work openrouter hy 4 flash" →
// "hy4flash". Empty when there are none, or nothing is left that tells one model from another.
std::string
without_seller(std::string_view name, const CatalogProvider& provider, const CatalogModel& model) {
    std::string left;
    bool named = false;
    for (const auto& word : tokens(name)) {
        const bool seller = names_seller(word, provider, model);
        named = named || seller;
        left += seller ? std::string{} : word;
    }
    return named && left.size() > 1 ? left : std::string{};
}

// `word` is the provider's profile, or its whole name: whoever says it means no other account.
bool is_place(std::string_view word, const CatalogProvider& provider) {
    return compact(profile_of(provider)) == word || compact(provider.name) == word;
}

// Nothing in `words` names a place that `model` of `provider` is not from. `openrouter` can be
// both, a provider and whose account a gateway's model is.
bool from_there(const std::vector<std::string>& words,
                std::span<const CatalogProvider> catalog,
                const CatalogProvider& provider,
                const CatalogModel& model) {
    return std::ranges::all_of(words, [&](const std::string& word) {
        return is_place(word, provider) || names_seller(word, provider, model) ||
               std::ranges::none_of(catalog, [&](const auto& p) { return is_place(word, p); });
    });
}

struct Candidate {
    const CatalogProvider* provider;
    const CatalogModel* model;
    std::size_t order; // position in the catalog
};

// Each "from" word scores 2 when it names the provider itself, or the account behind a gateway,
// and 1 when it names the id's prefix: "from z.ai" prefers provider `zai` over a router's `zai/…`
// id; "the router's openrouter" prefers the router's `openrouter/…` ids over OpenRouter itself.
std::size_t narrowing_score(const Candidate& c, const std::vector<std::string>& words) {
    const auto own = provider_terms(*c.provider);
    const auto prefix = id_prefix_terms(c.model->id);
    std::size_t score = 0;
    for (const auto& word : words) {
        if (std::ranges::find(own, word) != own.end() ||
            std::ranges::contains(c.model->sold_as, word, compact)) {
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

using Match = bool (*)(std::string_view name,
                       const CatalogProvider& provider,
                       const CatalogModel& model);

bool exact_id(std::string_view name,
              const CatalogProvider& /*provider*/,
              const CatalogModel& model) {
    return iequals(name, model.id);
}

bool path_suffix(std::string_view name,
                 const CatalogProvider& /*provider*/,
                 const CatalogModel& model) {
    const std::string_view id = model.id;
    return id.size() > name.size() && id.at(id.size() - name.size() - 1) == '/' &&
           iequals(id.substr(id.size() - name.size()), name);
}

// The whole id, or its end after a slash, spelled another way: "zai/glm-4.6" → "z-ai/glm-4.6", and
// never "z-ai/glm-4.6v", which only starts the same.
// Who sells it may be named beside it: "openrouter hy4 flash" → "tencent/hy4-flash", never the
// newer "tencent/hy4.1-flash".
bool same_letters(std::string_view name,
                  const CatalogProvider& provider,
                  const CatalogModel& model) {
    const auto wanted = compact(name);
    const auto alone = without_seller(name, provider, model);
    std::string_view id = model.id;
    while (compact(id) != wanted && (alone.empty() || compact(id) != alone)) {
        const auto slash = id.find('/');
        if (slash == std::string_view::npos) {
            return false;
        }
        id.remove_prefix(slash + 1);
    }
    return true;
}

// Every word of the name is a token of the id, or names who sells it: "kimi k3" →
// "moonshotai/kimi-k3", "glm/zai" → "z-ai/glm-5.4", "chatgpt". Numbers in a row are one version:
// "opus 5.5" is not "claude-opus-5.6". "ds 4.1" → "deepseek/deepseek-v4.1".
bool all_tokens(std::string_view name, const CatalogProvider& provider, const CatalogModel& model) {
    if (std::ranges::contains(model.sold_as, compact(name), compact)) { // "z.ai" is two tokens
        return true;
    }
    const auto have = tokens(model.id);
    const auto wanted = said_tokens(name);
    bool of_the_model = false; // a provider's name alone would be every model it has
    // "k3.1" is k3, 1: one version. "70b" is a size and "0731" a date, wherever they stand.
    const auto goes_on = [](const std::string& t) {
        return is_digit(t.front()) && t.back() != 'b' && std::ranges::count_if(t, is_digit) < 3;
    };
    for (auto at = wanted.begin(); at != wanted.end();) {
        const bool version = std::ranges::any_of(*at, is_digit) && at->back() != 'b';
        const auto end =
            version ? std::find_if_not(std::next(at), wanted.end(), goes_on) : std::next(at);
        const bool in_id = std::search(have.begin(), have.end(), at, end, is_said) != have.end();
        if (!in_id && !names_seller(*at, provider, model)) {
            return false;
        }
        of_the_model = of_the_model || in_id || names_account(*at, model);
        at = end;
    }
    return of_the_model;
}

// A model in a slower or dearer way, `…:batch` or `…:tee`, which is for who says that word.
bool unasked_variant(std::string_view name, const CatalogModel& model) {
    constexpr std::array<std::string_view, 2> kAskedFor{"batch", "tee"};
    const std::string_view id = model.id;
    const auto colon = id.rfind(':');
    return colon != std::string_view::npos &&
           std::ranges::contains(kAskedFor, id.substr(colon + 1)) &&
           !std::ranges::contains(tokens(name), id.substr(colon + 1));
}

// The name's letters and digits are a run of the id's: "opus5" → "claude-opus-5-5".
bool compact_run(std::string_view name,
                 const CatalogProvider& provider,
                 const CatalogModel& model) {
    const auto id = compact(model.id);
    const auto alone = without_seller(name, provider, model);
    return id.contains(compact(name)) || (!alone.empty() && id.contains(alone));
}

Error no_match(std::string_view what) {
    return Error{.code = Code::no_match,
                 .message = std::format("no model matches \"{}\"", what),
                 .fix = "lol models"};
}

Resolution
pick(std::vector<Candidate> candidates, std::string_view default_profile, std::string_view in_use) {
    for (const auto& c : candidates) {
        if (Resolution r{.provider = c.provider->name, .model = c.model->id}; r.ref() == in_use) {
            return r;
        }
    }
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

// OpenRouter serves it, itself or as an account of a gateway, which passes the ending of an id on.
bool of_openrouter(const Resolution& found, std::span<const CatalogProvider> catalog) {
    const auto provider = std::ranges::find(catalog, found.provider, &CatalogProvider::name);
    if (provider == catalog.end()) {
        return false;
    }
    const auto model = std::ranges::find(provider->models, found.model, &CatalogModel::id);
    return at_openrouter(provider->url) ||
           (model != provider->models.end() && names_account("openrouter", *model));
}

// A name without a word or an ending for OpenRouter's hosts, against what the providers list.
std::expected<Resolution, Error> resolve_listed(std::string_view name,
                                                std::span<const CatalogProvider> catalog,
                                                std::string_view default_profile,
                                                std::string_view in_use) {
    // Plain locals, not structured bindings: the lambda below captures them.
    const auto split = split_from(trim(name));
    const std::string_view model_part = split.first;
    const std::string_view from_part = split.second;
    if (compact(model_part).empty()) {
        return std::unexpected(no_match(name));
    }

    const auto words = narrowing_words(from_part);
    // Of `profile` alone, where one is given.
    const auto candidates_for = [&](Match match, const std::string_view* profile = nullptr) {
        std::vector<Candidate> candidates;
        std::size_t order = 0;
        for (const auto& provider : catalog) {
            for (const auto& model : provider.models) {
                if ((profile == nullptr || provider.profile == *profile) &&
                    match(model_part, provider, model) && !unasked_variant(model_part, model) &&
                    from_there(words, catalog, provider, model)) {
                    candidates.push_back(
                        Candidate{.provider = &provider, .model = &model, .order = order});
                }
                ++order;
            }
        }
        auto kept = narrow(std::move(candidates), words);
        if (std::ranges::any_of(kept, [](const Candidate& c) {
                return c.model->billing == "subscription";
            })) { // paid for already: a bill by the token is for words that leave no other
            std::erase_if(kept, [&](const Candidate& c) {
                return c.model->billing == "metered" &&
                       c.provider->name + "/" + c.model->id != in_use;
            });
        }
        return kept;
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
        if (provider == catalog.end() && candidates_for(exact_id).empty()) {
            // `work/gpt`: any name, in the profile `work`.
            std::vector<CatalogProvider> there;
            std::ranges::copy_if(catalog, std::back_inserter(there), [&](const auto& p) {
                return iequals(profile_of(p), provider_name);
            });
            if (!there.empty()) {
                return resolve_listed(
                    name.substr(name.find('/') + 1), there, there.front().profile, in_use);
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
                return pick(std::move(exact), default_profile, in_use);
            }
            return std::unexpected(
                Error{.code = Code::no_match,
                      .message = std::format("{} lists no model \"{}\"", provider->name, id),
                      .fix = std::format("lol models {}", provider->profile)});
        }
    }

    // 2–3. Exact id, path suffix, the same letters, tokens, compact run: the first level with a
    // (narrowed) match wins, so a precise match never loses to a looser one. In the profile in use
    // first, unless the words say where: another one's account is not spent on a better spelling.
    const auto best_of = [&](const std::string_view* profile) -> std::optional<Resolution> {
        for (const Match match :
             std::array<Match, 5>{exact_id, path_suffix, same_letters, all_tokens, compact_run}) {
            if (auto candidates = candidates_for(match, profile); !candidates.empty()) {
                return pick(std::move(candidates), default_profile, in_use);
            }
        }
        return std::nullopt;
    };
    if (words.empty()) {
        if (auto here = best_of(&default_profile)) {
            return std::move(*here);
        }
    }
    if (auto anywhere = best_of(nullptr)) {
        return std::move(*anywhere);
    }
    return std::unexpected(no_match(name));
}

} // namespace

Error only_openrouter(const HostWish& wish, std::string_view ref) {
    return Error{.code = Code::invalid,
                 .message = std::format("\"{}\" says which of OpenRouter's hosts answers, and this "
                                        "is {}",
                                        wish.word.empty() ? wish.ending : wish.word,
                                        ref),
                 .fix = "leave it out, or name OpenRouter's: <model> from openrouter"};
}

std::expected<Resolution, Error> resolve(std::string_view name,
                                         std::span<const CatalogProvider> catalog,
                                         std::string_view default_profile,
                                         std::string_view in_use) {
    const auto now = listed_id(in_use); // on whatever host: it is the same model
    const auto wish = host_wish(name);
    if (wish.word.empty()) {
        auto found = resolve_listed(name, catalog, default_profile, now);
        if (found || wish.ending.empty()) { // a gateway may list an id with its ending
            return found;
        }
    }
    if (wish.name.empty()) {
        return std::unexpected(
            Error{.code = Code::invalid,
                  .message = std::format("\"{}\" says which host answers, not which model", name),
                  .fix = std::format("name the model too: glm{}",
                                     wish.word.empty() ? wish.ending : ", " + wish.word)});
    }
    auto found = resolve_listed(wish.name, catalog, default_profile, now);
    if (!found) {
        return found;
    }
    if (!of_openrouter(*found, catalog)) {
        return std::unexpected(only_openrouter(wish, found->ref()));
    }
    found->model += wish.ending;
    return found;
}

bool may_run_on(const Resolution& found,
                std::string_view name,
                std::span<const CatalogProvider> catalog,
                std::string_view default_profile) {
    const auto provider = std::ranges::find(catalog, found.provider, &CatalogProvider::name);
    if (provider == catalog.end() || provider->profile == default_profile) {
        return true;
    }
    const auto lowered = lowercase(trim(name));
    const auto [model_part, from_part] = split_from(lowered);
    auto words = narrowing_words(from_part);
    std::ranges::move(tokens(model_part), std::back_inserter(words));
    return lowered.starts_with(lowercase(provider->name) + "/") ||
           std::ranges::any_of(words, [&](const auto& word) { return is_place(word, *provider); });
}

std::vector<Resolution> near(std::string_view name,
                             std::span<const CatalogProvider> catalog,
                             std::string_view default_profile,
                             std::size_t most) {
    const auto wish = host_wish(name);
    const auto [model_part, from_part] = split_from(wish.name);
    auto said = narrowing_words(from_part);
    const auto wanted = said_tokens(model_part);
    said.insert(said.end(), wanted.begin(), wanted.end());
    const auto there = [&](const CatalogProvider& p) {
        return std::ranges::any_of(said, [&](const auto& word) { return is_place(word, p); });
    };
    const bool anywhere_named = std::ranges::any_of(catalog, there);

    struct Near {
        Resolution model;
        std::size_t shared = 0;
        std::int64_t created = 0;
    };

    std::vector<Near> found;
    for (const auto& p : catalog) {
        if (anywhere_named ? !there(p) : p.profile != default_profile) {
            continue;
        }
        for (const auto& m : p.models) {
            const auto have = tokens(m.id);
            std::size_t shared = 0;
            // Of the first word, the family: "hy4 flash" is a hy first, then a flash.
            std::size_t weight = 4;
            for (const auto& word : wanted) {
                if (names_seller(word, p, m)) {
                    continue; // all of an account's models share that
                }
                const auto root = stem(word);
                const bool in_id = std::ranges::any_of(
                    have, [&](const auto& each) { return is_said(each, word); });
                shared += in_id ? 2 * weight : 0;
                const bool of_family = std::ranges::any_of(
                    have, [&](const auto& each) { return is_said(stem(each), root); });
                shared += root.size() > 1 && of_family ? weight : 0;
                weight = 1;
            }
            if (shared > 0) {
                found.push_back({.model = {.provider = p.name, .model = m.id},
                                 .shared = shared,
                                 .created = m.created});
            }
        }
    }
    std::ranges::stable_sort(found, std::ranges::greater{}, [](const Near& n) {
        return std::pair{n.shared, n.created};
    });
    std::vector<Resolution> out;
    for (auto& n : found | std::views::take(most)) {
        out.push_back(std::move(n.model));
    }
    return out;
}

std::string describe(std::string_view name, const Resolution& resolution) {
    return std::format("{} → {}", trim(name), resolution.ref());
}

} // namespace lol::config
