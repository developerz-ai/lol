#include "lol/app/profiles.hpp"

#include "lol/app/model_hub.hpp"
#include "lol/store/kv.hpp"
#include "lol/tools/near.hpp"

#include <algorithm>
#include <format>
#include <optional>
#include <utility>
#include <vector>

namespace lol::app {

namespace {

constexpr std::string_view kDefaultModel = "default_model";

struct Profile {
    std::string name;
    std::string model{}; // the default, or the last one here; empty: none yet
    bool in_use = false;
};

// As `/model` and refs call the unnamed one.
std::string name_of(const config::Provider& p) {
    return p.profile.empty() ? "default" : p.profile;
}

std::string last_model(std::string_view profile) {
    return std::format("last_model:{}", profile);
}

Error store_error(store::Error e) {
    return setup_error(std::move(e.message), std::move(e.fix));
}

// In the config's order.
std::expected<std::vector<Profile>, Error>
read_profiles(std::span<const config::Provider> providers, store::Db& db) {
    // The profile that serves `ref`; empty: its provider is gone.
    const auto serving = [&](const std::string& ref) {
        const auto split = split_ref(ref);
        const auto p = split
                           ? std::ranges::find(providers, split->provider, &config::Provider::name)
                           : providers.end();
        return p == providers.end() ? std::string{} : name_of(*p);
    };
    const auto chosen = store::kv::get(db, kDefaultModel);
    if (!chosen) {
        return std::unexpected(store_error(chosen.error()));
    }
    const auto model = chosen->value_or("");
    // Before the first pick a session starts on the first provider.
    const auto in_use = model.empty() ? name_of(providers.front()) : serving(model);

    std::vector<Profile> out;
    for (const auto& p : providers) {
        auto name = name_of(p);
        if (std::ranges::contains(out, name, &Profile::name)) {
            continue;
        }
        if (name == in_use) {
            out.push_back({.name = std::move(name), .model = model, .in_use = true});
            continue;
        }
        const auto last = store::kv::get(db, last_model(name));
        if (!last) {
            return std::unexpected(store_error(last.error()));
        }
        auto ref = last->value_or("");
        if (serving(ref) != name) {
            ref.clear();
        }
        out.push_back({.name = std::move(name), .model = std::move(ref)});
    }
    return out;
}

std::string joined(std::span<const std::string> names) {
    std::string out;
    for (const auto& name : names) {
        out += (out.empty() ? "" : ", ") + name;
    }
    return out;
}

std::expected<Profile, Error> find(std::string_view wanted, std::span<const Profile> profiles) {
    std::vector<std::string> names;
    std::vector<std::string> starting;
    for (const auto& p : profiles) {
        if (p.name == wanted) {
            return p;
        }
        names.push_back(p.name);
        if (p.name.starts_with(wanted)) {
            starting.push_back(p.name);
        }
    }
    if (starting.size() == 1) {
        return *std::ranges::find(profiles, starting.front(), &Profile::name);
    }
    if (!starting.empty()) {
        return std::unexpected(setup_error(
            std::format("more than one profile starts with {}: {}", wanted, joined(starting)),
            "type more of its name"));
    }
    const auto near = tools::nearest(wanted, names, 1);
    return std::unexpected(
        setup_error(std::format("no profile {}: there are {}", wanted, joined(names)),
                    near.empty() ? "lol use" : "lol use " + near.front()));
}

// As a first run picks it: from the first provider that lists any.
std::expected<std::string, Error> strongest(const std::string& profile,
                                            std::span<const config::Provider> providers,
                                            const ListModels& list_models) {
    std::optional<Error> failed;
    std::string without; // answered, with no model
    for (const auto& p : providers) {
        if (name_of(p) != profile) {
            continue;
        }
        const auto ids = list_models(p);
        if (ids && !ids->empty()) {
            return p.name + "/" + suggest_default(*ids);
        }
        if (ids) {
            without = p.name;
        } else if (!failed) {
            failed = setup_error(std::format("{}: {}", p.name, ids.error().why), ids.error().fix());
        }
    }
    if (failed) {
        return std::unexpected(std::move(*failed));
    }
    return std::unexpected(setup_error(std::format("{} lists no model", without),
                                       std::format("name one: /model {}/<model>", without)));
}

store::Result<void> save(store::Db& db, std::span<const Profile> profiles, std::string_view model) {
    auto txn = store::Txn::begin(db);
    if (!txn) {
        return std::unexpected(txn.error());
    }
    const auto left = std::ranges::find(profiles, true, &Profile::in_use);
    if (left != profiles.end() && !left->model.empty()) {
        if (auto ok = store::kv::set(db, last_model(left->name), left->model); !ok) {
            return ok;
        }
    }
    // "from now on just X" was said of the model left, as when `/model` picks another.
    if (auto ok = store::kv::erase(db, "all_on_main"); !ok) {
        return ok;
    }
    if (auto ok = store::kv::set(db, kDefaultModel, model); !ok) {
        return ok;
    }
    return txn->commit();
}

} // namespace

std::expected<std::string, Error> use_profile(std::string_view wanted,
                                              std::span<const config::Provider> providers,
                                              store::Db& db,
                                              const ListModels& list_models) {
    const auto profiles = read_profiles(providers, db);
    if (!profiles) {
        return std::unexpected(profiles.error());
    }
    auto profile = find(wanted, *profiles);
    if (!profile) {
        return std::unexpected(std::move(profile.error()));
    }
    const bool kept = profile->in_use && !profile->model.empty();
    if (profile->model.empty()) {
        auto model = strongest(profile->name, providers, list_models);
        if (!model) {
            return model;
        }
        profile->model = std::move(*model);
    }
    if (!kept) {
        if (auto ok = save(db, *profiles, profile->model); !ok) {
            return std::unexpected(store_error(ok.error()));
        }
    }
    return std::format("using {}: {}", profile->name, profile->model);
}

std::expected<std::string, Error> show_profiles(std::span<const config::Provider> providers,
                                                store::Db& db) {
    const auto profiles = read_profiles(providers, db);
    if (!profiles) {
        return std::unexpected(profiles.error());
    }
    const auto model = [](const Profile& p) {
        return p.model.empty() ? std::string{"its strongest coding model"} : p.model;
    };
    if (profiles->size() == 1) {
        return std::format(
            "{} is the only profile: {}", profiles->front().name, model(profiles->front()));
    }
    std::size_t width = 0;
    for (const auto& p : *profiles) {
        width = std::max(width, p.name.size());
    }
    std::string out;
    for (const auto& p : *profiles) {
        out += std::format("{}{} {:<{}}  {}",
                           out.empty() ? "" : "\n",
                           p.in_use ? '*' : ' ',
                           p.name,
                           width,
                           model(p));
    }
    return out;
}

} // namespace lol::app
