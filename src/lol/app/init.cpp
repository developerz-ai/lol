#include "lol/app/init.hpp"

#include "lol/ui/pastes.hpp"

#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <format>
#include <map>

namespace lol::app {

namespace {

constexpr std::array<Preset, 7> kPresets{{
    {.name = "openrouter",
     .label = "openrouter",
     .url = "https://openrouter.ai/api/v1",
     .key_hint = "OPENROUTER_API_KEY"},
    {.name = "zai",
     .label = "z.ai",
     .url = "https://api.z.ai/api/coding/paas/v4",
     .key_hint = "ZAI_API_KEY"},
    {.name = "anthropic",
     .label = "anthropic",
     .url = "https://api.anthropic.com",
     .key_hint = "ANTHROPIC_API_KEY"},
    {.name = "openai",
     .label = "openai",
     .url = "https://api.openai.com/v1",
     .key_hint = "OPENAI_API_KEY"},
    {.name = "deepseek",
     .label = "deepseek",
     .url = "https://api.deepseek.com",
     .key_hint = "DEEPSEEK_API_KEY"},
    {.name = "ollama",
     .label = "ollama (local)",
     .url = "http://localhost:11434/v1",
     .key_hint = {}},
    {.name = {}, .label = "other (any URL)", .url = {}, .key_hint = {}},
}};

// Ollama ignores the key, but the config format requires one.
constexpr std::string_view kNoKey = "ollama";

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

std::expected<std::string, Error> ask(const InitIo& io, std::string_view prompt) {
    auto line = io.ask(prompt);
    if (!line) {
        return std::unexpected(cancelled());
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

std::string listing(const std::vector<std::string>& models) {
    std::string out;
    for (std::size_t i = 0; i < models.size() && i < 3; ++i) {
        out += (i ? ", " : "") + models[i];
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

// Asks for the key until the live check passes. `url` and `name` are fixed by then.
std::expected<Checked, Error> ask_key(const InitIo& io,
                                      const ListModels& list_models,
                                      config::Provider provider,
                                      std::string_view hint) {
    while (true) {
        const auto prompt =
            hint.empty() ? std::string{"key       > "} : std::format("key [${}] > ", hint);
        auto key = io.ask_secret(prompt);
        if (!key) {
            return std::unexpected(cancelled());
        }
        provider.key = trim(*key);
        if (provider.key.empty()) {
            if (!hint.empty()) {
                provider.key = std::format("${}", hint);
            } else if (provider.url.starts_with("http://localhost") ||
                       provider.url.starts_with("http://127.0.0.1")) {
                provider.key = kNoKey;
            } else {
                io.say("  a key is needed (or $ENV_VAR, or !command)");
                continue;
            }
        }
        auto models = list_models(provider);
        if (!models) {
            io.say(std::format("  ✗ {}: {} — try again", provider.name, models.error()));
            continue;
        }
        if (models->empty()) {
            io.say(std::format("  ✗ {}: the provider lists no models — try again", provider.name));
            continue;
        }
        io.say(
            std::format("  ✓ {}: {} models ({})", provider.name, models->size(), listing(*models)));
        return Checked{.provider = std::move(provider), .models = std::move(*models)};
    }
}

bool name_taken(const config::Config& cfg, std::string_view name) {
    return std::ranges::any_of(cfg.providers, [&](const auto& p) { return p.name == name; });
}

std::expected<Checked, Error>
add_provider(const InitIo& io, const ListModels& list_models, const config::Config& cfg) {
    std::string menu = "  provider ";
    for (std::size_t i = 0; i < kPresets.size(); ++i) {
        menu += std::format(" {} {}", i + 1, kPresets[i].label);
    }
    io.say(menu);
    const Preset* preset = nullptr;
    while (preset == nullptr) {
        auto choice = ask(io, "  > ");
        if (!choice) {
            return std::unexpected(choice.error());
        }
        if (choice->size() == 1 && (*choice)[0] >= '1' &&
            static_cast<std::size_t>((*choice)[0] - '0') <= kPresets.size()) {
            preset = &kPresets[static_cast<std::size_t>((*choice)[0] - '1')];
        } else {
            io.say(std::format("  pick 1-{}", kPresets.size()));
        }
    }

    std::string name;
    while (name.empty()) {
        auto typed = ask(io,
                         preset->name.empty() ? std::string{"  name      > "}
                                              : std::format("  name [{}] > ", preset->name));
        if (!typed) {
            return std::unexpected(typed.error());
        }
        name = typed->empty() ? std::string{preset->name} : *typed;
        if (name.empty()) {
            continue;
        }
        if (!valid_name(name)) {
            io.say("  use letters, digits, '_' or '-' (profile.name for a profile)");
            name.clear();
        } else if (name_taken(cfg, name) || name.starts_with("env.") || name == "env") {
            io.say(std::format("  {} is taken: pick another name, or replace it", name));
            name.clear();
        }
    }

    std::string url{preset->url};
    while (url.empty()) {
        auto typed = ask(io, "  url       > ");
        if (!typed) {
            return std::unexpected(typed.error());
        }
        if (typed->starts_with("https://") || typed->starts_with("http://")) {
            url = *typed;
        } else {
            io.say("  an http(s):// URL of an OpenAI- or Anthropic-compatible endpoint");
        }
    }
    const auto dot = name.find('.');
    return ask_key(
        io,
        list_models,
        config::Provider{.name = name,
                         .profile = dot == std::string::npos ? std::string{} : name.substr(0, dot),
                         .url = url,
                         .key = {}},
        preset->key_hint);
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

// Drops what was checked for `name` this run: a deleted provider must not be offered as the
// default, and a replaced one is checked again.
void forget(std::vector<Checked>& checked, std::string_view name) {
    std::erase_if(checked, [&](const Checked& c) { return c.provider.name == name; });
}

} // namespace

std::span<const Preset> presets() {
    return kPresets;
}

std::string suggest_default(std::span<const std::string> models) {
    // Families in order of coding strength as of the spec; the newest id within a family wins
    // (ids sort by version within a family).
    for (const auto* family : {"opus", "gpt-5", "sonnet", "glm", "kimi", "deepseek", "qwen"}) {
        std::string best;
        for (const auto& m : models) {
            if (m.find(family) != std::string::npos && m > best) {
                best = m;
            }
        }
        if (!best.empty()) {
            return best;
        }
    }
    return models.empty() ? std::string{} : models.front();
}

std::expected<void, Error> run_init(const std::filesystem::path& config_file,
                                    const InitIo& io,
                                    const ListModels& list_models,
                                    const SaveDefault& save_default,
                                    std::string_view current_default) {
    auto loaded = config::load(config_file);
    if (!loaded) {
        return std::unexpected(
            Error{.exit = Exit::config,
                  .message = loaded.error().message,
                  .fix = std::format("fix or move {}, then: lol init", config_file.string())});
    }
    config::Config cfg = std::move(*loaded);
    const auto default_provider = current_default.substr(0, current_default.find('/'));
    const auto serves_default = [&](const config::Provider& p) {
        return p.name == default_provider;
    };
    const bool default_was_here = std::ranges::any_of(cfg.providers, serves_default);
    std::vector<Checked> checked;

    if (cfg.providers.empty()) {
        while (true) {
            auto added = add_provider(io, list_models, cfg);
            if (!added) {
                return std::unexpected(added.error());
            }
            cfg.providers.push_back(added->provider);
            checked.push_back(std::move(*added));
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
                auto added = add_provider(io, list_models, cfg);
                if (!added) {
                    return std::unexpected(added.error());
                }
                cfg.providers.push_back(added->provider);
                checked.push_back(std::move(*added));
            } else if (verb == "d" && it != cfg.providers.end()) {
                forget(checked, it->name);
                cfg.providers.erase(it);
            } else if (verb == "r" && it != cfg.providers.end()) {
                // Same name, new url and key: url defaults to the current one.
                auto url = ask(io, std::format("  url [{}] > ", it->url));
                if (!url) {
                    return std::unexpected(url.error());
                }
                auto replacement = *it;
                if (!url->empty()) {
                    replacement.url = *url;
                }
                auto ok = ask_key(io, list_models, replacement, {});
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
        const auto suggestion = suggest_default(checked.front().models);
        while (default_ref.empty()) {
            auto typed = ask(io, std::format("  default model [{}] > ", suggestion));
            if (!typed) {
                return std::unexpected(typed.error());
            }
            auto ref = resolve_default(typed->empty() ? suggestion : *typed, checked);
            if (ref) {
                default_ref = std::move(*ref);
            } else {
                io.say(std::format("  {} is not served by the providers checked now", *typed));
            }
        }
    }

    if (auto saved = config::save(config_file, cfg); !saved) {
        return std::unexpected(
            Error{.exit = Exit::config, .message = saved.error().message, .fix = {}});
    }
    const bool default_gone =
        default_was_here && std::ranges::none_of(cfg.providers, serves_default);
    if (!default_ref.empty() || default_gone) {
        if (auto stored = save_default(default_ref); !stored) {
            return std::unexpected(
                Error{.exit = Exit::config,
                      .message = std::format("saving the default model: {}", stored.error()),
                      .fix = "/model in the REPL"});
        }
    }
    if (cfg.providers.empty()) {
        io.say(std::format("  ✓ saved {} (0600) — no providers left: lol needs one, or a key in "
                           "the env (ANTHROPIC_API_KEY, OPENROUTER_API_KEY, …)",
                           config_file.string()));
    } else {
        io.say(std::format("  ✓ saved {} (0600) — run `lol` in any repo", config_file.string()));
    }
    return {};
}

namespace {

// Echo off on the terminal while alive; restored on every exit path.
class EchoOff {
public:
    EchoOff() {
        if (::isatty(STDIN_FILENO) != 0 && ::tcgetattr(STDIN_FILENO, &saved_) == 0) {
            termios quiet = saved_;
            quiet.c_lflag &= ~static_cast<tcflag_t>(ECHO);
            active_ = ::tcsetattr(STDIN_FILENO, TCSAFLUSH, &quiet) == 0;
        }
    }

    ~EchoOff() {
        if (active_) {
            ::tcsetattr(STDIN_FILENO, TCSAFLUSH, &saved_);
        }
    }

    EchoOff(const EchoOff&) = delete;
    EchoOff& operator=(const EchoOff&) = delete;
    EchoOff(EchoOff&&) = delete;
    EchoOff& operator=(EchoOff&&) = delete;

private:
    termios saved_{};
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
        .ask = read_line,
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
