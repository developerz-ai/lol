#include "lol/app/repo_memory.hpp"

#include "lol/app/command_line.hpp"
#include "lol/store/kv.hpp"
#include "lol/tools/fs.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <ranges>
#include <utility>

namespace lol::app {

namespace json = boost::json;
namespace fs = std::filesystem;
using Kind = RepoFact::Kind;
using namespace std::chrono_literals;

namespace {

constexpr int kVersion = 1;
constexpr auto kSlow = 60s;
constexpr int kNotFound = 127;
constexpr int kNoVerdict = 124; // from here on: timeout(1), a program that is not there, a signal

struct KindRule {
    Kind kind;
    std::string_view name; // in lol.db
    std::size_t most;      // kept, the newest
    std::chrono::days unseen;
};

constexpr std::array<KindRule, 4> kKinds{{{Kind::suite, "suite", 8, std::chrono::days{30}},
                                          {Kind::test, "test", 2, std::chrono::days{30}},
                                          {Kind::slow, "slow", 4, std::chrono::days{14}},
                                          {Kind::missing, "missing", 8, std::chrono::days{14}}}};

const KindRule& rule_of(Kind kind) {
    return *std::ranges::find(kKinds, kind, &KindRule::kind);
}

bool is_check(Kind kind) {
    return kind == Kind::suite || kind == Kind::test;
}

bool alnum(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0;
}

bool is_program(std::string_view name) {
    return !name.empty() && name.size() <= 40 && alnum(name.front()) &&
           std::ranges::all_of(name,
                               [](char c) { return alnum(c) || std::string_view{"._+-"}.contains(c); });
}

// A word where a password or a key goes in, whatever stands behind it.
bool names_a_secret(std::string_view command) {
    static constexpr std::array<std::string_view, 6> kAnywhere{
        "pass", "secret", "credential", "bearer", "authorization", "apikey"};
    static constexpr std::array<std::string_view, 5> kWithValue{"key", "token", "pwd", "auth", "pat"};
    std::string low{command};
    std::ranges::transform(low, low.begin(), [](unsigned char c) { return std::tolower(c); });
    return std::ranges::any_of(kAnywhere, [&](auto word) { return low.contains(word); }) ||
           std::ranges::any_of(kWithValue, [&](auto word) {
               for (auto at = low.find(word); at != low.npos; at = low.find(word, at + 1)) {
                   const auto end = at + word.size();
                   if (end < low.size() && std::string_view{" =:"}.contains(low[end])) {
                       return true;
                   }
               }
               return false;
           });
}

// Twenty letters and digits in a row, of both: a key nobody told lol of, or a hash.
bool looks_random(std::string_view command) {
    std::size_t run = 0;
    bool digit = false;
    bool letter = false;
    for (const char c : command) {
        if (!alnum(c)) {
            run = 0;
            digit = letter = false;
            continue;
        }
        const bool number = std::isdigit(static_cast<unsigned char>(c)) != 0;
        digit = digit || number;
        letter = letter || !number;
        if (++run >= 20 && digit && letter) {
            return true;
        }
    }
    return false;
}

// Names a file by a path that does not start at the repository.
bool leads_out(std::string_view command) {
    constexpr std::string_view kEnds = " =:,;'\"()<>&|";
    while (!command.empty()) {
        const auto end = std::min(command.size(), command.find_first_of(kEnds));
        const auto word = command.substr(0, end);
        command.remove_prefix(std::min(command.size(), end + 1));
        const bool system = word.starts_with("/usr/") || word.starts_with("/bin/") || word == "/dev/null";
        const bool up = std::ranges::any_of(std::views::split(word, '/'), [](const auto& part) {
            return std::string_view{part} == "..";
        });
        if (word.starts_with('~') || (word.starts_with('/') && !system) || up) {
            return true;
        }
    }
    return false;
}

// `$DIR`: only the shell knows what it says. `$(nproc)` and a pattern's `$'` say all.
bool has_variable(std::string_view command) {
    for (auto at = command.find('$'); at != command.npos; at = command.find('$', at + 1)) {
        const auto rest = command.substr(at + 1);
        if (!rest.empty() && (alnum(rest[0]) || std::string_view{"_{("}.contains(rest[0])) &&
            !rest.starts_with("(nproc)")) {
            return true;
        }
    }
    return false;
}

// The programs that this line of output says the shell did not find: `bash: line 2: python: command
// not found`, `sh: 1: eslint: not found`, `env: 'node': No such file or directory`.
std::string_view not_found(std::string_view row) {
    const auto cut = [&row](std::string_view end) {
        return row.ends_with(end) ? row.substr(0, row.size() - end.size()) : std::string_view{};
    };
    auto rest = cut(": command not found");
    rest = rest.empty() ? cut(": not found") : rest;
    if (rest.empty() && (row.starts_with("env: ") || row.starts_with("/usr/bin/env: ") ||
                         row.starts_with("make: "))) {
        rest = cut(": No such file or directory");
    }
    const auto colon = rest.rfind(": ");
    if (colon == rest.npos) {
        return {};
    }
    rest.remove_prefix(colon + 2);
    for (const std::string_view quote : {"'", "‘", "’"}) {
        rest.remove_prefix(rest.starts_with(quote) ? quote.size() : 0);
        rest.remove_suffix(rest.ends_with(quote) ? quote.size() : 0);
    }
    return is_program(rest) ? rest : std::string_view{};
}

std::string day(std::chrono::sys_seconds at) {
    return std::format("{:%F}", std::chrono::floor<std::chrono::days>(at));
}

std::string line_of(const RepoFact& fact) {
    std::string said;
    if (is_check(fact.kind)) {
        const bool green = fact.exit == 0;
        said = green ? "green" : std::format("red at its last run (exit {})", fact.exit.value_or(1));
        if (fact.took > 0s) {
            said += std::format(", {}{}", in_seconds(fact.took), green ? "" : " when green");
        }
        if (fact.both_ways != std::chrono::sys_seconds{}) {
            said += std::format("; flaky: ended both ways on the same files {}", day(fact.both_ways));
            said += fact.greens > 0 ? std::format(", green {} times in a row since", fact.greens) : "";
        }
    } else {
        said = in_seconds(fact.took) +
               (fact.exit.value_or(0) == 0 ? "" : std::format(", exit {}", *fact.exit));
    }
    return std::format("  - `{}`: {} ({})\n", fact.name, said, day(fact.last));
}

std::int64_t number_at(const json::object& o, std::string_view key) {
    const auto* v = o.if_contains(key);
    const auto n = v != nullptr ? v->try_to_number<std::int64_t>() : json::result<std::int64_t>{0};
    return n ? *n : 0;
}

std::chrono::sys_seconds time_at(const json::object& o, std::string_view key) {
    return std::chrono::sys_seconds{std::chrono::seconds{number_at(o, key)}};
}

std::optional<RepoFact> fact_at(const json::value& v) {
    const auto* const o = v.if_object();
    const auto* const kind = o != nullptr ? o->if_contains("kind") : nullptr;
    const auto* const name = o != nullptr ? o->if_contains("name") : nullptr;
    if (kind == nullptr || name == nullptr || !kind->is_string() || !name->is_string()) {
        return std::nullopt;
    }
    const auto* const rule =
        std::ranges::find(kKinds, std::string_view{kind->get_string()}, &KindRule::name);
    std::string text{name->get_string()};
    if (rule == kKinds.end() || !(rule->kind == Kind::missing ? is_program(text) : may_keep(text))) {
        return std::nullopt;
    }
    return RepoFact{
        .kind = rule->kind,
        .name = std::move(text),
        .exit = o->contains("exit") ? std::optional{static_cast<int>(number_at(*o, "exit"))}
                                    : std::nullopt,
        .took = std::chrono::milliseconds{number_at(*o, "ms")},
        .last = time_at(*o, "last"),
        .greens = static_cast<int>(number_at(*o, "greens")),
        .both_ways = time_at(*o, "both_ways")};
}

} // namespace

std::optional<RepoFacts> parse_facts(std::string_view text) {
    boost::system::error_code ec;
    const auto parsed = json::parse(text, ec);
    const auto* const row = ec ? nullptr : parsed.if_object();
    if (row == nullptr) {
        return RepoFacts{};
    }
    if (number_at(*row, "v") > kVersion) {
        return std::nullopt;
    }
    RepoFacts out;
    if (const auto* facts = row->if_contains("facts"); facts != nullptr && facts->is_array()) {
        for (const auto& v : facts->get_array()) {
            if (auto fact = fact_at(v)) {
                out.push_back(std::move(*fact));
            }
        }
    }
    return out;
}

std::string to_json(const RepoFacts& facts) {
    json::array list;
    for (const auto& fact : facts) {
        json::object o{{"kind", rule_of(fact.kind).name},
                       {"name", fact.name},
                       {"last", fact.last.time_since_epoch().count()}};
        if (fact.exit) {
            o["exit"] = *fact.exit;
        }
        if (fact.took > 0ms) {
            o["ms"] = fact.took.count();
        }
        if (fact.greens > 0) {
            o["greens"] = fact.greens;
        }
        if (fact.both_ways != std::chrono::sys_seconds{}) {
            o["both_ways"] = fact.both_ways.time_since_epoch().count();
        }
        list.push_back(std::move(o));
    }
    return json::serialize(json::object{{"v", kVersion}, {"facts", std::move(list)}});
}

void note(RepoFacts& known, const RepoFact& seen) {
    constexpr int kSteady = 20; // greens in a row: whatever made it flaky is gone
    const auto old = std::ranges::find_if(known, [&seen](const RepoFact& f) {
        return f.name == seen.name && (f.kind == Kind::missing) == (seen.kind == Kind::missing);
    });
    auto now = seen;
    if (old != known.end()) {
        if (is_check(old->kind) && seen.kind == Kind::slow) {
            return; // it was cut off: no word on the check
        }
        if (is_check(old->kind)) {
            now.took = now.took > 0ms ? now.took : old->took;
            now.greens += now.exit == 0 ? old->greens : 0;
            now.both_ways = std::max(now.both_ways, old->both_ways);
        }
        known.erase(old);
    }
    if (now.greens >= kSteady) {
        now.both_ways = {};
    }
    if (now.kind == Kind::missing || (now.exit != kNotFound && now.exit != kNotFound - 1)) {
        known.push_back(std::move(now));
    }
}

void expire(RepoFacts& known, std::chrono::sys_seconds now, const OnPath& on_path) {
    std::erase_if(known, [&](const RepoFact& f) {
        return now - f.last > rule_of(f.kind).unseen || (f.kind == Kind::missing && on_path(f.name));
    });
    for (const auto& rule : kKinds) {
        auto many = std::ranges::count(known, rule.kind, &RepoFact::kind);
        std::erase_if(known, [&](const RepoFact& f) { // the oldest come first
            return f.kind == rule.kind && std::cmp_greater(many, rule.most) && many-- > 0;
        });
    }
}

bool may_keep(std::string_view command) {
    constexpr std::size_t kLongest = 120;
    // Of ASCII alone: «redacted» is not, nor is what could end the line it is shown on.
    return !command.empty() && command.size() <= kLongest &&
           std::ranges::all_of(command, [](char c) { return c >= ' ' && c < 0x7f && c != '`'; }) &&
           !command.contains("://") && !command.contains("tmp/lol/") &&
           !command.contains(".claude/worktrees/") && !names_a_secret(command) &&
           !looks_random(command) && !leads_out(command) && !has_variable(command);
}

std::string render(const RepoFacts& facts, std::size_t most) {
    std::string missing;
    for (const auto& f : facts | std::views::reverse) {
        if (f.kind == Kind::missing) {
            missing += (missing.empty() ? "" : ", ") + f.name;
        }
    }
    if (facts.empty()) {
        return {};
    }
    std::string out = "- known here (lol measured it in earlier runs; it says nothing of the files "
                      "as they are now):\n";
    if (!missing.empty()) {
        missing = std::format("  - not on PATH: {}\n", missing);
    }
    auto left = most - std::min(most, out.size() + missing.size());
    std::array<std::string, 3> shown; // in the order of kKinds
    for (const auto kind : {Kind::suite, Kind::slow, Kind::test}) {
        for (const auto& f : facts | std::views::reverse) {
            if (f.kind != kind) {
                continue;
            }
            const auto line = line_of(f);
            if (line.size() > left) {
                left = 0; // nothing that counts less goes in its place
                break;
            }
            left -= line.size();
            shown.at(static_cast<std::size_t>(kind)) += line;
        }
    }
    return out + shown[0] + shown[1] + shown[2] + missing;
}

std::string facts_key(const fs::path& root) {
    constexpr std::string_view kLink = "gitdir: ";
    constexpr std::size_t kLongest = std::size_t{16} * 1024;
    std::string at = root.string();
    std::error_code ec;
    // `.git` is a file in a linked worktree: `gitdir: <main>/.git/worktrees/<name>`.
    if (fs::is_regular_file(root / ".git", ec)) {
        if (const auto text = tools::read_file(root / ".git", kLongest);
            text && text->starts_with(kLink)) {
            const auto dir = text->substr(kLink.size(), text->find('\n') - kLink.size());
            const auto full = (root / dir).lexically_normal().string();
            if (const auto linked = full.rfind("/worktrees/"); linked != full.npos) {
                at = full.substr(0, linked);
                at.resize(at.size() - (at.ends_with("/.git") ? 5 : 0));
            }
        }
    }
    return "repo:" + at;
}

store::Result<std::string>
recall(store::Db& db, std::string_view key, std::chrono::sys_seconds now, const OnPath& on_path) {
    const auto row = store::kv::get(db, key);
    if (!row) {
        return std::unexpected(row.error());
    }
    auto known = parse_facts(row->value_or("{}")).value_or(RepoFacts{});
    expire(known, now, on_path);
    return render(known);
}

store::Result<void> remember(store::Db& db,
                             std::string_view key,
                             std::span<const RepoFact> seen,
                             std::chrono::sys_seconds now,
                             const OnPath& on_path) {
    constexpr int kTries = 3; // each one lost means another lol has written
    for (int i = 0; i < kTries && !seen.empty(); ++i) {
        const auto row = store::kv::get(db, key);
        if (!row) {
            return std::unexpected(row.error());
        }
        auto known = parse_facts(row->value_or("{}"));
        if (!known) {
            return {};
        }
        for (const auto& fact : seen) {
            note(*known, fact);
        }
        expire(*known, now, on_path);
        const auto written = store::kv::replace_if(db, key, *row, to_json(*known));
        if (!written) {
            return std::unexpected(written.error());
        }
        if (*written) {
            return {};
        }
    }
    return seen.empty() ? store::Result<void>{}
                        : store::fail(store::Code::busy, "other lols kept writing what they learned");
}

void RepoWatch::add(RepoFact fact) {
    constexpr std::size_t kMost = 200;
    if (seen_.size() == kMost) {
        seen_.erase(seen_.begin());
    }
    seen_.push_back(std::move(fact));
}

void RepoWatch::check(const EndedCall& call, const CheckFact& check, const CheckList::Ran& ran) {
    std::string name = check.command;
    // What a worker ran in its worktree holds for the repository: `cd .claude/worktrees/x/app && `.
    constexpr std::string_view kTree = "cd .claude/worktrees/";
    if (name.starts_with(kTree)) {
        const auto end = name.find_first_of("/ ", kTree.size());
        name = end == name.npos        ? ""
               : name[end] == '/'      ? "cd " + name.substr(end + 1)
               : name.starts_with("cd ") ? name.substr(std::min(name.size(), end + 4))
                                       : name;
    }
    if (!check.exit || (*check.exit >= kNoVerdict && *check.exit < kNotFound - 1) ||
        *check.exit > kNotFound || !may_keep(name)) {
        return;
    }
    const bool green = *check.exit == 0;
    const bool alone = call.checks.size() == 1 && check.first && check.last;
    RepoFact fact{.kind = check.suite ? Kind::suite : Kind::test,
                  .name = name,
                  .exit = check.exit,
                  .took = green && alone ? time_of(call.result).value_or(0ms) : 0ms,
                  .last = std::chrono::floor<std::chrono::seconds>(call.since),
                  .greens = green ? 1 : 0};
    // Flaky is only what ran twice on the same files with no command in between that may have
    // changed something else: a package that was installed makes a red check green, too.
    const auto* const look = ran.looks.size() == 1 ? &ran.looks.front() : nullptr;
    if (alone && !ran.beside && look != nullptr && look->before && look->before == look->after) {
        End end{.green = green, .files = *look->before, .as_of = ran.as_of};
        if (const auto last = ends_.find(name);
            last != ends_.end() && last->second.green != green &&
            last->second.files == end.files && last->second.as_of + 1 == ran.as_of) {
            fact.both_ways = fact.last;
            fact.greens = 0;
        }
        ends_.insert_or_assign(name, std::move(end));
    }
    add(std::move(fact));
}

void RepoWatch::ended(const EndedCall& call) {
    for (const auto& [check, ran] : call.checks) {
        this->check(call, check, ran);
    }
    const auto at = std::chrono::floor<std::chrono::seconds>(call.since);
    const auto missing = [&](std::string_view program) {
        if (is_program(program) &&
            std::ranges::none_of(seen_, [&](const RepoFact& f) {
                return f.kind == Kind::missing && f.name == program;
            })) {
            add({.kind = Kind::missing, .name = std::string{program}, .last = at});
        }
    };
    const auto commands = commands_of(call.line);
    std::vector<std::string> ran; // by this line itself
    for (const auto& command : commands) {
        const auto words = words_of(command.text);
        auto program = program_of(words);
        if (program.empty()) {
            continue;
        }
        ran.push_back(program.front());
        const bool asks = program.front() == "which" ||
                          (program.front() == "-v" && std::ranges::contains(words, "command"));
        if (asks) { // whether it is there
            for (const auto& name : program.subspan(1)) {
                missing(name);
            }
        }
    }
    for (const auto part : std::views::split(printed_by(call.result), '\n')) {
        const std::string_view row{part};
        const auto program = not_found(row);
        // What the line's own shell did not find is one of its commands, or a slip in its quotes.
        if (!program.empty() &&
            (!row.starts_with("bash: ") || std::ranges::contains(ran, program))) {
            missing(program);
        }
    }
    const auto took = time_of(call.result);
    if (!took || *took < kSlow) {
        return;
    }
    // How long these take is up to another machine, and their arguments are where passwords stand.
    static constexpr std::array<std::string_view, 16> kElsewhere{
        "sleep",   "gh",    "ssh",       "scp",     "rsync", "curl",   "wget", "mysql",
        "mariadb", "psql",  "redis-cli", "mongosh", "aws",   "gcloud", "az",   "kubectl"};
    const auto lone = lone_command(call);
    const bool judged = std::ranges::any_of(
        call.checks, [](const auto& c) { return c.first.exit.value_or(kNoVerdict) < kNoVerdict; });
    if (lone && !judged && !std::ranges::contains(kElsewhere, lone->program) &&
        may_keep(lone->name)) {
        add({.kind = Kind::slow, .name = lone->name, .exit = lone->exit, .took = *took, .last = at});
    }
}

} // namespace lol::app
