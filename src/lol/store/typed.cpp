#include "lol/store/typed.hpp"

#include "lol/simd/utf8.hpp"
#include "lol/store/sql.hpp"

#include <algorithm>
#include <unordered_set>
#include <utility>

namespace lol::store::typed {

using detail::guard;

Result<std::int64_t>
add(Db& db, std::int64_t session_id, std::string_view repo, std::string_view line_json) {
    return guard([&] {
        auto q = db.stmt("INSERT INTO typed (session_id, repo, line_json) VALUES (?, ?, ?)");
        q->bind(1, session_id);
        q->bind(2, std::string(repo));
        q->bind(3, simd::valid_utf8(std::string(line_json)));
        q->exec();
        return db.raw().getLastInsertRowid();
    });
}

Result<std::vector<std::string>>
lines(Db& db, std::string_view repo, std::span<const std::int64_t> except) {
    return guard([&] {
        // An index ends in the row's id, so this one is walked from its newest line back, and only
        // as far as it is read.
        auto q = db.stmt("SELECT id, line_json FROM typed WHERE repo = ? ORDER BY id DESC");
        q->bind(1, std::string(repo));
        std::vector<std::string> out;
        out.reserve(kLines); // the views in `seen` hold
        std::unordered_set<std::string_view> seen;
        std::size_t bytes = 0;
        std::size_t read = 0;
        while (out.size() < kLines && read < kRead && q->executeStep()) {
            if (std::ranges::contains(except, q->getColumn(0).getInt64())) {
                continue;
            }
            auto line = q->getColumn(1).getString();
            read += std::max(line.size(), kRow);
            if (bytes + line.size() <= kBytes && !seen.contains(line)) {
                bytes += line.size();
                seen.insert(out.emplace_back(std::move(line)));
            }
        }
        return out;
    });
}

Result<std::vector<std::string>> of_session(Db& db, std::int64_t session_id, std::size_t bytes) {
    return guard([&] {
        auto q = db.stmt("SELECT line_json FROM typed WHERE session_id = ? ORDER BY id");
        q->bind(1, session_id);
        std::vector<std::string> out;
        for (std::size_t read = 0; q->executeStep();) {
            auto line = q->getColumn(0).getString();
            read += line.size();
            if (read > bytes) {
                break;
            }
            out.push_back(std::move(line));
        }
        return out;
    });
}

} // namespace lol::store::typed
