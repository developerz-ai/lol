#pragma once

#include "lol/app/error.hpp"
#include "lol/app/init.hpp"
#include "lol/config/config.hpp"
#include "lol/store/db.hpp"

#include <expected>
#include <span>
#include <string>
#include <string_view>

// `lol use` (decision 024): the profile whose model new sessions start on, in every repo. It is the
// one of `default_model` in lol.db, which `/model` sets too. Both answer with what to print, and
// neither prints a key or a url. `providers` holds at least one.
namespace lol::app {

// Goes on with the last model of `wanted` (a profile, or the start of its name): the one `lol use`
// last left it on. Without one, `list_models` is asked and the strongest coding model taken.
[[nodiscard]] std::expected<std::string, Error>
use_profile(std::string_view wanted,
            std::span<const config::Provider> providers,
            store::Db& db,
            const ListModels& list_models);

// The profiles with their models. Asks no provider.
[[nodiscard]] std::expected<std::string, Error>
show_profiles(std::span<const config::Provider> providers, store::Db& db);

} // namespace lol::app
