#include "lol/app/observers.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <ctime>
#include <string>

using namespace lol;
using namespace lol::app;
using namespace std::chrono_literals;

namespace {

// A local time, as the machine that runs this has it.
std::chrono::system_clock::time_point local(int month, int day, int hour, int minute) {
    std::tm t{};
    t.tm_year = 126;
    t.tm_mon = month - 1;
    t.tm_mday = day;
    t.tm_hour = hour;
    t.tm_min = minute;
    t.tm_isdst = -1;
    return std::chrono::system_clock::from_time_t(std::mktime(&t));
}

provider::UsageRecord spent(std::string model, double usd, bool estimated) {
    provider::UsageRecord record;
    record.model = std::move(model);
    record.usage.out = 1000;
    record.cost_usd = usd;
    record.ceiling_usd = usd;
    record.estimated = estimated;
    return record;
}

} // namespace

TEST_CASE("app: a wait says its day and how long it is, once it is long", "[app]") {
    const auto now = local(12, 21, 22, 11);
    CHECK(until_text(local(12, 21, 22, 40), now) == "22:40");
    CHECK(until_text(local(12, 21, 23, 30), now) == "23:30 (1h19m)");
    CHECK(until_text(local(12, 22, 0, 5), now) == "tomorrow 00:05 (1h54m)");
    CHECK(until_text(local(12, 22, 14, 13), now) == "tomorrow 14:13 (16h02m)");
    CHECK(until_text(local(12, 29, 14, 13), now) == "Dec 29 14:13 (7d16h)");
    CHECK(until_text(local(12, 31, 1, 0), local(12, 30, 9, 0)) == "tomorrow 01:00 (16h00m)");
    CHECK(until_text(now - 5min, now) == "22:06"); // just over
}

TEST_CASE("app ledger: an estimated cost marks the total, it does not blank it", "[app]") {
    Ledger ledger(std::nullopt, {}, {});
    ledger.begin_run();
    ledger.on_usage(spent("p/a", 1.0, false));
    CHECK_FALSE(ledger.totals().estimated);
    ledger.on_usage(spent("p/b", 0.5, true));
    ledger.on_usage(spent("p/a", 1.0, false));
    CHECK(ledger.totals().cost_usd == 2.5);
    CHECK(ledger.totals().estimated); // one part of it is, so the sum is
    CHECK(ledger.by_model() == "models: a $2.00 · b ~$0.50");

    auto unpriced = spent("p/c", 0, true);
    unpriced.cost_usd.reset(); // no price: there is nothing to estimate with
    ledger.on_usage(unpriced);
    CHECK_FALSE(ledger.totals().cost_usd);
}
