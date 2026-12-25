#include "lol/store/usage.hpp"

#include "lol/store/sql.hpp"

#include <format>

namespace lol::store::usage {

using detail::guard;

namespace {

void bind_cost(SQLite::Statement& q, int index, std::optional<double> cost) {
    if (cost) {
        q.bind(index, *cost);
    } else {
        q.bind(index);
    }
}

std::vector<UsageTotal> read_totals(SQLite::Statement& q) {
    std::vector<UsageTotal> out;
    while (q.executeStep()) {
        const auto cost = q.getColumn(6);
        out.push_back(
            UsageTotal{.profile = q.getColumn(0).getString(),
                       .provider = q.getColumn(1).getString(),
                       .model = q.getColumn(2).getString(),
                       .tokens = Tokens{.in = q.getColumn(3).getInt64(),
                                        .out = q.getColumn(4).getInt64(),
                                        .cached = q.getColumn(5).getInt64()},
                       .cost_usd = cost.isNull() ? std::nullopt : std::optional(cost.getDouble())});
    }
    return out;
}

// A subagent's use counts in every session above it.
void add_to_ancestors(Db& db, const UsageRow& row, TimePoint now) {
    auto ancestors = db.stmt(
        "UPDATE sessions SET tokens_subs = tokens_subs + ?1 + ?2 + ?3,"
        " updated_at = " LOL_USED_AT(
            "?4") ","
                  " cost_usd = CASE WHEN ?5 IS NULL THEN cost_usd ELSE COALESCE(cost_usd, 0) + "
                  "?5 END"
                  " WHERE id IN ("
                  "  WITH RECURSIVE up(id) AS ("
                  "    SELECT parent_id FROM sessions WHERE id = ?6"
                  "    UNION SELECT s.parent_id FROM sessions s JOIN up ON s.id = up.id)"
                  "  SELECT id FROM up WHERE id IS NOT NULL)");
    ancestors->bind(1, row.tokens.in);
    ancestors->bind(2, row.tokens.out);
    ancestors->bind(3, row.tokens.cached);
    ancestors->bind(4, to_ms(now));
    bind_cost(*ancestors, 5, row.cost_usd);
    ancestors->bind(6, row.session_id);
    ancestors->exec();
}

} // namespace

Result<void> record(Db& db, const UsageRow& row, TimePoint now) {
    auto txn = Txn::begin(db);
    if (!txn) {
        return std::unexpected(txn.error());
    }
    auto written = guard([&]() -> Result<void> {
        // cost_usd: adding an unknown cost keeps the known total; a known one starts it. A
        // worker without a row of its own counts in the subagents' share (?7).
        auto own = db.stmt(
            "UPDATE sessions SET"
            " tokens_in = tokens_in + CASE WHEN ?7 THEN 0 ELSE ?1 END,"
            " tokens_out = tokens_out + CASE WHEN ?7 THEN 0 ELSE ?2 END,"
            " tokens_cached = tokens_cached + CASE WHEN ?7 THEN 0 ELSE ?3 END,"
            " tokens_subs = tokens_subs + CASE WHEN ?7 THEN ?1 + ?2 + ?3 ELSE 0 END,"
            " updated_at = " LOL_USED_AT("?4") ","
                                               " cost_usd = CASE WHEN ?5 IS NULL THEN cost_usd"
                                               "            ELSE COALESCE(cost_usd, 0) + ?5 END"
                                               " WHERE id = ?6 RETURNING parent_id");
        own->bind(1, row.tokens.in);
        own->bind(2, row.tokens.out);
        own->bind(3, row.tokens.cached);
        own->bind(4, to_ms(now));
        bind_cost(*own, 5, row.cost_usd);
        own->bind(6, row.session_id);
        own->bind(7, row.subagent ? 1 : 0);
        if (!own->executeStep()) {
            return fail(Code::not_found, std::format("session {} does not exist", row.session_id));
        }
        const bool child = !own->getColumn(0).isNull();
        own->reset();
        if (child) {
            add_to_ancestors(db, row, now);
        }

        auto insert = db.stmt("INSERT INTO usage (session_id, profile, provider, model, "
                              "tokens_in, tokens_out, tokens_cached, cost_usd, at) "
                              "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)");
        insert->bind(1, row.session_id);
        insert->bind(2, row.profile);
        insert->bind(3, row.provider);
        insert->bind(4, row.model);
        insert->bind(5, row.tokens.in);
        insert->bind(6, row.tokens.out);
        insert->bind(7, row.tokens.cached);
        bind_cost(*insert, 8, row.cost_usd);
        insert->bind(9, to_ms(now));
        insert->exec();
        return {};
    });
    if (!written) {
        return written;
    }
    return txn->commit();
}

Result<std::vector<UsageTotal>> totals(Db& db, TimePoint since) {
    return guard([&] {
        auto q = db.stmt(
            "SELECT profile, provider, model, SUM(i), SUM(o), SUM(c), SUM(cost) FROM ("
            "  SELECT profile, provider, model, tokens_in AS i, tokens_out AS o,"
            "         tokens_cached AS c, cost_usd AS cost FROM usage WHERE at >= ?1"
            "  UNION ALL"
            "  SELECT profile, provider, model, tokens_in, tokens_out, tokens_cached, cost_usd"
            "  FROM usage_daily WHERE day >= ?2)"
            " GROUP BY profile, provider, model ORDER BY profile, provider, model");
        q->bind(1, to_ms(since));
        q->bind(2, utc_day(since));
        return read_totals(*q);
    });
}

Result<std::int64_t> newest(Db& db, std::int64_t session_id) {
    return guard([&]() -> std::int64_t {
        auto q = db.stmt("SELECT COALESCE(MAX(id), 0) FROM usage WHERE session_id = ?");
        q->bind(1, session_id);
        return q->executeStep() ? q->getColumn(0).getInt64() : 0;
    });
}

Result<std::vector<UsageTotal>> since(Db& db, std::int64_t session_id, std::int64_t row) {
    return guard([&] {
        auto q = db.stmt("SELECT profile, provider, model, SUM(tokens_in), SUM(tokens_out),"
                         " SUM(tokens_cached),"
                         " CASE WHEN COUNT(cost_usd) = COUNT(*) THEN SUM(cost_usd) END"
                         " FROM usage WHERE session_id = ? AND id > ?"
                         " GROUP BY profile, provider, model ORDER BY profile, provider, model");
        q->bind(1, session_id);
        q->bind(2, row);
        return read_totals(*q);
    });
}

Result<void> roll_up(Db& db, std::span<const std::int64_t> session_ids) {
    return guard([&] {
        for (const std::int64_t id : session_ids) {
            auto q = db.stmt(
                "INSERT INTO usage_daily (day, profile, provider, model, tokens_in, tokens_out,"
                "                         tokens_cached, cost_usd)"
                " SELECT strftime('%Y-%m-%d', at / 1000, 'unixepoch'), profile, provider, model,"
                "        SUM(tokens_in), SUM(tokens_out), SUM(tokens_cached), SUM(cost_usd)"
                " FROM usage WHERE session_id = ? GROUP BY 1, 2, 3, 4"
                " ON CONFLICT (day, profile, provider, model) DO UPDATE SET"
                "  tokens_in = tokens_in + excluded.tokens_in,"
                "  tokens_out = tokens_out + excluded.tokens_out,"
                "  tokens_cached = tokens_cached + excluded.tokens_cached,"
                "  cost_usd = CASE WHEN excluded.cost_usd IS NULL THEN cost_usd"
                "             ELSE COALESCE(cost_usd, 0) + excluded.cost_usd END");
            q->bind(1, id);
            q->exec();
        }
    });
}

} // namespace lol::store::usage
