#include "lol/app/shell_prs.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/value.hpp>

#include <algorithm>
#include <cctype>
#include <format>
#include <iterator>
#include <ranges>
#include <utility>

namespace lol::app {

namespace json = boost::json;

namespace {

using Did = PrAct::Did;

constexpr std::size_t kNumbersAsked = 50;
// A merge that an earlier lol left to the shell, in a run that goes on: nobody has looked since.
constexpr std::string_view kAsked = "asked to merge";

std::string lowered(std::string_view text) {
    std::string out(text);
    std::ranges::transform(
        out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

// GitHub's clock and this one differ by a little.
std::string github_time(ShellPrs::Time at, std::chrono::seconds slack) {
    return std::format("{:%FT%TZ}", std::chrono::floor<std::chrono::seconds>(at) + slack);
}

struct Seen {
    int number = 0;
    std::string state{}; // open | merged | closed
    std::string head_sha{};
    std::string url{};
    std::string opened_at{}; // empty: not by this login
    std::string merged_at{};

    bool operator==(const Seen&) const = default;
};

struct Answer {
    std::string repo{};
    std::vector<Seen> named{};
    std::vector<Seen> newest{}; // the last ones opened, whoever did it
};

std::string text_at(const json::value& v, std::string_view pointer) {
    boost::system::error_code none;
    const auto* const found = v.find_pointer(pointer, none);
    return found != nullptr && found->is_string() ? std::string{found->get_string()}
                                                  : std::string{};
}

std::optional<Seen> seen_in(const json::value& pr, const std::string& me) {
    boost::system::error_code none;
    const auto* const number = pr.find_pointer("/number", none);
    const int n = number != nullptr ? number->to_number<int>(none) : 0;
    if (n <= 0) {
        return std::nullopt;
    }
    return Seen{.number = n,
                .state = lowered(text_at(pr, "/state")),
                .head_sha = text_at(pr, "/headRefOid"),
                .url = text_at(pr, "/url"),
                .opened_at = text_at(pr, "/author/login") == me ? text_at(pr, "/createdAt") : "",
                .merged_at = text_at(pr, "/mergedAt")};
}

std::optional<Answer> answer_in(std::string_view text) {
    boost::system::error_code failed;
    const auto all = json::parse(text, failed);
    if (failed) {
        return std::nullopt;
    }
    const auto* const repo = all.find_pointer("/data/repository", failed);
    Answer out{.repo = text_at(all, "/data/repository/nameWithOwner")};
    if (repo == nullptr || !repo->is_object() || out.repo.empty()) {
        return std::nullopt;
    }
    const auto me = text_at(all, "/data/viewer/login");
    for (const auto& [_, value] : repo->get_object()) {
        if (auto one = seen_in(value, me)) {
            out.named.push_back(std::move(*one));
            continue;
        }
        const auto* const nodes =
            value.is_object() ? value.get_object().if_contains("nodes") : nullptr;
        if (nodes == nullptr || !nodes->is_array()) {
            continue;
        }
        for (const auto& node : nodes->get_array()) {
            if (auto one = seen_in(node, me)) {
                out.newest.push_back(std::move(*one));
            }
        }
    }
    return out;
}

agent::PrEntry entry_of(const Seen& pr) {
    return {.number = pr.number,
            .head_sha = pr.head_sha,
            .state = pr.state,
            .merged_at = pr.merged_at,
            .url = pr.url};
}

} // namespace

std::string ShellPrs::Question::command() const {
    std::string named;
    for (const int n : numbers | std::views::take(kNumbersAsked)) {
        named += std::format(" p{0}: pullRequest(number: {0}) {{ ...pr }}", n);
    }
    // gh fills {owner} and {repo} from GH_REPO, or from the checkout's remote.
    return std::format(
        "command -v gh >/dev/null 2>&1 || exit 127; {}gh api graphql -F owner='{{owner}}' -F "
        "name='{{repo}}' -f query='query($owner: String!, $name: String!) {{ viewer {{ login }} "
        "repository(owner: $owner, name: $name) {{ nameWithOwner{} opened: pullRequests(first: 50, "
        "orderBy: {{field: CREATED_AT, direction: DESC}}) {{ nodes {{ ...pr }} }} }} }} "
        "fragment pr on PullRequest {{ number state url createdAt mergedAt headRefOid author {{ "
        "login }} }}' 2>/dev/null",
        repo.empty() ? std::string{} : std::format("GH_REPO='{}' ", repo),
        named);
}

void ShellPrs::begin(std::vector<OtherPr> others, std::vector<std::string> unknown) {
    others_ = std::move(others);
    before_ = std::move(unknown);
    open_.clear();
    told_.clear();
}

bool ShellPrs::is_home(std::string_view repo) const {
    return !home_.empty() && lowered(repo) == lowered(home_); // GitHub's names have no case
}

std::vector<OtherPr>::iterator ShellPrs::find(const OtherPr& pr) {
    return std::ranges::find_if(others_, [&pr](const OtherPr& known) {
        return known.number == pr.number && lowered(known.repo) == lowered(pr.repo);
    });
}

void ShellPrs::keep(OtherPr pr) {
    const auto it = find(pr);
    if (it == others_.end()) {
        others_.push_back(std::move(pr));
        return;
    }
    it->state = pr.state;
    it->url = pr.url.empty() ? it->url : std::move(pr.url);
}

std::optional<agent::PrEntry>
ShellPrs::note(PrAct act, const std::string& elsewhere, Time from, Time to) {
    using namespace std::chrono_literals;
    const bool home = is_home(act.repo) || (elsewhere.empty() && !act.named);
    const bool told = act.sure && act.number > 0;
    if (home && told && !act.repo.empty()) {
        home_ = act.repo;
    }
    if (told && act.did == Did::opened) {
        told_.push_back({.act = act, .dir = elsewhere});
    }
    const std::string state{act.did == Did::merged ? "merged" : "open"};
    if (home && told) {
        return agent::PrEntry{.number = act.number,
                              .base = std::move(act.base),
                              .head_sha = std::move(act.head_sha),
                              .state = state,
                              .url = std::move(act.url)};
    }
    if (told) {
        keep({.repo = act.repo.empty() ? elsewhere : act.repo,
              .number = act.number,
              .state = state,
              .url = act.url});
    } else {
        open_.push_back({.act = std::move(act),
                         .dir = elsewhere,
                         .from = github_time(from, -10s),
                         .to = github_time(to, 10s)});
    }
    return std::nullopt;
}

void ShellPrs::read(OtherPr now) {
    if (find(now) != others_.end()) {
        keep(std::move(now));
    }
}

namespace {

// Whom to ask about an act: its repo when the line names it, else the checkout it ran in.
ShellPrs::Question asks_of(const PrAct& act, const std::string& dir) {
    return act.named || !act.repo.empty() ? ShellPrs::Question{.repo = act.repo}
                                          : ShellPrs::Question{.dir = dir};
}

// Not about what only the shell knows (`$REPO`, `cd "$DIR"`), nor another host than github.com,
// which gh reads no login for from here.
bool can_ask(const PrAct& act, const ShellPrs::Question& question) {
    return question.repo.empty()
               ? !act.named && (question.dir.empty() ||
                                (question.dir.starts_with('/') && !question.dir.contains('$')))
               : std::ranges::count(question.repo, '/') == 1;
}

} // namespace

std::vector<ShellPrs::Question> ShellPrs::questions(std::span<const agent::PrEntry> own) const {
    std::vector<Question> out;
    const auto about = [&out](const Question& which) -> Question& {
        const auto it = std::ranges::find_if(out, [&which](const Question& q) {
            return lowered(q.repo) == lowered(which.repo) && q.dir == which.dir;
        });
        return it != out.end() ? *it : out.emplace_back(which);
    };
    // The checkout's own repo first: by its name the others are told apart from it.
    const bool other_named = home_.empty() && std::ranges::any_of(open_, [](const Open& o) {
                                 return !o.act.repo.empty();
                             });
    if (other_named) {
        about({});
    }
    for (const auto& pr : own) {
        if (pr.state == kAsked || (user_merged_ && pr.state == "open")) {
            about({}).numbers.push_back(pr.number);
        }
    }
    for (const auto& pr : others_) {
        if (const Question which{.repo = pr.repo};
            user_merged_ && pr.state == "open" && !pr.repo.starts_with('/') && can_ask({}, which)) {
            about(which).numbers.push_back(pr.number);
        }
    }
    for (const auto& o : open_) {
        auto which = asks_of(o.act, o.dir);
        if (!can_ask(o.act, which)) {
            continue;
        }
        if (is_home(which.repo)) {
            which = {};
        }
        about(which);
    }
    return out;
}

std::vector<agent::PrEntry> ShellPrs::answered(const Question& question, std::string_view answer) {
    std::vector<agent::PrEntry> out;
    const auto told = answer_in(answer);
    if (!told) {
        return out;
    }
    user_merged_ = false;
    for (const auto& pr : told->named) {
        read({.repo = told->repo, .number = pr.number, .state = pr.state, .url = pr.url});
    }
    const bool asked_home = question.repo.empty() && question.dir.empty();
    if (asked_home) {
        home_ = told->repo;
        std::ranges::transform(told->named, std::back_inserter(out), entry_of);
    }
    const bool home = is_home(told->repo);
    const auto here = [&](const Open& o) {
        const auto which = asks_of(o.act, o.dir);
        return lowered(which.repo) == lowered(told->repo) ||
               (which.repo == question.repo && which.dir == question.dir) ||
               (home && which.repo.empty() && which.dir.empty());
    };
    // The PRs a line may have opened: what this login opened while it ran, less what other lines
    // are known for.
    const auto fits = [&](const Open& o) {
        std::vector<Seen> found;
        if (here(o)) {
            std::ranges::copy_if(told->newest, std::back_inserter(found), [&](const Seen& pr) {
                return !pr.opened_at.empty() && pr.opened_at >= o.from && pr.opened_at <= o.to &&
                       std::ranges::none_of(told_, [&](const Open& known) {
                           return known.act.number == pr.number && here(known);
                       });
            });
        }
        return found;
    };
    // PRs that fit as many lines as they are: theirs. Of more than that one is another lol's, with
    // the same login, and nobody can tell which.
    const auto settled = [&](const Open& o) {
        const auto prs = fits(o);
        const auto lines =
            std::ranges::count_if(open_, [&](const Open& other) { return fits(other) == prs; });
        return !prs.empty() && std::cmp_greater_equal(lines, prs.size());
    };
    for (auto it = std::ranges::find_if(open_, settled); it != open_.end();
         it = std::ranges::find_if(open_, settled)) {
        const auto prs = fits(*it);
        std::erase_if(open_, [&](const Open& o) { return fits(o) == prs; });
        for (const auto& pr : prs) {
            if (home) {
                out.push_back(entry_of(pr));
            } else {
                keep({.repo = told->repo, .number = pr.number, .state = pr.state, .url = pr.url});
            }
            told_.push_back({.act = {.number = pr.number, .repo = told->repo}});
        }
    }
    return out;
}

std::vector<std::string> ShellPrs::unknown() const {
    auto out = before_;
    for (const auto& o : open_) {
        auto row = std::format("{}: {}",
                               o.act.sure ? "which PR was opened" : "whether a PR was opened",
                               o.act.command);
        if (!std::ranges::contains(out, row)) {
            out.push_back(std::move(row));
        }
    }
    return out;
}

} // namespace lol::app
