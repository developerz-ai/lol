#include "lol/app/repo_memory.hpp"

#include "lol/app/command_line.hpp"
#include "lol/store/kv.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/heavy.hpp"
#include "lol/tools/process.hpp"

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
constexpr int kSteady = 20; // greens in a row: whatever made a check flaky is gone
constexpr int kNotFound = 127;
constexpr int kNoVerdict = 124; // from here on: timeout(1), a program that is not there, a signal

struct KindRule {
    Kind kind;
    std::string_view name; // in lol.db
    std::size_t most;      // kept, the newest
    std::chrono::days unseen;
};

constexpr std::array<KindRule, 4> kKinds{{{Kind::suite, "suite", 4, std::chrono::days{30}},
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
           std::ranges::all_of(
               name, [](char c) { return alnum(c) || std::string_view{"._+-"}.contains(c); });
}

// A word where a password or a key goes in, whatever stands behind it.
bool names_a_secret(std::string_view command) {
    static constexpr std::array<std::string_view, 6> kAnywhere{
        "pass", "secret", "credential", "bearer", "authorization", "apikey"};
    static constexpr std::array<std::string_view, 5> kWithValue{
        "key", "token", "pwd", "auth", "pat"};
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
        const bool system =
            word.starts_with("/usr/") || word.starts_with("/bin/") || word == "/dev/null";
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

// The commands of a check's name, each with the `cd` it runs behind.
std::vector<std::string> commands_in(std::string_view name) {
    std::vector<std::string> out;
    std::string where;
    for (const auto& command : commands_of(name)) {
        auto text = one_line(command.text);
        if (text.starts_with("cd ")) {
            where = text == "cd ." ? "" : text + " && ";
        } else {
            out.push_back(where + text);
        }
    }
    return out;
}

std::string day(std::chrono::sys_seconds at) {
    return std::format("{:%F}", std::chrono::floor<std::chrono::days>(at));
}

std::string told_of(const RepoFact& fact) {
    std::string said;
    if (is_check(fact.kind)) {
        const bool green = fact.exit == 0;
        said =
            green ? "green" : std::format("red at its last run (exit {})", fact.exit.value_or(1));
        if (fact.took > 0s) {
            said += std::format(", {}{}", in_seconds(fact.took), green ? "" : " when green");
        }
        if (fact.both_ways != std::chrono::sys_seconds{}) {
            said +=
                std::format(", flaky: ended both ways on the same files {}", day(fact.both_ways));
            said += fact.greens > 0 ? std::format(" and green {} in a row since", fact.greens) : "";
        }
    } else {
        const int exit = fact.exit.value_or(0);
        said = in_seconds(fact.took) + (exit == 0 ? "" : std::format(", exit {}", exit));
    }
    return std::format("`{}` {}", fact.name, said);
}

// From 0 to `most`, whatever a damaged row says.
std::int64_t number_at(const json::object& o, std::string_view key, std::int64_t most) {
    const auto* v = o.if_contains(key);
    if (v == nullptr) {
        return 0;
    }
    const auto n = v->try_to_number<std::int64_t>();
    return n ? std::clamp<std::int64_t>(*n, 0, most) : 0;
}

std::chrono::sys_seconds time_at(const json::object& o, std::string_view key) {
    constexpr std::chrono::sys_seconds kLast =
        std::chrono::sys_days{std::chrono::January / 1 / 9999};
    return std::chrono::sys_seconds{
        std::chrono::seconds{number_at(o, key, kLast.time_since_epoch().count())}};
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
    if (rule == kKinds.end() ||
        !(rule->kind == Kind::missing ? is_program(text) : may_keep(text))) {
        return std::nullopt;
    }
    return RepoFact{
        .kind = rule->kind,
        .name = std::move(text),
        .exit = o->contains("exit") ? std::optional{static_cast<int>(number_at(*o, "exit", 255))}
                                    : std::nullopt,
        .took =
            std::chrono::milliseconds{number_at(*o, "ms", std::chrono::milliseconds{24h}.count())},
        .last = time_at(*o, "last"),
        .greens = static_cast<int>(number_at(*o, "greens", kSteady)),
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
    if (number_at(*row, "v", kVersion + 1) > kVersion) {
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
    const auto old = std::ranges::find_if(known, [&seen](const RepoFact& f) {
        return f.name == seen.name && (f.kind == Kind::missing) == (seen.kind == Kind::missing);
    });
    if (seen.kind == Kind::test && old == known.end() &&
        seen.both_ways == std::chrono::sys_seconds{}) {
        return; // one test out of a suite, of a run that is over, is nobody's news
    }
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
    now.greens = std::min(now.greens, kSteady);
    if (now.greens == kSteady) {
        now.both_ways = {};
    }
    if (now.kind == Kind::missing || (now.exit != kNotFound && now.exit != kNotFound - 1)) {
        known.push_back(std::move(now));
    }
}

void expire(RepoFacts& known, std::chrono::sys_seconds now) {
    std::erase_if(known,
                  [now](const RepoFact& f) { return now - f.last > rule_of(f.kind).unseen; });
    // `go test ./... -run X` is a part of `go test ./...`.
    std::vector<std::string> suites;
    for (const auto& f : known) {
        if (f.kind == Kind::suite) {
            suites.push_back(f.name + " ");
        }
    }
    std::erase_if(known, [&suites](const RepoFact& f) {
        return f.kind == Kind::suite &&
               std::ranges::any_of(suites, [&f](const auto& s) { return f.name.starts_with(s); });
    });
    for (const auto& rule : kKinds) {
        const auto many =
            static_cast<std::size_t>(std::ranges::count(known, rule.kind, &RepoFact::kind));
        auto extra = many - std::min(many, rule.most);
        std::erase_if(known, [&](const RepoFact& f) { // the oldest come first
            if (f.kind != rule.kind || extra == 0) {
                return false;
            }
            --extra;
            return true;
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
    constexpr std::string_view kHead =
        "- known here (measured in earlier runs, not on the files as they are now): ";
    constexpr std::string_view kNext = " · ";
    std::string missing;
    for (const auto& f : facts | std::views::reverse) {
        if (f.kind == Kind::missing) {
            missing += (missing.empty() ? "not on PATH: " : ", ") + f.name;
        }
    }
    const auto fixed = kHead.size() + missing.size() + kNext.size();
    auto left = most - std::min(most, fixed);
    std::array<std::string, 3> shown; // in the order of Kind
    for (const auto kind : {Kind::suite, Kind::slow, Kind::test}) {
        for (const auto& f : facts | std::views::reverse) {
            if (f.kind != kind) {
                continue;
            }
            const auto told = told_of(f) + std::string{kNext};
            if (told.size() > left) {
                left = 0; // nothing that counts less goes in its place
                break;
            }
            left -= told.size();
            shown.at(std::to_underlying(kind)) += told;
        }
    }
    auto out = shown[0] + shown[1] + shown[2] + missing;
    if (out.ends_with(kNext)) {
        out.resize(out.size() - kNext.size());
    }
    return out.empty() ? out : std::format("{}{}\n", kHead, out);
}

std::string facts_key(const fs::path& root) {
    constexpr std::string_view kLink = "gitdir: ";
    const auto line_in = [](const fs::path& file) {
        constexpr std::size_t kLongest = std::size_t{16} * 1024;
        const auto text = tools::read_file(file, kLongest);
        return text ? text->substr(0, text->find('\n')) : std::string{};
    };
    auto at = root;
    std::error_code ec;
    // `.git` is a file in a linked worktree and in a submodule; only the git directory of the first
    // says where the one it shares is.
    if (fs::is_regular_file(root / ".git", ec)) {
        if (const auto link = line_in(root / ".git"); link.starts_with(kLink)) {
            const auto own = root / link.substr(kLink.size());
            if (const auto common = line_in(own / "commondir"); !common.empty()) {
                at = (own / common / "").lexically_normal().parent_path();
                at = at.filename() == ".git" ? at.parent_path() : at;
            }
        }
    }
    return "repo:" + at.string();
}

bool on_path(std::string_view program) {
    return !tools::find_program(program).empty();
}

store::Result<std::string>
recall(store::Db& db, std::string_view key, std::chrono::sys_seconds now, const OnPath& on_path) {
    const auto row = store::kv::get(db, key);
    if (!row) {
        return std::unexpected(row.error());
    }
    auto known = parse_facts(row->value_or("{}")).value_or(RepoFacts{});
    expire(known, now);
    std::erase_if(known, [&](const RepoFact& f) { // installed since
        return f.kind == Kind::missing && on_path(f.name);
    });
    return render(known);
}

store::Result<void> remember(store::Db& db,
                             std::string_view key,
                             std::span<const RepoFact> seen,
                             std::chrono::sys_seconds now) {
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
        expire(*known, now);
        const auto written = store::kv::replace_if(db, key, *row, to_json(*known));
        if (!written) {
            return std::unexpected(written.error());
        }
        if (*written) {
            return {};
        }
    }
    return seen.empty()
               ? store::Result<void>{}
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
    constexpr std::string_view kAnd = " && ";
    if (const auto end = name.find_first_of("/ ", kTree.size());
        name.starts_with(kTree) && end != name.npos) {
        name = name[end] == '/' ? "cd " + name.substr(end + 1)
                                : name.substr(std::min(name.size(), end + kAnd.size()));
    }
    const int exit = check.exit.value_or(kNoVerdict); // hidden: as good as none
    if (exit >= kNoVerdict && exit != kNotFound && exit != kNotFound - 1) {
        return;
    }
    const bool green = exit == 0;
    RepoFact fact{.kind = check.suite ? Kind::suite : Kind::test,
                  .name = name,
                  .exit = exit,
                  .last = std::chrono::floor<std::chrono::seconds>(call.since),
                  .greens = green ? 1 : 0};
    if (const auto parts = commands_in(name); parts.size() > 1) {
        // Of `go vet ./... && go test ./...` each check passed; which one failed nobody knows.
        for (const auto& part : green ? parts : std::vector<std::string>{}) {
            const auto weight = tools::weigh(part, {});
            fact.kind = weight == tools::Weight::heavy ? Kind::suite : Kind::test;
            fact.name = part;
            if (weight != tools::Weight::light && may_keep(part)) {
                add(fact);
            }
        }
        return;
    }
    if (!may_keep(name)) {
        return;
    }
    const bool alone = call.checks.size() == 1 && check.first && check.last;
    if (green && alone) {
        fact.took = time_of(call.result).value_or(0ms);
    }
    // Flaky is only what ran twice on the same files with no command in between that may have
    // changed something else: a package that was installed makes a red check green, too.
    const auto* const look = ran.looks.size() == 1 ? &ran.looks.front() : nullptr;
    if (alone && !ran.beside && look != nullptr && look->before && look->before == look->after) {
        End end{.green = green, .files = *look->before, .as_of = ran.as_of};
        if (const auto last = ends_.find(name);
            last != ends_.end() && last->second.green != green && last->second.files == end.files &&
            last->second.as_of + 1 == ran.as_of) {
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
        if (is_program(program) && !on_path_(program) &&
            std::ranges::none_of(seen_, [&](const RepoFact& f) {
                return f.kind == Kind::missing && f.name == program;
            })) {
            add({.kind = Kind::missing, .name = std::string{program}, .last = at});
        }
    };
    std::vector<std::string> ran; // the programs of this line itself
    for (const auto& command : commands_of(call.line)) {
        const auto words = words_of(command.text);
        const auto program = program_of(words);
        if (program.empty()) {
            continue;
        }
        ran.push_back(program.front());
        // `which a b`, `command -v a`: whether they are there. program_of() has passed over the
        // `command -v`.
        const bool which = program.front() == "which";
        if (which || std::ranges::search(words, std::array<std::string, 2>{"command", "-v"})) {
            for (const auto& name : program.subspan(which ? 1 : 0)) {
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
    static constexpr std::array<std::string_view, 16> kElsewhere{"sleep",
                                                                 "gh",
                                                                 "ssh",
                                                                 "scp",
                                                                 "rsync",
                                                                 "curl",
                                                                 "wget",
                                                                 "mysql",
                                                                 "mariadb",
                                                                 "psql",
                                                                 "redis-cli",
                                                                 "mongosh",
                                                                 "aws",
                                                                 "gcloud",
                                                                 "az",
                                                                 "kubectl"};
    const auto lone = lone_command(call);
    const bool judged = std::ranges::any_of(
        call.checks, [](const auto& c) { return c.first.exit.value_or(kNoVerdict) < kNoVerdict; });
    if (lone && !judged && !std::ranges::contains(kElsewhere, lone->program) &&
        may_keep(lone->name)) {
        add({.kind = Kind::slow,
             .name = lone->name,
             .exit = lone->exit,
             .took = *took,
             .last = at});
    }
}

} // namespace lol::app
