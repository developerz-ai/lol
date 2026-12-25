#include "lol/store/typed.hpp"

#include "lol/simd/utf8.hpp"
#include "lol/store/sql.hpp"

#include <limits>
#include <unordered_set>

namespace lol::store::typed {

using detail::guard;

std::string_view repo_of(std::string_view scope) noexcept {
    return scope.substr(0, scope.find("/.claude/worktrees/"));
}

Result<std::int64_t>
add(Db& db, std::int64_t session_id, std::string_view scope, std::string_view line_json) {
    return guard([&] {
        auto q = db.stmt("INSERT INTO typed (session_id, repo, line_json) VALUES (?, ?, ?)");
        q->bind(1, session_id);
        q->bind(2, std::string(repo_of(scope)));
        q->bind(3, simd::valid_utf8(std::string(line_json)));
        q->exec();
        return db.raw().getLastInsertRowid();
    });
}

Result<std::vector<std::string>>
lines(Db& db, std::string_view scope, std::optional<std::int64_t> before) {
    return guard([&] {
        // An index ends in the row's id, so this one is walked from its newest line back, and only
        // as far as it is read.
        auto q = db.stmt("SELECT line_json FROM typed WHERE repo = ? AND id < ? ORDER BY id DESC");
        q->bind(1, std::string(repo_of(scope)));
        q->bind(2, before.value_or(std::numeric_limits<std::int64_t>::max()));
        std::vector<std::string> out;
        out.reserve(kLines); // the views in `seen` hold
        std::unordered_set<std::string_view> seen;
        std::size_t bytes = 0;
        while (out.size() < kLines && bytes < kBytes && q->executeStep()) {
            out.push_back(q->getColumn(0).getString());
            bytes += out.back().size();
            if (!seen.insert(out.back()).second) {
                out.pop_back();
            }
        }
        return out;
    });
}

} // namespace lol::store::typed
