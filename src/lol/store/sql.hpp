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

// The time a session is used at, `now` a parameter (ms): the clock's, but never before another
// session of its scope. Once a clock went back (two systems that read it differently, a VM that
// slept) the one used last would else stand behind those used in a time that has not come yet, and
// `lol -c`, the list and retention go by that order. The index by name: with the statistics an
// older lol took (store/maintenance.cpp drops them), SQLite would read every session at each
// message saved. A macro, so the SQL stays a literal.
// NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
#define LOL_USED_AT(now)                                                                           \
    "COALESCE((SELECT MAX(o.updated_at) + 1 FROM sessions o INDEXED BY sessions_by_scope"          \
    " WHERE o.scope = sessions.scope AND o.parent_id IS NULL AND o.id != sessions.id"              \
    " AND o.updated_at > " now "), " now ")"

namespace lol::store::detail {

[[nodiscard]] Error from_sqlite(const SQLite::Exception& e);

// Why the system refused a file beside lol.db: an errno (0: it did not), and whether that was for
// its lock.
struct Refused {
    int error = 0;
    bool locks = false;
};

// What that means for who starts lol, and what to do.
[[nodiscard]] Error cannot_open(const std::filesystem::path& path, Refused refused);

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
