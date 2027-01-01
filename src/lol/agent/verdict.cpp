#include "lol/agent/verdict.hpp"

#include "lol/agent/evidence.hpp"
#include "lol/agent/files.hpp"
#include "lol/agent/history.hpp"
#include "lol/simd/utf8.hpp"

#include <boost/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <format>
#include <ranges>
#include <set>

namespace lol::agent {

namespace {

constexpr std::string_view kNoGapNamed =
    "The judge found the goal not met but named no gap: re-check every done-when item against a "
    "command run in this session.";

// Its `verdict`: met or not, however it is spelled (`not met`, `NOT_MET`, `unmet`), since asking
// the same model again brings the same spelling. Unset: no verdict object.
std::optional<bool> verdict_in(const boost::json::value& v) {
    const auto* object = v.if_object();
    const auto* verdict = object != nullptr ? object->if_contains("verdict") : nullptr;
    if (verdict == nullptr || !verdict->is_string()) {
        return std::nullopt;
    }
    std::string word;
    for (const char c : verdict->get_string()) {
        if (std::isalpha(static_cast<unsigned char>(c)) != 0) {
            word += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
    }
    if (word == "met") {
        return true;
    }
    return word == "notmet" || word == "unmet" ? std::optional(false) : std::nullopt;
}

// A comma behind the last item is what models leave there most, and says nothing.
boost::json::parse_options lenient() {
    boost::json::parse_options options;
    options.allow_trailing_commas = true;
    return options;
}

// Why the object that holds the verdict in `text` is no JSON: what the parser says, and where it
// gave up. Empty: there is none that looks like one.
std::string broken_verdict(std::string_view text) {
    const auto key = text.find("\"verdict\"");
    std::string why;
    std::size_t furthest = 0; // braces in the prose before it are given up at once
    for (auto open = text.substr(0, key).find('{'); key != text.npos && open < key;) {
        boost::json::stream_parser p({}, lenient());
        boost::system::error_code ec;
        const auto end = open + p.write_some(text.data() + open, text.size() - open, ec);
        if (!ec && p.done()) {
            open = text.find('{', end);
            continue;
        }
        if (end >= furthest) {
            furthest = end;
            const auto rest = first_line(text.substr(simd::utf8_floor(text, end)), 60);
            why = !ec            ? "it is not closed"
                  : rest.empty() ? ec.message()
                                 : std::format("{} at `{}`", ec.message(), rest);
        }
        open = text.find('{', open + 1);
    }
    return why;
}

} // namespace

std::vector<boost::json::value> json_in(std::string_view text) {
    std::vector<boost::json::value> out;
    for (auto open = text.find_first_of("{["); open != std::string_view::npos;) {
        boost::json::stream_parser p({}, lenient());
        boost::system::error_code ec;
        const auto used = p.write_some(text.data() + open, text.size() - open, ec);
        if (ec || !p.done()) {
            open = text.find_first_of("{[", open + 1);
            continue;
        }
        out.push_back(p.release());
        open = text.find_first_of("{[", open + used);
    }
    return out;
}

std::expected<Verdict, std::string> parse_verdict(std::string_view text) {
    // The last top-level verdict object wins (a draft comes first); `met` beside a `not_met` is
    // `not_met`: one doubt is enough.
    std::optional<boost::json::value> found;
    bool doubted = false;
    bool any_json = false;
    for (auto& value : json_in(text)) {
        any_json = any_json || value.is_object();
        if (const auto met = verdict_in(value)) {
            if (!*met || !doubted) {
                doubted = doubted || !*met;
                found = std::move(value);
            }
        }
    }
    if (!found) {
        if (const auto why = broken_verdict(text); !why.empty()) {
            return std::unexpected("the judge's JSON is broken: " + why);
        }
        if (!any_json) {
            return std::unexpected(std::format("no JSON object in the judge's answer: \"{}\"",
                                               first_line(trim(text))));
        }
        return std::unexpected("judge answer has no \"verdict\": \"met\" | \"not_met\"");
    }
    const auto& obj = found->get_object();
    Verdict v;
    v.met = !doubted;
    if (const auto* gaps = obj.if_contains("gaps"); gaps != nullptr && gaps->is_array()) {
        for (const auto& g : gaps->get_array()) {
            if (g.is_string() && !g.get_string().empty()) {
                v.gaps.emplace_back(g.get_string());
            }
        }
    }

    const auto* wait = obj.if_contains("wait");
    if (wait != nullptr && wait->is_bool()) {
        v.wait = !v.met && wait->get_bool();
    }
    const auto* answer = obj.if_contains("answer");
    v.answer = answer != nullptr && answer->is_bool() && answer->get_bool();
    // Missing `progress` leaves the decision to the evidence fingerprint alone. Waiting has no such
    // check: there only what was said counts.
    const auto* progress = obj.if_contains("progress");
    v.progress_said = progress != nullptr && progress->is_bool();
    v.progress = v.progress_said ? progress->get_bool() : !v.wait.value_or(false);
    if (const auto* items = obj.if_contains("items"); items != nullptr && items->is_array()) {
        for (const auto& i : items->get_array()) {
            const auto* o = i.if_object();
            const auto* item = o != nullptr ? o->if_contains("item") : nullptr;
            const auto n = item != nullptr ? item->try_to_number<std::size_t>()
                                           : boost::system::result<std::size_t>(std::size_t{0});
            if (!n || *n == 0) {
                continue;
            }
            if (const auto* call = o->if_contains("call"); call != nullptr) {
                if (const auto seq = call->try_to_number<std::uint64_t>(); seq && *seq > 0) {
                    v.proved.push_back({.item = *n, .call = *seq});
                }
            }
            // Only what the judge says outright: an answer without the field says nothing.
            const auto* asked = o->if_contains("asked");
            if (asked == nullptr) {
                continue;
            }
            const auto* call = o->if_contains("call");
            if (asked->is_null() || (asked->is_string() && trim(asked->get_string()).empty())) {
                v.wishes.push_back(*n);
                continue;
            }
            if (asked->is_string()) {
                v.asked.push_back({.item = *n, .words = std::string(asked->get_string())});
            }
            if (call != nullptr &&
                (call->is_null() || call->try_to_number<std::uint64_t>() == std::uint64_t{0})) {
                v.unproved.push_back(*n);
            }
        }
    }
    if (const auto* proved = obj.if_contains("proved"); proved != nullptr && proved->is_array()) {
        for (const auto& p : proved->get_array()) {
            const auto* o = p.if_object();
            const auto* item = o != nullptr ? o->if_contains("item") : nullptr;
            const auto* call = o != nullptr ? o->if_contains("call") : nullptr;
            if (item == nullptr || call == nullptr) {
                continue;
            }
            const auto seq = call->try_to_number<std::uint64_t>();
            if (!seq || *seq == 0) {
                continue;
            }
            Verdict::Proof proof{.call = *seq};
            if (const auto n = item->try_to_number<std::size_t>(); n && *n > 0) {
                proof.item = *n;
            } else if (item->is_string() && !item->get_string().empty()) {
                proof.text = std::string(item->get_string());
            } else {
                continue;
            }
            v.proved.push_back(std::move(proof));
        }
    }
    if (!v.met && v.gaps.empty()) {
        v.gaps.emplace_back(kNoGapNamed);
    }
    return v;
}

namespace {

// The first `size` bytes of a gap say what owes it: an item of the agent's list, by its number
// (from 1; 0: none), or words in quotes, `users` when they are the user's.
struct Opening {
    std::size_t item = 0;
    std::string_view users{};
    std::size_t size = 0;
};

std::vector<std::string> words_in(std::string_view text) {
    std::vector<std::string> out(1);
    const auto all = folded(text);
    for (std::size_t i = 0; i < all.size(); ++i) {
        const auto u = static_cast<unsigned char>(all[i]);
        if (std::isalnum(u) != 0 || all[i] == '_' || (u >= 0x80 && u != 0xE2)) {
            out.back() += all[i];
            continue;
        }
        i += u == 0xE2 ? 2 : 0; // a dash, a curly quote or another sign of three bytes
        if (!out.back().empty()) {
            out.emplace_back();
        }
    }
    if (out.back().empty()) {
        out.pop_back();
    }
    return out;
}

// Are the words of `said` in `all`, in their order, with a few others between two at most?
bool holds_words(const std::vector<std::string>& all, std::string_view said) {
    constexpr std::ptrdiff_t kBetween = 3;
    const auto want = words_in(said);
    if (want.empty()) {
        return false;
    }
    for (auto from = std::ranges::find(all, want.front()); from != all.end();
         from = std::find(from + 1, all.end(), want.front())) {
        auto at = from;
        const bool found = std::ranges::all_of(want | std::views::drop(1), [&](const auto& word) {
            const auto end = at + std::min(kBetween + 2, all.end() - at);
            const auto next = std::find(at + 1, end, word);
            at = next == end ? at : next;
            return next != end;
        });
        if (found) {
            return true;
        }
    }
    return false;
}

// `gap` folded, as `items` are; `goal`: its words.
Opening opening_of(std::string_view gap,
                   const std::vector<std::string>& goal,
                   const std::vector<std::string>& items) {
    constexpr std::string_view kItem = "item ";
    if (gap.starts_with(kItem)) {
        Opening out{.size = kItem.size()};
        const auto* const from = gap.data() + kItem.size();
        const auto read = std::from_chars(from, gap.data() + gap.size(), out.item);
        out.size += static_cast<std::size_t>(read.ptr - from);
        return out;
    }
    const auto close = gap.starts_with('"') ? gap.find('"', 1) : gap.npos;
    if (close == gap.npos || close == 1) {
        return {};
    }
    const auto quoted = gap.substr(1, close - 1);
    if (holds_words(goal, quoted)) {
        return {.users = quoted, .size = close + 1};
    }
    const auto of = std::ranges::find_if(
        items, [quoted](const std::string& item) { return item.contains(quoted); });
    return {.item = of == items.end() ? 0 : static_cast<std::size_t>(of - items.begin()) + 1,
            .size = close + 1};
}

// What a gap says is open. The words of the agent's own list before it promise more than that, and
// the user never saw them.
std::string_view beyond(const Opening& opening, std::string_view gap) {
    const auto from =
        opening.item != 0 ? gap.find_first_not_of(" :,", std::min(opening.size, gap.size())) : 0;
    return from == gap.npos ? gap : gap.substr(from);
}

// A plain request for a look with a browser. One that is to fix something tells of a fault, and a
// word of the goal's is of what the run builds.
bool asks_for_a_look(std::string_view gap, std::string_view goal) {
    using Ask = std::pair<std::string_view, std::string_view>; // the words, and what they are about
    constexpr std::array<Ask, 9> kAsks{Ask{"web look", "web look"},
                                       {"take screenshot", "screenshot"},
                                       {"takes screenshot", "screenshot"},
                                       {"read screenshots", "screenshot"},
                                       {"get browser", "browser"},
                                       {"install browser", "browser"},
                                       {"install chrome", "chrome"},
                                       {"puppeteer script", "puppeteer"},
                                       {"playwright script", "playwright"}};
    const auto words = words_in(gap);
    return !holds_words(words, "fix") && std::ranges::any_of(kAsks, [&](const Ask& ask) {
        return holds_words(words, ask.first) && !goal.contains(ask.second);
    });
}

// A file of the user's that this run changed is owed back, whatever words name it, and whenever.
// Both folded.
bool names_data(std::string_view gap, std::string_view data) {
    return !data.empty() && std::ranges::any_of(gap | std::views::split(' '), [&](auto part) {
        const auto word = trim_chars(std::string_view(part), "()[]{}<>\"'`,:;.");
        return word.size() > 3 && word.find_first_of("./") != word.npos && data.contains(word);
    });
}

// Did this run fail for want of a browser? Playwright then prints the command that gets one on a
// line of its own, in a box, and Puppeteer behind what it could not find. In the name of a test, as
// a list of failed ones has it, the command says nothing of the reason.
bool lacks_browser(const CommandRecord& run) {
    constexpr std::array<std::string_view, 9> kRunners{
        "npx", "bunx", "yarn", "pnpm", "exec", "dlx", "sudo", "python", "-m"};
    const auto is_command = [&](auto part) {
        const auto line = folded(std::string_view(part));
        const auto at = line.find("playwright install");
        return at != line.npos &&
               std::ranges::all_of(std::string_view(line).substr(0, at) | std::views::split(' '),
                                   [&](auto word) {
                                       const auto before = std::string_view(word);
                                       return before.empty() || before == "║" ||
                                              std::ranges::contains(kRunners, before);
                                   });
    };
    const auto text = folded(run.output);
    return std::ranges::any_of(run.output | std::views::split('\n'), is_command) ||
           (text.contains("could not find ") && text.contains("puppeteer browsers install"));
}

// A check that failed on what the run had changed: by the `#n` of a run of its line, whoever's, as
// one gap too many costs a round and one too few ends a run on a red check; or in backticks, as
// `make` is also a word: the whole line, or the check alone. Not one that is red for want of a
// browser where there is none: no round makes it green. `gap` folded.
bool names_broken_check(std::string_view gap, const Evidence& evidence) {
    const auto quoted = [gap](std::string_view command) {
        return gap.contains(std::format("`{}`", folded(command)));
    };
    const auto numbered = [gap](const CommandRecord& call) {
        const auto number = std::format("#{}", call.seq);
        return std::ranges::any_of(gap | std::views::split(' '), [&number](auto part) {
            return trim_chars(std::string_view(part), "()[]\"'`,:;.") == number;
        });
    };
    return std::ranges::any_of(evidence.checks, [&](const CheckFact& check) {
        if (check.broken.empty()) { // the exit of its call may be another's: `make test | tail`
            return false;
        }
        const auto line = shown_call("bash", check.command);
        const auto any_run = [&](const auto& is) {
            return std::ranges::any_of(evidence.commands, [&](const CommandRecord& call) {
                return call.tool.starts_with("bash") && call.command == line && is(call);
            });
        };
        const auto own_lacks_browser = [&check](const CommandRecord& call) {
            return CallRef{.agent = call.agent, .id = call.id} == check.call && lacks_browser(call);
        };
        // Of two checks on the line the output does not say which one lacks it.
        if (evidence.no_browser && check.broken.size() == 1 && any_run(own_lacks_browser)) {
            return false;
        }
        return quoted(line) || std::ranges::any_of(check.broken, quoted) || any_run(numbered);
    });
}

} // namespace

Verdict without_wishes(Verdict verdict,
                       std::string_view goal,
                       const std::vector<std::string>& done_when,
                       const Evidence& evidence) {
    if (verdict.met || verdict.gaps.empty()) {
        return verdict;
    }
    std::vector<std::string> items;
    for (const auto& item : done_when) {
        items.push_back(folded(item));
    }
    std::set<std::size_t> of_user;
    bool copies = false; // the user's words as they stand; put nearly so, they count as well
    const auto goal_says = words_of(goal);
    const auto goal_in_order = words_in(goal);
    for (const auto& [item, words] : verdict.asked) {
        const bool copied = holds_words(goal_in_order, words);
        copies = copies || copied;
        if (copied || said_in(words_of(words), goal_says) >= 70) {
            of_user.insert(item);
        }
    }

    // Whatever the judge copies under `asked`, a fault may hang on the gap: it goes back once
    // (`round 2: <gap>`). Named again it is not worth another round, unless the user's words ask
    // for it; a judge that never copies those does not tell. Below, two kinds go at once: what the
    // judge itself calls a wish, and a look for which there is no browser. A check the run broke is
    // none of these, also where a gap asks for a look beside it.
    // Read once, not for each gap: a run of days has sent hundreds back.
    struct Sent {
        std::size_t item = 0;
        std::set<std::string> words{};
    };

    std::vector<Sent> before;
    for (const std::string_view sent : evidence.sent_back) {
        const auto text = folded(sent.substr(std::min(sent.find(": ") + 2, sent.size())));
        before.push_back(
            {.item = opening_of(text, goal_in_order, items).item, .words = words_of(text)});
    }
    const auto heard = [&](const Opening& opening, std::string_view gap) {
        if (!copies || !opening.users.empty() || of_user.contains(opening.item)) {
            return false;
        }
        const auto words = words_of(gap);
        return std::ranges::any_of(before, [&](const Sent& sent) {
            return opening.item != 0 ? sent.item == opening.item : said_in(words, sent.words) >= 60;
        });
    };
    std::set<std::size_t> let_go;
    const auto drop = [&](const Opening& opening, std::string_view what) {
        let_go.insert(opening.item);
        for (const auto& [item, words] : verdict.asked) { // the same words, by the item's number
            if (holds_words(words_in(words), opening.users) ||
                holds_words(words_in(opening.users), words)) {
                let_go.insert(item);
            }
        }
        // Nobody asked for the item, and the judge names the call that proves it: nothing is open.
        if (!std::ranges::contains(verdict.wishes, opening.item) ||
            !std::ranges::contains(verdict.proved, opening.item, &Verdict::Proof::item)) {
            verdict.dropped.push_back({.item = opening.item > 0 && opening.item <= done_when.size()
                                                   ? done_when[opening.item - 1]
                                                   : std::string{},
                                       .what = std::string(what)});
        }
    };
    std::vector<std::string> owed;
    const auto goal_words = folded(goal);
    const auto data = folded(evidence.data);
    for (auto& gap : verdict.gaps) {
        const auto text = folded(gap);
        const auto opening = opening_of(text, goal_in_order, items);
        const bool wish = std::ranges::contains(verdict.wishes, opening.item);
        const bool look = evidence.no_browser &&
                          asks_for_a_look(std::string_view(text).substr(opening.size), goal_words);
        const bool goes = gap != kNoGapNamed && (look || wish || heard(opening, text)) &&
                          !names_data(text, data) && !names_broken_check(text, evidence);
        if (goes) {
            drop(opening, beyond(opening, gap));
        } else {
            owed.push_back(std::move(gap));
        }
    }
    // The judge named nothing that is owed, and beside it says that something the user asked for
    // has no proof: that is what is open.
    verdict.gaps = std::move(owed);
    if (verdict.gaps.empty()) {
        for (const auto item : verdict.unproved) {
            if (let_go.contains(item)) {
                continue;
            }
            auto gap = std::format("item {}: no call proves it", item);
            if (const Opening opening{.item = item}; heard(opening, gap)) {
                drop(opening, item <= done_when.size() ? done_when[item - 1] : gap);
            } else {
                verdict.gaps.push_back(std::move(gap));
            }
        }
        verdict.met = verdict.gaps.empty() && !verdict.wait.value_or(false);
    }
    return verdict;
}

void keep_open(std::vector<LeftOpen>& open,
               const Verdict& verdict,
               const std::vector<std::string>& done_when) {
    for (const auto& proof : verdict.proved) {
        const auto& item = proof.item > 0 && proof.item <= done_when.size()
                               ? done_when[proof.item - 1]
                               : proof.text;
        std::erase_if(open, [&](const LeftOpen& one) { return !item.empty() && one.item == item; });
    }
    for (const auto& gap : verdict.dropped) {
        const auto words = words_of(gap.what);
        if (std::ranges::none_of(open, [&](const LeftOpen& before) { // the same, of another round
                return said_in(words, words_of(before.what)) >= 60;
            })) {
            open.push_back(gap);
        }
    }
}

std::string left_open(const std::vector<LeftOpen>& open) {
    std::string out;
    for (const auto& gap : open) {
        out += "\nLeft open:";
        for (const auto part : std::views::split(first_line(gap.what, 300), ' ')) {
            const std::string_view word(part);
            const auto at = word.find('#'); // `(#31)`: a call of the run, which the user never saw
            if (at == word.npos || at + 1 >= word.size() ||
                std::isdigit(static_cast<unsigned char>(word[at + 1])) == 0) {
                out += std::format(" {}", word);
            }
        }
    }
    return out.empty() ? out : "\n" + out;
}

} // namespace lol::agent
