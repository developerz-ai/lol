#pragma once

// Store-internal: included by src/lol/store/*.cpp only. SQLiteCpp reports failure by throwing;
// guard() is the one boundary where those exceptions become an Error.

#include "lol/store/error.hpp"

#include <SQLiteCpp/Database.h>
#include <SQLiteCpp/Exception.h>
#include <SQLiteCpp/Statement.h>

#include <exception>
#include <filesystem>
#include <type_traits>

namespace lol::store::detail {

[[nodiscard]] Error from_sqlite(const SQLite::Exception& e);

// Creates `dir` (and missing parents); a dir it creates is owner-only (0700), since lol.db and
// the snapshot stores hold transcripts and file contents.
[[nodiscard]] Result<void> create_private_dir(const std::filesystem::path& dir);

template <typename T>
struct IsResult : std::false_type {};

template <typename T>
struct IsResult<Result<T>> : std::true_type {};

// Runs `body`, turning a thrown SQLite or filesystem exception into an Error. `body` may return
// Result<T> (passed through) or a plain T (wrapped).
template <typename F>
[[nodiscard]] auto guard(F&& body) {
    using R = std::invoke_result_t<F>;
    using Out = std::conditional_t<IsResult<R>::value, R, Result<R>>;
    try {
        if constexpr (std::is_void_v<R>) {
            std::forward<F>(body)();
            return Out{};
        } else {
            return Out{std::forward<F>(body)()};
        }
    } catch (const SQLite::Exception& e) {
        return Out{std::unexpected(from_sqlite(e))};
    } catch (const std::exception& e) {
        return Out{std::unexpected(Error{.code = Code::io, .message = e.what(), .fix = {}})};
    }
}

} // namespace lol::store::detail
