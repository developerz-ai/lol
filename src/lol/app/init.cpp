#include "lol/app/init.hpp"

#include "lol/app/lock_dir.hpp"
#include "lol/config/host_order.hpp"
#include "lol/config/private_dir.hpp"
#include "lol/net/url.hpp"
#include "lol/provider/endpoint.hpp"
#include "lol/ui/format.hpp"
#include "lol/ui/model_list.hpp"
#include "lol/ui/pastes.hpp"

#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::app {

namespace {

struct Preset {
    std::string_view name; // default provider name
    std::string_view label;
    std::string_view url;      // empty: asked ("other")
    std::string_view key_hint; // the env var people usually have, offered as `$VAR`
    std::string_view keys_at;  // the page where one gets a key
};

constexpr std::array<Preset, 7> kPresets{{
    {.name = "openrouter",
     .label = "openrouter",
     .url = "https://openrouter.ai/api/v1",
     .key_hint = "OPENROUTER_API_KEY",
     .keys_at = "https://openrouter.ai/keys"},
    {.name = "zai",
     .label = "z.ai",
     .url = "https://api.z.ai/api/coding/paas/v4",
     .key_hint = "ZAI_API_KEY",
     .keys_at = "https://z.ai/manage-apikey/apikey-list"},
    {.name = "anthropic",
     .label = "anthropic",
     .url = "https://api.anthropic.com",
     .key_hint = "ANTHROPIC_API_KEY",
     .keys_at = "https://platform.claude.com/settings/keys"},
    {.name = "openai",
     .label = "openai",
     .url = "https://api.openai.com/v1",
     .key_hint = "OPENAI_API_KEY",
     .keys_at = "https://platform.openai.com/api-keys"},
    {.name = "deepseek",
     .label = "deepseek",
     .url = "https://api.deepseek.com",
     .key_hint = "DEEPSEEK_API_KEY",
     .keys_at = "https://platform.deepseek.com/api_keys"},
    {.name = "ollama",
     .label = "ollama (local)",
     .url = "http://localhost:11434/v1",
     .key_hint = {},
     .keys_at = {}},
    {.name = {},
     .label = "other (any URL: a router signs you in, else a key)",
     .url = {},
     .key_hint = {},
     .keys_at = {}},
}};

Error cancelled() {
    return Error{
        .exit = Exit::stopped, .message = "init cancelled; nothing saved", .fix = "lol init"};
}

std::string trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())) != 0) {
        s.remove_prefix(1);
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())) != 0) {
        s.remove_suffix(1);
    }
    return std::string{s};
}

// The input ended with a question open.
Error no_answer(const InitIo& io) {
    return io.unattended ? *io.unattended : cancelled();
}

std::expected<std::string, Error> ask(const InitIo& io, std::string_view prompt) {
    auto line = io.ask(prompt);
    if (!line) {
        return std::unexpected(no_answer(io));
    }
    return trim(*line);
}

// `name` or `profile.name`, each part [A-Za-z0-9_-]+.
bool valid_name(std::string_view name) {
    if (name.empty() || std::ranges::count(name, '.') > 1 || name.front() == '.' ||
        name.back() == '.') {
        return false;
    }
    return std::ranges::all_of(name, [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || c == '-' || c == '.';
    });
}

// The ids are a server's words: clean on the terminal, as they are in what is saved.
std::string listing(const std::vector<std::string>& models) {
    std::string out;
    for (std::size_t i = 0; i < models.size() && i < 3; ++i) {
        out += (i ? ", " : "") + ui::show::one_line(models[i]);
    }
    if (models.size() > 3) {
        out += ", …";
    }
    return out;
}

struct Checked {
    config::Provider provider;
    std::vector<std::string> models;
};

// What Enter at the key prompt means: keep the key the provider has (a replace), the usual env
// var (a preset), or nothing (keyless).
struct KeyDefault {
    std::string_view keep; // the current key, when replacing one
    std::string_view hint; // the env var a preset suggests

    [[nodiscard]] std::string prompt() const {
        if (!keep.empty()) {
            return "  key (hidden) [keep current] > ";
        }
        if (!hint.empty()) {
            return std::format("  key (hidden) [${}] > ", hint);
        }
        return "  key (hidden) ['-' none] > ";
    }

    // What Enter stands for.
    [[nodiscard]] std::string key() const {
        if (!keep.empty()) {
            return std::string{keep};
        }
        return hint.empty() ? std::string{} : std::format("${}", hint);
    }
};

// Whether a key meant for `before` may go to `after`: the same scheme, host and port. An url that
// does not parse is another origin.
bool same_origin(std::string_view before, std::string_view after) {
    const auto a = net::parse_url(before);
    const auto b = net::parse_url(after);
    return a && b && a->origin() == b->origin();
}

// `provider` with the models it lists now, said in one line; or why not, said as well.
std::expected<Checked, NoList> check(const InitIo& io,
                                     const ListModels& list_models,
                                     config::Provider provider,
                                     std::string_view called) {
    std::expected<std::vector<std::string>, NoList> models;
    if (auto safe = provider::check_request(
            {.name = provider.name, .base_url = provider.url, .key = provider.key});
        safe) {
        models = list_models(provider);
    } else { // by what stands for the key: a variable or a command gives one
        models = std::unexpected(NoList{.why = std::move(safe.error().message),
                                        .look = std::move(safe.error().fix),
                                        .change = {},
                                        .key = false});
    }
    if (models && models->empty()) {
        models = std::unexpected(
            NoList{.why = "the provider lists no models",
                   .look = "a server of your own must load one first (ollama pull <model>), a "
                           "router needs an account this key may use",
                   .change = {},
                   .key = false});
    }
    if (!models) {
        io.say(std::format("  ✗ {}: {}", called, models.error().why));
        return std::unexpected(std::move(models.error()));
    }
    io.say(std::format("  ✓ {}: {} models ({})", called, models->size(), listing(*models)));
    if (!config::at_openrouter(provider.url)) {
        provider.sort.clear(); // it moved away: there are no hosts to sort at the new url
    }
    return Checked{.provider = std::move(provider), .models = std::move(*models)};
}

// The url a line stands for, or why it is none. A bare host is https, on this machine and one's own
// network http, where a server has no certificate. A single word is no host: it may be a key in the
// wrong place, and looking it up would send it to a name server.
std::expected<std::string, std::string> full_url(std::string_view typed) {
    std::string url{typed};
    if (!typed.contains("://")) {
        const auto host = typed.substr(0, typed.find('/'));
        if (!host.contains('.') && !host.contains(':') && host != "localhost") {
            return std::unexpected("not a URL: it takes that of an OpenAI- or Anthropic-compatible "
                                   "API, such as https://router.example.com");
        }
        const auto here = "http://" + url;
        url = provider::check_request({.base_url = here}) ? here : "https://" + url;
    }
    if (const auto parsed = net::parse_url(url); !parsed) {
        return std::unexpected(parsed.error().message);
    }
    if (const auto safe = provider::check_request({.base_url = url}); !safe) {
        return std::unexpected(std::format("http:// would send the key in clear text (it is for a "
                                           "server on this machine or, without a key, on your own "
                                           "network): {}",
                                           safe.error().fix));
    }
    while (url.ends_with('/')) {
        url.pop_back();
    }
    return url;
}

// Asks for a url; Enter keeps `now`, where there is one.
std::expected<std::string, Error> ask_url(const InitIo& io, std::string_view now) {
    while (true) {
        auto typed = ask(
            io, now.empty() ? std::string{"  url       > "} : std::format("  url [{}] > ", now));
        if (!typed) {
            return std::unexpected(typed.error());
        }
        if (typed->empty() && !now.empty()) {
            return std::string{now};
        }
        auto url = full_url(*typed);
        if (url) {
            return std::move(*url);
        }
        io.say("  " + url.error());
    }
}

// `provider` with the key its router gave lol, checked. nullopt: there is no sign-in at its origin.
std::optional<std::expected<Checked, NoKey>> sign_in_at(const InitIo& io,
                                                        const ListModels& list_models,
                                                        const SignIn& sign_in,
                                                        config::Provider provider) {
    const auto failed = [](std::string why, std::string look) {
        return std::unexpected(
            NoKey{.end = NoKey::End::failed, .why = std::move(why), .look = std::move(look)});
    };
    auto found = sign_in.find(provider);
    if (!found) {
        return failed(std::format("{}: {}", provider.name, found.error().why),
                      std::move(found.error().look));
    }
    std::optional<DeviceGrant> grant = std::move(*found);
    if (!grant) {
        return std::nullopt;
    }
    grant->profile = provider.profile.empty() ? provider.name : provider.profile;
    auto key = sign_in.key(*grant);
    if (!key) {
        return std::unexpected(std::move(key.error()));
    }
    provider.key = std::move(*key);
    auto checked = check(io, list_models, provider, provider.name);
    if (!checked && !checked.error().key && provider.url != grant->origin) {
        // The url of a page of the router, from a browser: its API is at the origin.
        provider.url = grant->origin;
        checked = check(io, list_models, provider, provider.name);
    }
    if (!checked) {
        return failed(std::format("signed in at {}, but the key does not work", grant->origin),
                      std::move(checked.error().look));
    }
    return std::move(*checked);
}

// Where the key of a provider comes from.
enum class KeyFrom : std::uint8_t {
    typing,
    router, // its url was typed: a sign-in there comes first, a key is typed where there is none
};

// What a sign-in that gave no key means for the whole `lol init`.
enum class AfterNoKey : std::uint8_t { ask_url, end };

// A key that passes the live check. The url is asked for again when that, not the key, is what
// failed: a wrong url would refuse every key. The name is fixed by then. `-` is keyless whatever
// the default.
std::expected<Checked, Error> get_key(const InitIo& io,
                                      const ListModels& list_models,
                                      const SignIn& sign_in,
                                      config::Provider provider,
                                      KeyDefault fallback,
                                      KeyFrom from,
                                      AfterNoKey after = AfterNoKey::ask_url) {
    std::string typed; // what `fallback` keeps after a change of the url
    while (true) {
        // Nowhere that the key it gives may not go: that is as good as a key typed there.
        if (from == KeyFrom::router && sign_in.find &&
            provider::check_endpoint({.base_url = provider.url})) {
            if (auto got = sign_in_at(io, list_models, sign_in, provider)) {
                if (*got) {
                    return std::move(**got);
                }
                const auto& none = got->error();
                if (after == AfterNoKey::end || none.end == NoKey::End::stopped) {
                    return std::unexpected(Error{
                        .exit = none.end == NoKey::End::failed ? Exit::config : Exit::stopped,
                        .message = none.why + "; nothing saved",
                        .fix = none.look.empty() ? connect_command(provider.url, provider.profile)
                                                 : none.look});
                }
                io.say("  ✗ " + none.why);
                if (!none.look.empty()) {
                    io.say("  " + none.look);
                }
                auto url = ask_url(io, provider.url);
                if (!url) {
                    return std::unexpected(url.error());
                }
                if (!same_origin(provider.url, *url)) { // Enter hands no key to another server
                    fallback = {};
                }
                provider.url = std::move(*url);
                continue;
            }
        }
        auto key = io.ask_secret(fallback.prompt());
        if (!key) {
            return std::unexpected(no_answer(io));
        }
        provider.key = trim(*key);
        if (provider.key == "-") {
            provider.key.clear(); // keyless (a local server, a free gateway): the check decides
        } else if (provider.key.empty()) {
            provider.key = fallback.key();
        }
        auto checked = check(io, list_models, provider, provider.name);
        if (checked) {
            return std::move(*checked);
        }
        const auto& look = checked.error().look;
        if (checked.error().key) {
            io.say(std::format("  {}{}try another key", look, look.empty() ? "" : ", or "));
            continue;
        }
        io.say("  " + look);
        auto url = ask_url(io, provider.url);
        if (!url) {
            return std::unexpected(url.error());
        }
        // Offered again only where it was sent before: Enter hands no key to another server.
        typed = same_origin(provider.url, *url) ? provider.key : std::string{};
        fallback = {.keep = typed, .hint = {}};
        from = *url == provider.url ? KeyFrom::typing : KeyFrom::router;
        provider.url = std::move(*url);
    }
}

std::string lower(std::string_view s) {
    std::string out{s};
    std::ranges::transform(
        out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

// Why config::save would refuse `name` beside the providers there are, or nothing: refs match
// names case-insensitively, `[search]` and `[fallback]` are tables of their own, `env` is the
// profile of what the environment holds, and `a.b` makes `a` a profile, which a provider named `a`
// cannot be (nor the other way round).
std::optional<std::string> name_problem(const config::Config& cfg, std::string_view name) {
    const auto wanted = lower(name);
    const auto dot = wanted.find('.');
    const auto profile = wanted.substr(0, dot);
    if (wanted == "search" || wanted == "fallback" || profile == "env" ||
        (dot != std::string::npos && (profile == "search" || profile == "fallback"))) {
        return std::format("{} is a name lol keeps for itself", name);
    }
    for (const auto& p : cfg.providers) {
        const auto theirs = lower(p.name);
        const auto their_dot = theirs.find('.');
        if (theirs == wanted) {
            return std::format("{} is taken", name);
        }
        if ((dot == std::string::npos && their_dot != std::string::npos &&
             theirs.substr(0, their_dot) == wanted) ||
            (dot != std::string::npos && their_dot == std::string::npos && theirs == profile)) {
            return std::format(
                "{} would clash with {} (a profile and a provider share a name)", name, p.name);
        }
    }
    return std::nullopt;
}

// The preset a line picks: its number, or its name or label as far as it is typed ("open" is none:
// two start with it).
const Preset* preset_of(std::string_view choice) {
    const auto wanted = lower(choice);
    const Preset* found = nullptr;
    for (std::size_t i = 0; i < kPresets.size() && !wanted.empty(); ++i) {
        const auto& p = kPresets[i];
        if (wanted == std::to_string(i + 1) || wanted == p.name) {
            return &p;
        }
        if (p.name.starts_with(wanted) || p.label.starts_with(wanted)) {
            if (found != nullptr) {
                return nullptr;
            }
            found = &p;
        }
    }
    return found;
}

// Asks for a name until it can be saved. Enter takes `fallback`, where there is one, and so does
// the end of a script's input. A name in `known` is taken as it is, however it would clash.
std::expected<std::string, Error> ask_name(const InitIo& io,
                                           const config::Config& cfg,
                                           std::string_view prompt,
                                           std::string_view fallback,
                                           std::span<const config::Provider> known = {}) {
    while (true) {
        auto typed = ask(io, prompt);
        if (!typed && (!io.unattended || fallback.empty())) {
            return typed;
        }
        auto name = typed && !typed->empty() ? *typed : std::string{fallback};
        if (std::ranges::contains(known, name, &config::Provider::name)) {
            return name;
        }
        if (name.empty()) {
            continue;
        }
        if (!valid_name(name)) {
            io.say("  use letters, digits, '_' or '-' (profile.name for a profile)");
        } else if (const auto problem = name_problem(cfg, name)) {
            io.say(std::format("  {}: pick another name, or replace it", *problem));
        } else {
            return name;
        }
    }
}

config::Provider unkeyed(std::string name, std::string url) {
    const auto dot = name.find('.');
    auto profile = dot == std::string::npos ? std::string{} : name.substr(0, dot);
    return {
        .name = std::move(name), .profile = std::move(profile), .url = std::move(url), .key = {}};
}

// `name`, numbered when it cannot be saved: at its end, or, when it is the profile that clashes
// with a provider's name, there (`work-2.router`), as no number at the end would change that.
std::string free_name(const config::Config& cfg, const std::string& name) {
    if (!name_problem(cfg, name)) {
        return name;
    }
    const auto dot = std::min(name.find('.'), name.size());
    // Each provider can be in the way of one number, so one of these is free.
    for (std::size_t n = 2; n <= cfg.providers.size() + 2; ++n) {
        for (const auto at : {name.size(), dot}) {
            auto numbered = name;
            numbered.insert(at, std::format("-{}", n));
            if (!name_problem(cfg, numbered)) {
                return numbered;
            }
        }
    }
    return name; // config::save says why not
}

// What to call the provider at `url`: a preset's name, else the first word of its host that says
// something, `local` for this machine.
std::string name_for(const config::Config& cfg, const net::Url& url, const Preset* preset) {
    std::string name{preset == nullptr ? std::string_view{} : preset->name};
    if (name.empty() && !net::is_ip_literal(url.host) && url.host != "localhost") {
        std::string_view host = url.host;
        for (const std::string_view common : {"api.", "www."}) {
            if (host.starts_with(common) && std::ranges::count(host, '.') > 1) {
                host.remove_prefix(common.size());
            }
        }
        name = host.substr(0, host.find('.'));
    }
    if (!valid_name(name)) {
        name = "local";
    }
    return free_name(cfg, name);
}

// What a new user is asked, and no more: whose key, and the key. A url of one's own comes before
// its name, which then has a default; a preset is called as it is, so nobody types a key at the
// prompt for a name, where it would show and be saved as one.
std::expected<Checked, Error> add_provider(const InitIo& io,
                                           const ListModels& list_models,
                                           const SignIn& sign_in,
                                           const config::Config& cfg) {
    io.say("  whose key do you have?");
    for (std::size_t i = 0; i < kPresets.size(); ++i) {
        io.say(std::format("    {} {}", i + 1, kPresets[i].label));
    }
    const Preset* preset = nullptr;
    while (preset == nullptr) {
        auto choice = ask(io, "  > ");
        if (!choice) {
            return std::unexpected(choice.error());
        }
        preset = preset_of(*choice);
        if (preset == nullptr) {
            io.say(std::format("  its number, 1-{}, or its name", kPresets.size()));
        }
    }
    std::string url{preset->url};
    if (url.empty()) {
        auto typed = ask_url(io, {});
        if (!typed) {
            return std::unexpected(typed.error());
        }
        url = std::move(*typed);
    }
    const auto parsed = net::parse_url(url);
    if (!parsed) { // ask_url read it before
        return std::unexpected(setup_error(parsed.error().message));
    }
    auto name = name_for(cfg, *parsed, preset);
    if (name != preset->name) {
        if (!preset->name.empty()) {
            io.say(
                std::format("  there is one called {}: this one needs another name", preset->name));
        }
        auto typed = ask_name(io, cfg, std::format("  name [{}] > ", name), name);
        if (!typed) {
            return std::unexpected(typed.error());
        }
        name = std::move(*typed);
    }
    if (!preset->keys_at.empty()) {
        io.say(std::format("  a key is made at {}", preset->keys_at));
    }
    return get_key(io,
                   list_models,
                   sign_in,
                   unkeyed(std::move(name), std::move(url)),
                   KeyDefault{.keep = {}, .hint = preset->key_hint},
                   preset->url.empty() ? KeyFrom::router : KeyFrom::typing);
}

// The provider `lol init <url>` is about: one that is configured at that origin, or a new one.
struct Target {
    config::Provider provider;
    std::string_view key_hint{}; // of a new one
    bool known = false;
};

std::expected<Target, Error>
target_of(const InitIo& io, const config::Config& cfg, const std::string& url) {
    std::vector<config::Provider> there;
    std::ranges::copy_if(cfg.providers, std::back_inserter(there), [&](const auto& p) {
        return same_origin(p.url, url);
    });
    if (there.size() == 1) {
        return Target{.provider = there.front(), .known = true};
    }
    // The url as it is configured names one of several at its origin.
    if (std::ranges::count(there, url, &config::Provider::url) == 1) {
        return Target{.provider = *std::ranges::find(there, url, &config::Provider::url),
                      .known = true};
    }
    const auto parsed = net::parse_url(url);
    if (!parsed) { // full_url read it before
        return std::unexpected(setup_error(parsed.error().message));
    }
    const auto* const preset =
        std::ranges::find_if(kPresets, [&](const Preset& p) { return same_origin(p.url, url); });
    const bool is_preset = preset != kPresets.end();
    std::string prompt;
    std::string fallback;
    if (there.empty()) {
        fallback = name_for(cfg, *parsed, is_preset ? preset : nullptr);
        prompt = std::format("  name [{}], or profile.name to keep accounts apart > ", fallback);
    } else {
        std::string names;
        for (const auto& p : there) {
            names += (names.empty() ? "" : ", ") + p.name;
        }
        io.say(std::format("  {} has {}", shown_origin(*parsed), names));
        prompt = "  which one gets a new key? its name, or a new one > ";
    }
    auto name = ask_name(io, cfg, prompt, fallback, there);
    if (!name) {
        return std::unexpected(name.error());
    }
    if (const auto one = std::ranges::find(there, *name, &config::Provider::name);
        one != there.end()) {
        return Target{.provider = *one, .known = true};
    }
    // A bare host of a preset stands for its API, which is not at the root.
    const bool whole = !is_preset || parsed->target != "/";
    return Target{.provider = unkeyed(std::move(*name), whole ? url : std::string{preset->url}),
                  .key_hint = is_preset ? preset->key_hint : std::string_view{}};
}

// The same for `lol connect`, which asks only what nobody can guess: which one of several.
std::expected<Target, Error> target_in(const InitIo& io,
                                       const config::Config& cfg,
                                       const std::string& url,
                                       const std::string& profile) {
    const auto refused = [&](std::string why) {
        return std::unexpected(
            setup_error(std::move(why), std::format("lol connect {} <another profile>", url)));
    };
    const auto parsed = net::parse_url(url);
    if (!parsed) { // full_url read it before
        return std::unexpected(setup_error(parsed.error().message));
    }
    const auto* const at =
        std::ranges::find_if(kPresets, [&](const Preset& p) { return same_origin(p.url, url); });
    const auto* const preset = at == kPresets.end() ? nullptr : at;
    const auto added = [&](std::string name) {
        // A bare host of a preset stands for its API, which is not at the root.
        const bool whole = preset == nullptr || parsed->target != "/";
        return Target{.provider = unkeyed(std::move(name), whole ? url : std::string{preset->url}),
                      .key_hint = preset == nullptr ? std::string_view{} : preset->key_hint};
    };
    if (profile.empty()) {
        const bool known = std::ranges::any_of(
            cfg.providers, [&](const auto& p) { return same_origin(p.url, url); });
        return known ? target_of(io, cfg, url) : added(name_for(cfg, *parsed, preset));
    }
    std::vector<config::Provider> there;
    std::ranges::copy_if(cfg.providers, std::back_inserter(there), [&](const auto& p) {
        return same_origin(p.url, url) &&
               (lower(p.name) == lower(profile) ||
                lower(p.profile.empty() ? "default" : p.profile) == lower(profile));
    });
    if (there.size() == 1) {
        return Target{.provider = there.front(), .known = true};
    }
    if (there.size() > 1) {
        return refused(std::format("{} has {} providers there: name one, as {}",
                                   profile,
                                   there.size(),
                                   there.front().name));
    }
    const std::string own{preset == nullptr ? std::string_view{"router"} : preset->name};
    const auto name = lower(profile) == "default" ? own
                      : profile.contains('.')     ? profile
                                                  : std::format("{}.{}", profile, own);
    if (!valid_name(name)) {
        return refused(std::format("{} is no profile's name: letters, digits, '_' or '-'",
                                   ui::show::one_line(profile)));
    }
    for (const auto& p : cfg.providers) {
        if (lower(p.name) == lower(name)) {
            return refused(std::format("{} is at {}", p.name, p.url));
        }
    }
    if (const auto problem = name_problem(cfg, name)) {
        return refused(*problem);
    }
    return added(name);
}

// Resolves the typed default against the checked catalogs: `provider/model` exact, whichever
// provider it names, else a bare model id (first provider serving it; an id may hold a slash).
std::optional<std::string> resolve_default(std::string_view typed,
                                           const std::vector<Checked>& checked) {
    for (const bool qualified : {true, false}) {
        for (const auto& c : checked) {
            for (const auto& m : c.models) {
                auto ref = std::format("{}/{}", c.provider.name, m);
                if (typed == (qualified ? ref : m)) {
                    return ref;
                }
            }
        }
    }
    return std::nullopt;
}

// Asks for the default model; Enter takes the strongest of the first provider checked.
std::expected<std::string, Error> ask_default(const InitIo& io,
                                              const std::vector<Checked>& checked) {
    const auto suggestion = suggest_default(checked.front().models);
    while (true) {
        auto typed =
            ask(io, std::format("  default model [{}] > ", ui::show::one_line(suggestion)));
        if (!typed) {
            return typed;
        }
        if (auto ref = resolve_default(typed->empty() ? suggestion : *typed, checked)) {
            return std::move(*ref);
        }
        io.say(std::format("  {} is not served by the providers checked now", *typed));
    }
}

// Drops what was checked for `name` this run: a deleted provider must not be offered as the
// default, and a replaced one is checked again.
void forget(std::vector<Checked>& checked, std::string_view name) {
    std::erase_if(checked, [&](const Checked& c) { return c.provider.name == name; });
}

// What a model is for, as its id says it: general work, or a small one (or a rate variant of
// one, `:free`), or another trade.
enum class Trade : std::uint8_t { work, small, other };

Trade trade_of(std::string_view id) {
    constexpr std::array<std::string_view, 13> kOther{"embed",
                                                      "audio",
                                                      "realtime",
                                                      "speech",
                                                      "image",
                                                      "transcribe",
                                                      "tts",
                                                      "moderation",
                                                      "search",
                                                      "whisper",
                                                      "dall-e",
                                                      "rerank",
                                                      "video"};
    constexpr std::array<std::string_view, 7> kSmall{
        "-mini", "-nano", "-lite", "-flash", "-small", "-tiny", "-air"}; // not gemini
    const auto named = [id](std::string_view word) { return id.contains(word); };
    return std::ranges::any_of(kOther, named)                       ? Trade::other
           : id.contains(':') || std::ranges::any_of(kSmall, named) ? Trade::small
                                                                    : Trade::work;
}

} // namespace

std::string suggest_default(std::span<const std::string> models) {
    // The newest, then the plain id: "opus-4-8" before the dated "opus-4-8-20261101", which is the
    // same one pinned.
    const auto better = [](const std::string& a, const std::string& b) {
        const auto left = ui::model_version(a);
        const auto right = ui::model_version(b);
        return left != right ? left > right : std::pair{a.size(), a} < std::pair{b.size(), b};
    };
    // Families in order of coding strength as of the spec, then a model of none of them. A small
    // one only where no model for work is listed, and one of another trade last.
    constexpr std::array<std::string_view, 7> kFamilies{
        "opus", "gpt-", "sonnet", "glm", "kimi", "deepseek", "qwen"};
    const auto best_of = [&](Trade trade, std::string_view family) {
        const std::string* best = nullptr;
        for (const auto& m : models) {
            if (m.contains(family) && trade_of(m) == trade &&
                (best == nullptr || better(m, *best))) {
                best = &m;
            }
        }
        return best;
    };
    for (const auto trade : {Trade::work, Trade::small, Trade::other}) {
        for (const auto family : kFamilies) {
            if (const auto* best = best_of(trade, family)) {
                return *best;
            }
        }
        if (const auto* any = best_of(trade, "")) {
            return *any;
        }
    }
    return {};
}

namespace {

std::expected<config::Config, Error> load(const std::filesystem::path& config_file) {
    auto loaded = config::load(config_file);
    if (!loaded) {
        return std::unexpected(
            Error{.exit = Exit::config,
                  .message = loaded.error().message,
                  .fix = std::format("fix or move {}, then run this again", config_file.string())});
    }
    return std::move(*loaded);
}

struct Saved {
    config::Config config;
    // The added providers that had to take another name, by the one they were given.
    std::map<std::string, std::string, std::less<>> renamed;
};

// Saves what this run changed, `before` to `mine`, in the file as it is now: the questions, and a
// sign-in, take minutes, and another lol may have saved meanwhile. Two that save at once take
// turns.
std::expected<Saved, Error> save_changes(const std::filesystem::path& config_file,
                                         const InitIo& io,
                                         const config::Config& before,
                                         const config::Config& mine) {
    // save() says why it cannot be made.
    [[maybe_unused]] const auto failed = config::create_private_dir(config_file.parent_path());
    const auto turn = lock_dir(config_file.parent_path());
    auto now = load(config_file);
    if (!now) {
        return std::unexpected(now.error());
    }
    Saved out{.config = std::move(*now), .renamed = {}};
    auto& providers = out.config.providers;
    const auto has = [](const config::Config& cfg, const std::string& name) {
        return std::ranges::contains(cfg.providers, name, &config::Provider::name);
    };
    std::erase_if(providers,
                  [&](const auto& p) { return has(before, p.name) && !has(mine, p.name); });
    for (const auto& p : mine.providers) {
        if (std::ranges::contains(before.providers, p)) {
            continue; // not this run's to change
        }
        const auto there = std::ranges::find(providers, p.name, &config::Provider::name);
        if (has(before, p.name) && there != providers.end()) {
            *there = p;
            continue;
        }
        auto name = free_name(out.config, p.name);
        if (name != p.name) {
            io.say(std::format(
                "  {}: saved as {}", name_problem(out.config, p.name).value_or(p.name), name));
            out.renamed.emplace(p.name, name);
        }
        auto added = unkeyed(std::move(name), p.url);
        added.key = p.key;
        added.sort = p.sort;
        providers.push_back(std::move(added));
    }
    if (auto saved = config::save(config_file, out.config); !saved) {
        return std::unexpected(setup_error(saved.error().message, saved.error().fix));
    }
    return out;
}

std::string saved_at(const std::filesystem::path& config_file, const InitIo& io) {
    return std::format("  ✓ saved {} (0600) — {}", config_file.string(), io.next);
}

std::expected<void, Error> store_default(const SaveDefault& save_default, std::string_view ref) {
    if (auto stored = save_default(ref); !stored) {
        return std::unexpected(
            Error{.exit = Exit::config,
                  .message = std::format("saving the default model: {}", stored.error()),
                  .fix = "/model in the REPL"});
    }
    return {};
}

} // namespace

std::expected<void, Error> run_init(const std::filesystem::path& config_file,
                                    const InitIo& io,
                                    const ListModels& list_models,
                                    const SaveDefault& save_default,
                                    std::string_view current_default,
                                    std::span<const config::Provider> from_env,
                                    const SignIn& sign_in) {
    auto loaded = load(config_file);
    if (!loaded) {
        return std::unexpected(loaded.error());
    }
    const config::Config before = std::move(*loaded);
    auto cfg = before;
    const auto default_provider = current_default.substr(0, current_default.find('/'));
    const auto serves_default = [&](const config::Provider& p) {
        return p.name == default_provider;
    };
    const bool default_was_here = std::ranges::any_of(cfg.providers, serves_default);
    std::vector<Checked> checked;

    const bool fresh = cfg.providers.empty();
    if (fresh) {
        for (const auto& p : from_env) { // a key that is set in the shell is no question
            // Called by its variable, as the user knows it.
            auto works = check(io, list_models, p, p.key.starts_with('$') ? p.key : p.name);
            if (works) {
                checked.push_back(std::move(*works));
            } else if (!works.error().look.empty()) {
                io.say("  " + works.error().look);
            }
        }
        for (bool wanted = checked.empty();; wanted = true) {
            if (wanted) {
                auto added = add_provider(io, list_models, sign_in, cfg);
                if (!added) {
                    return std::unexpected(added.error());
                }
                cfg.providers.push_back(added->provider);
                checked.push_back(std::move(*added));
            }
            auto more = ask(io, "  add another provider? [y/N] > ");
            if (!more) {
                return std::unexpected(more.error());
            }
            if (*more != "y" && *more != "Y") {
                break;
            }
        }
    } else {
        while (true) {
            io.say(std::format("  providers in {}:", config_file.string()));
            for (const auto& p : cfg.providers) {
                io.say(std::format("    {:<16} {}", p.name, p.url));
            }
            auto action = ask(io, "  [a]dd  [r]eplace <name>  [d]elete <name>  [Enter] done > ");
            if (!action) {
                return std::unexpected(action.error());
            }
            if (action->empty()) {
                break;
            }
            const auto verb = action->substr(0, 1);
            const auto target = trim(std::string_view{*action}.substr(1));
            const auto it = std::ranges::find_if(cfg.providers,
                                                 [&](const auto& p) { return p.name == target; });
            if (verb == "a" && target.empty()) {
                auto added = add_provider(io, list_models, sign_in, cfg);
                if (!added) {
                    return std::unexpected(added.error());
                }
                cfg.providers.push_back(added->provider);
                checked.push_back(std::move(*added));
            } else if ((verb == "d" || verb == "r") && it != cfg.providers.end() && it->from_web) {
                const auto why = config::web_owns(*it);
                io.say(std::format("  {}\n  {}", why.message, why.fix));
            } else if (verb == "d" && it != cfg.providers.end()) {
                forget(checked, it->name);
                cfg.providers.erase(it);
            } else if (verb == "r" && it != cfg.providers.end()) {
                // Same name, new url and key: url defaults to the current one.
                auto url = ask_url(io, it->url);
                if (!url) {
                    return std::unexpected(url.error());
                }
                auto replacement = *it;
                replacement.url = std::move(*url);
                // The key is offered again only where it was sent before: Enter must not hand
                // the old credential to whatever server the new url names.
                const auto keep = same_origin(it->url, replacement.url) ? std::string_view{it->key}
                                                                        : std::string_view{};
                // The url it has is no reason to sign in again: this is where a key of one's own
                // is typed.
                auto ok = get_key(io,
                                  list_models,
                                  sign_in,
                                  replacement,
                                  KeyDefault{.keep = keep, .hint = {}},
                                  replacement.url == it->url ? KeyFrom::typing : KeyFrom::router);
                if (!ok) {
                    return std::unexpected(ok.error());
                }
                *it = ok->provider;
                forget(checked, it->name);
                checked.push_back(std::move(*ok));
            } else {
                io.say("  ? a, r <name>, d <name>, or Enter");
            }
        }
    }

    std::string default_ref;
    if (!checked.empty()) {
        auto picked = ask_default(io, checked);
        if (!picked) {
            return std::unexpected(picked.error());
        }
        default_ref = std::move(*picked);
    }

    const bool all_in_env = fresh && cfg.providers.empty(); // no config to write
    if (!all_in_env) {
        auto saved = save_changes(config_file, io, before, cfg);
        if (!saved) {
            return std::unexpected(saved.error());
        }
        cfg = std::move(saved->config);
        const auto slash = std::min(default_ref.find('/'), default_ref.size());
        if (const auto other = saved->renamed.find(std::string_view{default_ref}.substr(0, slash));
            other != saved->renamed.end()) {
            default_ref.replace(0, slash, other->second);
        }
    }
    const bool default_gone =
        default_was_here && std::ranges::none_of(cfg.providers, serves_default);
    if (!default_ref.empty() || default_gone) {
        if (auto stored = store_default(save_default, default_ref); !stored) {
            return stored;
        }
    }
    if (all_in_env) {
        io.say(std::format("  ✓ ready — {}", io.next));
    } else if (cfg.providers.empty()) {
        io.say(std::format("  ✓ saved {} (0600) — no providers left: lol needs one, or a key in "
                           "the env (ANTHROPIC_API_KEY, OPENROUTER_API_KEY, …)",
                           config_file.string()));
    } else {
        io.say(saved_at(config_file, io));
    }
    return {};
}

std::expected<void, Error> init_url(const std::filesystem::path& config_file,
                                    std::string_view typed,
                                    const InitIo& io,
                                    const ListModels& list_models,
                                    const SaveDefault& save_default,
                                    const SignIn& sign_in,
                                    const std::optional<Connect>& connect) {
    const auto url = full_url(typed);
    if (!url) {
        return std::unexpected(setup_error(
            url.error(), "lol connect https://… (your router's or provider's address)"));
    }
    const auto before = load(config_file);
    if (!before) {
        return std::unexpected(before.error());
    }
    const auto target =
        connect ? target_in(io, *before, *url, connect->profile) : target_of(io, *before, *url);
    if (!target) {
        return std::unexpected(target.error());
    }
    if (target->provider.from_web) { // before a sign-in makes a key that nobody uses
        auto why = config::web_owns(target->provider);
        return std::unexpected(setup_error(std::move(why.message), std::move(why.fix)));
    }
    auto got = get_key(io,
                       list_models,
                       sign_in,
                       target->provider,
                       KeyDefault{.keep = target->provider.key, .hint = target->key_hint},
                       KeyFrom::router,
                       AfterNoKey::end);
    if (!got) {
        return std::unexpected(got.error());
    }
    auto mine = *before;
    if (target->known) {
        *std::ranges::find(mine.providers, got->provider.name, &config::Provider::name) =
            got->provider;
    } else {
        mine.providers.push_back(got->provider);
    }
    // Before the last question: whatever becomes of that, the key is not lost.
    const auto saved = save_changes(config_file, io, *before, mine);
    if (!saved) {
        return std::unexpected(saved.error());
    }
    if (const auto other = saved->renamed.find(got->provider.name); other != saved->renamed.end()) {
        got->provider.name = other->second;
    }
    std::string default_ref;
    if (connect) {
        const auto& p = got->provider;
        const std::string_view now = connect->current_default;
        const bool usable = now.starts_with("env.") ||
                            std::ranges::any_of(saved->config.providers, [&](const auto& other) {
                                return now.starts_with(other.name + "/");
                            });
        io.say(saved_at(config_file, io));
        if (!usable && !got->models.empty()) {
            default_ref = std::format("{}/{}", p.name, suggest_default(got->models));
            io.say("  main model: " + ui::show::one_line(default_ref) + " (change it: /model)");
        } else if (!target->known) {
            const auto& place = p.profile.empty() ? p.name : p.profile;
            const auto in_use =
                std::ranges::find_if(saved->config.providers, [&](const auto& other) {
                    return now.starts_with(other.name + "/");
                });
            // `lol use` goes from one profile to another: in one there is `/model`.
            const bool beside =
                in_use != saved->config.providers.end() && in_use->profile == p.profile;
            io.say(std::format(
                "  start on it: {} · or mix it in: \"workers gpt from {}\"",
                beside ? "/model"
                       : std::format("lol use {}", p.profile.empty() ? "default" : p.profile),
                place));
        }
        return default_ref.empty() ? std::expected<void, Error>{}
                                   : store_default(save_default, default_ref);
    }
    if (!target->known) {
        const std::vector<Checked> checked{std::move(*got)};
        if (auto picked = ask_default(io, checked)) {
            default_ref = std::move(*picked);
        } else if (io.unattended) { // on a terminal a Ctrl-D leaves the default as it was
            default_ref = std::format(
                "{}/{}", checked.front().provider.name, suggest_default(checked.front().models));
        }
    }
    io.say(saved_at(config_file, io));
    return default_ref.empty() ? std::expected<void, Error>{}
                               : store_default(save_default, default_ref);
}

namespace {

// The terminal as it was before EchoOff, for its signal handler: a signal kills the process
// before any destructor runs. Written before the handlers are installed, read only by them; a
// handler can reach nothing but a global.
termios g_echo_saved{}; // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

// Ctrl-C (or a kill) at the hidden prompt: the echo comes back, then the signal does what it
// would have done. Only async-signal-safe calls.
void restore_echo_and_die(int sig) {
    // Nothing to do on failure: the process is on its way out.
    static_cast<void>(::tcsetattr(STDIN_FILENO, TCSANOW, &g_echo_saved));
    static_cast<void>(::signal(sig, SIG_DFL));
    static_cast<void>(::raise(sig));
}

// Echo off on the terminal while alive; restored on every exit path, a fatal signal included.
class EchoOff {
public:
    EchoOff() {
        if (::isatty(STDIN_FILENO) == 0 || ::tcgetattr(STDIN_FILENO, &g_echo_saved) != 0) {
            return;
        }
        struct sigaction on_signal{};
        on_signal.sa_handler = restore_echo_and_die;
        sigemptyset(&on_signal.sa_mask);
        for (auto& [sig, before] : before_) {
            ::sigaction(sig, &on_signal, &before);
        }
        termios quiet = g_echo_saved;
        quiet.c_lflag &= ~static_cast<tcflag_t>(ECHO);
        active_ = ::tcsetattr(STDIN_FILENO, TCSAFLUSH, &quiet) == 0;
        if (!active_) {
            restore_handlers();
        }
    }

    ~EchoOff() {
        if (active_) {
            ::tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_echo_saved);
            restore_handlers();
        }
    }

    EchoOff(const EchoOff&) = delete;
    EchoOff& operator=(const EchoOff&) = delete;
    EchoOff(EchoOff&&) = delete;
    EchoOff& operator=(EchoOff&&) = delete;

private:
    void restore_handlers() {
        for (const auto& [sig, before] : before_) {
            ::sigaction(sig, &before, nullptr);
        }
    }

    // Each signal with the action it had before.
    std::array<std::pair<int, struct sigaction>, 4> before_{
        {{SIGINT, {}}, {SIGTERM, {}}, {SIGHUP, {}}, {SIGQUIT, {}}}};
    bool active_ = false;
};

std::optional<std::string> read_line(std::string_view prompt) {
    std::fwrite(prompt.data(), 1, prompt.size(), stderr);
    std::fflush(stderr);
    std::string line;
    for (int c = std::fgetc(stdin); c != '\n'; c = std::fgetc(stdin)) {
        if (c == EOF) {
            if (line.empty()) {
                return std::nullopt;
            }
            break;
        }
        line += static_cast<char>(c);
    }
    // lol does not ask for these here, but a program before it may have left them on.
    for (const auto mark : {ui::kPasteStart, ui::kPasteEnd}) {
        for (auto at = line.find(mark); at != std::string::npos; at = line.find(mark, at)) {
            line.erase(at, mark.size());
        }
    }
    return line;
}

} // namespace

InitIo terminal_io() {
    return InitIo{
        .ask =
            [](std::string_view prompt) {
                auto line = read_line(prompt);
                if (!line) {
                    std::fputc('\n', stderr); // what is said next is not on the prompt's line
                }
                return line;
            },
        .ask_secret =
            [](std::string_view prompt) {
                std::optional<std::string> line;
                {
                    const EchoOff quiet;
                    line = read_line(prompt);
                }
                std::fputc('\n', stderr); // the newline the user typed was not echoed
                return line;
            },
        .say =
            [](std::string_view line) {
                std::fwrite(line.data(), 1, line.size(), stderr);
                std::fputc('\n', stderr);
            },
    };
}

} // namespace lol::app
