#include "lol/tools/code_index.hpp"

#include "lol/config/scrub.hpp"
#include "lol/tools/mcp/client.hpp"
#include "lol/tools/mcp/manager.hpp"

#include <boost/asio/cancellation_type.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/json/value.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <initializer_list>
#include <iterator>
#include <ranges>
#include <set>
#include <span>
#include <utility>

namespace lol::tools {

namespace asio = boost::asio;
namespace json = boost::json;

namespace {
constexpr std::size_t kSaid = 120; // bytes of an answer that an error quotes

// `line` of `answer` for an error. Keys are looked for in all of it: by one line nobody knows one
// that goes over several.
std::string quoted(std::string_view answer, std::string_view line, const config::Scrubber* known) {
    if (line.empty()) {
        return {};
    }
    const auto from = static_cast<std::size_t>(line.data() - answer.data());
    const auto rest =
        config::Scrubber::without(answer, config::secrets_in_lines(answer, known), from);
    return std::string(
        config::first_marked(std::string_view(rest).substr(0, rest.find('\n')), kSaid));
}
} // namespace

using mcp::Clock;

namespace ulsp {

namespace {

// Cuts `text` behind the first `end` and gives what stood before it; without one, all of it.
std::string_view take_to(std::string_view& text, std::string_view end) {
    const auto at = text.find(end);
    const auto head = text.substr(0, at);
    text.remove_prefix(at == std::string_view::npos ? text.size() : at + end.size());
    return head;
}

// The number `text` starts with.
std::optional<std::uint64_t> number_at(std::string_view text) {
    std::uint64_t n = 0;
    const auto read = std::from_chars(text.data(), text.data() + text.size(), n);
    return read.ec == std::errc{} ? std::optional(n) : std::nullopt;
}

std::optional<std::uint64_t> whole_number(std::string_view text) {
    const auto n = number_at(text);
    return n && std::ranges::all_of(text, [](char c) { return c >= '0' && c <= '9'; })
               ? n
               : std::nullopt;
}

// `src/a.cpp:12`
std::optional<Place> place_of(std::string_view text) {
    const auto colon = text.rfind(':');
    if (colon == std::string_view::npos || colon == 0) {
        return std::nullopt;
    }
    const auto line = whole_number(text.substr(colon + 1));
    return line ? std::optional(Place{.path = std::string(text.substr(0, colon)), .line = *line})
                : std::nullopt;
}

struct Named {
    Symbol symbol;
    std::string_view rest; // of the line
};

// `method lol::agent::PrLedger::upsert (src/lol/agent/pr_ledger.hpp:67) #818469 …`. A name may hold
// anything, a test's title does; the handle is looked for from the end, where nothing else has `#`.
std::optional<Named> symbol_of(std::string_view line) {
    constexpr std::string_view kHandle = ") #";
    const auto close = line.rfind(kHandle);
    if (close == std::string_view::npos) {
        return std::nullopt;
    }
    const auto open = line.rfind(" (", close);
    auto head = line.substr(0, std::min(open, line.size()));
    const auto kind = take_to(head, " ");
    if (open == std::string_view::npos || head.empty()) {
        return std::nullopt;
    }
    const auto place = place_of(line.substr(open + 2, close - open - 2));
    if (!place) {
        return std::nullopt;
    }
    auto rest = line.substr(close + 2);
    const auto end = std::min(rest.find_first_of(" ,"), rest.size());
    return Named{.symbol = {.kind = std::string(kind),
                            .name = std::string(head),
                            .path = place->path,
                            .line = place->line,
                            .handle = std::string(rest.substr(0, end))},
                 .rest = rest.substr(end)};
}

// `file src/main.ts  at line 2`: a use at the top level of the file whose rows these are.
std::optional<Named> file_of(std::string_view line, std::string_view file) {
    constexpr std::string_view kFile = "file ";
    if (file.empty() || !line.starts_with(kFile) || !line.substr(kFile.size()).starts_with(file)) {
        return std::nullopt;
    }
    return Named{.symbol = {.kind = "file",
                            .name = std::string(file),
                            .path = std::string(file),
                            .line = 1,
                            .handle = {}},
                 .rest = line.substr(kFile.size() + file.size())};
}

// `1 calls  function f (a.cpp:3) #1b79f3  at lines 4, 5, +2 more`, for an edge ulsp only guesses
// `1 calls_candidate  … #1b79f3 (candidate 1 of 10)  at line 4`. `(any of its 3)` is no guess: the
// use means one of the definitions the name has, and nothing else.
std::optional<Row> row_of(std::string_view line, std::string_view file) {
    const auto edge_and_hop = take_to(line, "  ");
    auto named = file_of(line, file);
    named = named ? named : symbol_of(line);
    if (!named || !number_at(edge_and_hop)) {
        return std::nullopt;
    }
    auto places = named->rest;
    const auto doubt = take_to(places, "  at line");
    Row row{.in = named->symbol,
            .certain = !edge_and_hop.ends_with("_candidate") &&
                       (!doubt.contains('(') || doubt.contains("(any of its ")),
            .lines = {}};
    if (const auto of = doubt.rfind(" of "); of != std::string_view::npos) {
        row.fits = number_at(doubt.substr(of + 4)).value_or(1);
    }
    places.remove_prefix(std::min(places.find_first_not_of("s "), places.size()));
    while (!places.empty()) {
        auto one = take_to(places, ", ");
        if (one.starts_with('+')) {
            one.remove_prefix(1);
            row.more = number_at(one).value_or(0);
        } else if (const auto n = whole_number(one)) {
            row.lines.push_back(*n);
        } else {
            return std::nullopt;
        }
    }
    return row;
}

// `at least 20 uses of the name: src/a.cpp:3 (2 uses), src/b.cpp:4, +15 more; 1 import or export of
// it: src/index.ts:1`, and a dozen like it: the places of each part, whatever it calls them.
void read_hints(std::string_view text, Relations& out) {
    while (!text.empty()) {
        auto part = take_to(text, "; ");
        if (const auto list = part.find(": "); list != std::string_view::npos) {
            part.remove_prefix(list + 2);
        }
        while (!part.empty()) {
            auto one = take_to(part, ", ");
            if (auto place = place_of(take_to(one, " ("))) {
                out.hints.push_back(std::move(*place));
            }
        }
    }
}

std::size_t used_of(std::string_view rest) {
    constexpr std::string_view kUsed = ", used ";
    return rest.starts_with(kUsed) ? number_at(rest.substr(kUsed.size())).value_or(0) : 0;
}

constexpr std::string_view kSeparators = ":.#";

} // namespace

Frame parse_frame(std::string_view text) {
    Frame out;
    out.text = text;
    while (!text.empty()) {
        const auto line = take_to(text, "\n");
        const auto field = [line](std::string_view key) {
            return line.starts_with(key) ? std::optional(line.substr(key.size())) : std::nullopt;
        };
        if (const auto status = field("status: "); status && out.status.empty()) {
            out.status = *status;
        } else if (const auto summary = field("summary: "); summary && out.summary.empty()) {
            out.summary = *summary;
        } else if (const auto index = field("index: "); index && !out.fresh) {
            out.fresh = index->contains(" pending 0 files") && !index->contains("not reconciled");
            constexpr std::string_view kEpoch = "epoch ";
            if (index->starts_with(kEpoch)) {
                out.epoch = number_at(index->substr(kEpoch.size())).value_or(0);
            }
        } else if (auto next = field("next: ")) {
            constexpr std::string_view kCursor = R"("cursor":")";
            if (const auto at = next->find(kCursor); at != std::string_view::npos) {
                next->remove_prefix(at + kCursor.size());
                out.next = take_to(*next, "\"");
            }
        } else if (!line.empty()) {
            out.body.push_back(line);
        }
    }
    return out;
}

std::expected<Relations, std::string> parse_relations(const Frame& frame,
                                                      const config::Scrubber* known) {
    constexpr std::string_view kSubject = "subject: ";
    constexpr std::string_view kHints = "unexplained: ";
    constexpr std::string_view kMore = "- +";
    const auto strange = [&](std::string_view line) {
        return std::unexpected(
            std::format("an answer lol cannot read: {}", quoted(frame.text, line, known)));
    };
    Relations out;
    std::string_view file; // whose rows follow
    for (const auto line : frame.body) {
        if (line.starts_with("module ") && line.contains(", opened in ")) {
            return Relations{};
        }
        if (line.starts_with(kSubject)) {
            auto named = symbol_of(line.substr(kSubject.size()));
            if (!named) {
                return strange(line);
            }
            out.subject = std::move(named->symbol);
        } else if (line.starts_with("  ")) {
            auto row = row_of(line.substr(2), file);
            if (!row) {
                return strange(line);
            }
            out.rows.push_back(std::move(*row));
        } else if (line.starts_with(kHints)) {
            read_hints(line.substr(kHints.size()), out);
        } else if (line.starts_with(kMore)) {
            out.more_namesakes = number_at(line.substr(kMore.size())).value_or(0);
        } else if (line.starts_with("- ")) {
            auto named = symbol_of(line.substr(2));
            if (!named) {
                return strange(line);
            }
            out.namesakes.push_back(
                {.symbol = std::move(named->symbol), .used = used_of(named->rest)});
        } else {
            file = line;
        }
    }
    if (out.subject) {
        const auto total = number_at(frame.summary);
        if (!total) {
            return strange(frame.summary);
        }
        out.total = *total;
    } else if (out.namesakes.empty()) {
        return strange(frame.summary);
    }
    return out;
}

std::vector<Symbol> parse_search(const Frame& frame) {
    std::vector<Symbol> out;
    for (const auto line : frame.body) {
        if (!line.starts_with('#')) {
            continue;
        }
        auto rest = line.substr(0, line.find("  ")); // its signature stands behind it
        const auto handle = take_to(rest, " ");
        const auto kind = take_to(rest, " ");
        const auto name = take_to(rest, " ");
        if (auto place = place_of(rest)) {
            out.push_back({.kind = std::string(kind),
                           .name = std::string(name),
                           .path = std::move(place->path),
                           .line = place->line,
                           .handle = std::string(handle)});
        }
    }
    return out;
}

bool names(std::string_view asked, std::string_view symbol) {
    if (asked.empty()) {
        return false;
    }
    // From the end, part by part: a run of separators is one.
    while (!asked.empty() && !symbol.empty()) {
        const auto a = asked.find_last_of(kSeparators);
        const auto s = symbol.find_last_of(kSeparators);
        if (asked.substr(a + 1) != symbol.substr(s + 1) || asked.substr(a + 1).empty()) {
            return false;
        }
        const auto before = [](std::string_view text, std::size_t at) {
            const auto end =
                at == std::string_view::npos ? at : text.find_last_not_of(kSeparators, at);
            return end == std::string_view::npos ? std::string_view() : text.substr(0, end + 1);
        };
        asked = before(asked, a);
        symbol = before(symbol, s);
    }
    return asked.empty();
}

std::string_view last_name(std::string_view symbol) {
    return symbol.substr(symbol.find_last_of(kSeparators) + 1); // npos + 1 is 0
}

} // namespace ulsp

namespace {

constexpr std::string_view kRelations = "relations";
constexpr std::string_view kSearch = "search";
constexpr std::string_view kSettle = "settle";
constexpr std::int64_t kRowsAPage = 200;
constexpr std::int64_t kFoundAPage = 100;
constexpr std::size_t kMostFound = 1'000; // definitions of one name: more than anybody reads
constexpr std::size_t kMostOverloads = 8;
constexpr std::string_view kNoPage = "an answer without its next page";

// Which of `params` the tool `name` does not take, "" when it takes them all.
std::string lacks(const std::vector<mcp::ToolDef>& tools,
                  std::string_view name,
                  std::initializer_list<std::string_view> params) {
    const auto tool = std::ranges::find(tools, name, &mcp::ToolDef::name);
    if (tool == tools.end()) {
        return std::format("it has no `{}`", name);
    }
    const auto* props = tool->input_schema.if_contains("properties");
    const auto* taken = props != nullptr ? props->if_object() : nullptr;
    for (const auto param : params) {
        if (taken == nullptr || !taken->contains(param)) {
            return std::format("its `{}` takes no {}", name, param);
        }
    }
    return {};
}

bool lists_references(const std::vector<mcp::ToolDef>& tools) {
    const auto tool = std::ranges::find(tools, kRelations, &mcp::ToolDef::name);
    if (tool == tools.end()) {
        return false;
    }
    boost::system::error_code ec;
    const json::value schema(tool->input_schema);
    const auto* values = schema.find_pointer("/properties/direction/enum", ec);
    const auto* list = values != nullptr ? values->if_array() : nullptr;
    return list != nullptr && std::ranges::contains(*list, json::value("references"));
}

// What lol asks that this version does not know ("" = nothing): another one has other tools.
std::string too_different(const std::vector<mcp::ToolDef>& tools) {
    for (auto lack :
         {lacks(tools, kSettle, {"timeout_ms", "projectPath"}),
          lacks(tools, kSearch, {"query", "limit", "cursor", "projectPath"}),
          lacks(tools,
                kRelations,
                {"handle", "direction", "allow_heuristic", "limit", "cursor", "projectPath"})}) {
        if (!lack.empty()) {
            return lack;
        }
    }
    return lists_references(tools) ? "" : "its `relations` lists no references";
}

std::int64_t left_ms(Clock::time_point until) {
    const auto left =
        std::chrono::duration_cast<std::chrono::milliseconds>(until - Clock::now()).count();
    return std::clamp<std::int64_t>(left, 0, 8'000); // the most `settle` takes
}

// One function written with several signatures: the one who asks for its uses means them all.
bool overloads(const ulsp::Symbol& a, const ulsp::Symbol& b) {
    return a.name == b.name && a.path == b.path;
}

// `symbol` is what was asked for, by its name or its file (`src/pick.ts:pick`), and not the nearest
// thing to it: `BOB` for `bob`.
bool meant(std::string_view asked, const ulsp::Symbol& symbol) {
    return ulsp::names(asked, symbol.name) ||
           ulsp::names(asked, std::format("{}:{}", symbol.path, ulsp::last_name(symbol.name)));
}

// Another checkout inside this one, a copy of every file: lol searches none from here.
bool elsewhere(std::string_view path) {
    return path.starts_with(".claude/worktrees/");
}

// The proven lines it names, each once: what an answer that stops at so many can show for certain.
std::size_t proven_lines(const std::vector<ulsp::Row>& rows) {
    std::set<std::pair<std::string_view, std::uint64_t>> lines;
    for (const auto& row : rows) {
        if (!row.certain || elsewhere(row.in.path)) {
            continue;
        }
        for (const auto line : row.lines) {
            lines.emplace(row.in.path, line);
        }
    }
    return lines.size();
}

// `Foo::Foo` beside `Foo`: whoever asks for the class has its constructors in the answer.
bool constructs(const ulsp::Symbol& it, const ulsp::Symbol& type) {
    return it.name.size() > type.name.size() && it.name.starts_with(type.name) &&
           ulsp::last_name(it.name) == ulsp::last_name(type.name);
}

} // namespace

asio::awaitable<std::optional<CodeIndex::Uses>>
CodeIndex::uses(std::string name, std::filesystem::path repo, std::size_t enough) {
    auto got = co_await lookup(
        {.uses = true, .name = std::move(name), .repo = repo.string(), .enough = enough});
    co_return got ? std::move(got->uses) : std::nullopt;
}

asio::awaitable<std::optional<std::vector<ulsp::Symbol>>>
CodeIndex::definitions(std::string name, std::filesystem::path repo) {
    auto got = co_await lookup({.name = std::move(name), .repo = repo.string()});
    co_return got ? std::optional(std::move(got->definitions)) : std::nullopt;
}

asio::awaitable<std::optional<CodeIndex::Answer>> CodeIndex::lookup(Question question) {
    if (pausing(question.repo)) {
        co_return std::nullopt;
    }
    const auto until = Clock::now() + options_.wait;
    const auto server = co_await servers_.code_server(until);
    if (!server) {
        missed(question.repo, {.why = server.error(), .kind = Miss::Kind::silent});
        co_return std::nullopt;
    }
    if (!*server) {
        co_return std::nullopt; // no ulsp here, or the user switched it off
    }
    const auto& [id, tools] = **server;
    if (const auto lack = too_different(tools); !lack.empty()) {
        missed(question.repo, {.why = std::format("another version than lol knows: {}", lack)});
        co_return std::nullopt;
    }
    std::optional<Miss> behind; // what it said of its index, if it did
    for (;;) {
        Asking to{.server = id, .repo = question.repo, .until = until};
        // Its watcher hears of an edit a moment after the edit: `settle` ends once every file on
        // disk is in. A file written meanwhile, by another agent, makes the answer one to repeat.
        std::optional<Miss> miss;
        if (const auto settled =
                co_await ask(to, std::string(kSettle), {{"timeout_ms", left_ms(until)}});
            !settled) {
            miss = settled.error();
        } else if (auto got = co_await answer(to, question); got) {
            answered(question.repo);
            co_return std::move(*got);
        } else {
            miss = std::move(got.error());
        }
        const auto state = co_await asio::this_coro::cancellation_state;
        if (state.cancelled() != asio::cancellation_type::none) {
            co_return std::nullopt; // the user's stop, no fault of ulsp's
        }
        if (miss->kind == Miss::Kind::behind && Clock::now() < until) {
            behind = std::move(miss);
            continue;
        }
        // Asked again until the time was up: that it is behind is why, not the call cut off then.
        missed(question.repo, behind && Clock::now() >= until ? *behind : *miss);
        co_return std::nullopt;
    }
}

CodeIndex::Got<CodeIndex::Answer> CodeIndex::answer(Asking& to, const Question& question) {
    Answer out;
    if (!question.uses) {
        auto found = co_await search(to, question.name);
        if (!found) {
            co_return std::unexpected(std::move(found.error()));
        }
        out.definitions = std::move(*found);
        co_return out;
    }
    auto uses = co_await all_uses(to, question);
    if (!uses) {
        co_return std::unexpected(std::move(uses.error()));
    }
    if (!uses->of.name.empty()) {
        out.uses = std::move(*uses);
    }
    co_return out;
}

CodeIndex::Got<CodeIndex::Uses> CodeIndex::all_uses(Asking& to, const Question& question) {
    auto first = co_await relations(to, question.name, question.enough);
    if (!first) {
        co_return std::unexpected(std::move(first.error()));
    }
    Uses out;
    const auto add = [&out](ulsp::Relations& more) {
        std::ranges::copy_if(more.rows, std::back_inserter(out.rows), [](const ulsp::Row& row) {
            return !elsewhere(row.in.path);
        });
        std::ranges::move(more.hints, std::back_inserter(out.hints));
    };
    auto& namesakes = first->namesakes;
    const auto other = [&question](const ulsp::Symbol& symbol) {
        return elsewhere(symbol.path) || !meant(question.name, symbol);
    };
    std::erase_if(namesakes, [&other](const ulsp::Namesake& n) { return other(n.symbol); });
    if (first->subject && other(*first->subject)) {
        co_return out;
    }
    std::vector<std::string> ask_for; // handles whose uses are asked for too
    if (first->subject) {
        out.of = *first->subject;
        add(*first);
    } else if (namesakes.empty()) {
        co_return out; // no such symbol
    } else {
        const auto most = std::ranges::max_element(namesakes, {}, &ulsp::Namesake::used);
        out.of = most->symbol;
        ask_for.push_back(out.of.handle);
    }
    out.more_others = first->more_namesakes;
    for (auto& [symbol, used] : namesakes) {
        if (symbol.handle == out.of.handle || constructs(symbol, out.of)) {
            continue;
        }
        if (overloads(symbol, out.of) && ask_for.size() < kMostOverloads) {
            ask_for.push_back(symbol.handle);
            out.overloads.push_back(std::move(symbol));
        } else {
            out.others.push_back(std::move(symbol));
        }
    }
    for (const auto& handle : ask_for) {
        auto more = co_await relations(to, handle, question.enough);
        if (!more) {
            co_return std::unexpected(std::move(more.error()));
        }
        if (!more->subject) {
            co_return std::unexpected(Miss{.why = "it does not know a symbol it has just named"});
        }
        add(*more);
    }
    co_return out;
}

CodeIndex::Got<ulsp::Relations>
CodeIndex::relations(Asking& to, std::string symbol, std::size_t enough) {
    ulsp::Relations out;
    std::string cursor;
    std::set<std::string> seen;
    do {
        json::object args{{"handle", symbol},
                          {"direction", "references"},
                          {"allow_heuristic", true},
                          {"limit", kRowsAPage}};
        if (!cursor.empty()) {
            args["cursor"] = cursor;
        }
        const auto text = co_await ask(to, std::string(kRelations), std::move(args));
        if (!text) {
            co_return std::unexpected(text.error());
        }
        const auto frame = ulsp::parse_frame(*text);
        if (frame.status == "not_found") {
            if (!cursor.empty()) {
                co_return std::unexpected(Miss{.why = std::string(kNoPage)});
            }
            co_return out;
        }
        auto page = ulsp::parse_relations(frame, known());
        if (!page) {
            co_return std::unexpected(Miss{.why = std::move(page.error())});
        }
        if (seen.empty()) {
            out = std::move(*page);
        } else {
            std::ranges::move(page->rows, std::back_inserter(out.rows));
        }
        cursor = frame.next;
        if (enough != 0 && proven_lines(out.rows) > enough) {
            co_return out;
        }
    } while (!cursor.empty() && seen.insert(cursor).second);
    if (out.subject && out.rows.size() != out.total) {
        co_return std::unexpected(Miss{
            .why = std::format("{} uses in an answer that counts {}", out.rows.size(), out.total)});
    }
    co_return out;
}

CodeIndex::Got<std::vector<ulsp::Symbol>> CodeIndex::search(Asking& to, const std::string& name) {
    std::vector<ulsp::Symbol> out;
    std::string cursor;
    for (;;) {
        json::object args{{"query", name}, {"limit", kFoundAPage}};
        if (!cursor.empty()) {
            args["cursor"] = cursor;
        }
        const auto text = co_await ask(to, std::string(kSearch), std::move(args));
        if (!text) {
            co_return std::unexpected(text.error());
        }
        const auto frame = ulsp::parse_frame(*text);
        if (frame.status == "not_found" && !cursor.empty()) {
            co_return std::unexpected(Miss{.why = std::string(kNoPage)});
        }
        const auto before = out.size();
        for (auto& symbol : ulsp::parse_search(frame)) {
            // A namespace is opened in every file, and a heading of a document defines nothing.
            constexpr std::array<std::string_view, 3> kNoDefinition{"module", "section", "route"};
            if (ulsp::names(name, symbol.name) && !elsewhere(symbol.path) &&
                !std::ranges::contains(kNoDefinition, std::string_view(symbol.kind))) {
                out.push_back(std::move(symbol));
            }
        }
        // The best match first: a page without one is behind them all.
        if (out.size() == before || frame.next.empty() || frame.next == cursor ||
            out.size() >= kMostFound) {
            co_return out;
        }
        cursor = frame.next;
    }
}

CodeIndex::Got<std::string> CodeIndex::ask(Asking& to, std::string tool, json::object args) {
    args["projectPath"] = to.repo;
    const auto result =
        co_await servers_.call(to.server, tool, std::move(args), Tier::main, to.until);
    if (!result) {
        // mcp::describe's words for an answer that is an error; all else is none.
        const bool said_no = result.error().starts_with("server error ");
        co_return std::unexpected(Miss{.why = result.error(),
                                       .kind = said_no ? Miss::Kind::useless : Miss::Kind::silent});
    }
    auto text = mcp::convert_result(*result).content;
    const auto frame = ulsp::parse_frame(text);
    if (frame.status == "partial" || text.contains("\nretry_after: ")) {
        co_return std::unexpected(Miss{
            .why = std::format("its index is behind: {}", quoted(text, frame.summary, known())),
            .kind = Miss::Kind::behind});
    }
    constexpr std::array<std::string_view, 3> kAnswers{"ok", "not_found", "refused"};
    if (!std::ranges::contains(kAnswers, std::string_view(frame.status))) {
        co_return std::unexpected(
            Miss{.why = std::format("{} failed: {}",
                                    tool,
                                    frame.summary.empty()
                                        ? std::string(config::first_bytes(text, kSaid, known()))
                                        : quoted(text, frame.summary, known()))});
    }
    if (!frame.fresh) {
        co_return std::unexpected(
            Miss{.why = "its index is behind the files", .kind = Miss::Kind::behind});
    }
    // `settle` moves the index on. A page behind an edit repeats rows and drops others, and the
    // count of them all still fits.
    if (tool != kSettle && to.epoch.value_or(frame.epoch) != frame.epoch) {
        co_return std::unexpected(
            Miss{.why = "its index changed within an answer", .kind = Miss::Kind::behind});
    }
    if (tool != kSettle) {
        to.epoch = frame.epoch;
    }
    co_return text;
}

bool CodeIndex::pausing(const std::string& repo) const {
    const auto now = options_.now();
    const std::scoped_lock lock(m_);
    const auto it = pauses_.find(repo);
    return it != pauses_.end() && now < it->second.resume;
}

void CodeIndex::missed(const std::string& repo, const Miss& miss) {
    const auto now = options_.now();
    {
        const std::scoped_lock lock(m_);
        if (miss.kind == Miss::Kind::useless) {
            if (!said_.insert(miss.why).second) {
                return;
            }
        } else {
            auto& state = pauses_[repo];
            if (now < state.resume) {
                return; // asked beside the one that began the pause
            }
            auto pause = options_.pause;
            for (int i = 0; i < state.misses && pause < options_.longest_pause; ++i) {
                pause *= 2;
            }
            ++state.misses;
            state.resume = now + std::min(pause, options_.longest_pause);
            if (std::exchange(state.said, miss.why) == miss.why) {
                return;
            }
        }
    }
    if (options_.log) {
        options_.log(
            std::format("ulsp: {}; grep's def and refs come from lol's own index", miss.why));
    }
}

void CodeIndex::answered(const std::string& repo) {
    const std::scoped_lock lock(m_);
    pauses_.erase(repo);
}

} // namespace lol::tools
