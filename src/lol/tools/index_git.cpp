#include "lol/tools/index_git.hpp"

#include "lol/tools/fs.hpp"
#include "lol/tools/lru.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/state.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <expected>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <utility>

namespace lol::tools::gitq {

namespace {

namespace asio = boost::asio;

constexpr std::chrono::milliseconds kGitDeadline{30'000};
// ls-files of a big monorepo (a million paths) stays under this; past it the list is partial and
// the caller is told nothing (treated as outside a repo: the walk's own rules).
constexpr std::size_t kListCap = 256UZ * 1024 * 1024;

// NUL-separated fields, the last one possibly unterminated.
template <class Each>
void fields(std::string_view text, Each each) {
    while (!text.empty()) {
        const auto nul = text.find('\0');
        each(text.substr(0, nul));
        text = nul == std::string_view::npos ? std::string_view{} : text.substr(nul + 1);
    }
}

std::string_view first_line(std::string_view text) {
    const auto nl = text.find('\n');
    return nl == std::string_view::npos ? text : text.substr(0, nl);
}

void sort_unique(std::vector<std::string>& v) {
    std::ranges::sort(v);
    const auto dup = std::ranges::unique(v);
    v.erase(dup.begin(), dup.end());
}

constexpr std::string_view kLetIn = "git config --global --add safe.directory ";

// Outside a repo, or with no git at all: nullopt, and the caller uses the walk's own rules. Any
// other failure (a timeout, a list past kListCap, a broken repo) is an error the caller reports:
// never mistaken for "not a repo", which would silently search the wrong file set.
asio::awaitable<std::expected<std::optional<std::string>, std::string>>
git(std::vector<std::string> args,
    const std::filesystem::path& dir,
    const Ctx& ctx,
    std::string input = {}) {
    const std::string sub = args.empty() ? std::string() : args.front(); // for the error
    std::vector<std::string> argv{"git", "-c", "core.quotePath=false"};
    std::ranges::move(args, std::back_inserter(argv));
    auto env = child_environment({.strip = ctx.services.secret_env, .set = {"LC_ALL=C"}});
    env.emplace_back("GIT_OPTIONAL_LOCKS=0"); // read-only: never take index.lock
    SpawnSpec spec{
        .argv = std::move(argv),
        .cwd = dir,
        .env = std::move(env),
        .stdin_pipe = !input.empty(),
        .hooks = {.on_spawn = ctx.services.on_spawn, .on_exit = ctx.services.on_exit},
    };
    auto run = co_await run_command(
        std::move(spec), ctx.services.known(), kListCap, kGitDeadline, std::move(input));
    if (!run) {
        if (run.error().ends_with("command not found on PATH")) {
            co_return std::nullopt;
        }
        co_return std::unexpected(std::format("git {}: {}", sub, run.error()));
    }
    if (run->exit_code == 128 && run->err.contains("not a git repository")) {
        co_return std::nullopt;
    }
    // Its words are looked for as they came: a key may be a part of them, and then of the command.
    if (const auto let_in = safe_directory_command(run->err.shown());
        run->exit_code == 128 && (let_in || run->err.contains("dubious ownership"))) {
        // A checkout another user owns (a mount in a container): git refuses it, the walk still
        // honours .gitignore. Said, with git's own fix, never an error that stops the search.
        ctx.agent.reminders->push(std::format(
            "git refuses {} (\"dubious ownership\": another user owns it), so it was searched "
            "without git; .gitignore still applied. To let git in: {}",
            dir.string(),
            let_in.value_or(std::format("{}{}", kLetIn, dir.string()))));
        co_return std::nullopt;
    }
    if (run->exit_code != 0) {
        co_return std::unexpected(
            std::format("git {} exited {}: {}", sub, run->exit_code, first_line(run->err.shown())));
    }
    if (run->truncated) {
        co_return std::unexpected(std::format(
            "git {}: output past {} MiB, the list would be partial", sub, kListCap >> 20U));
    }
    co_return std::optional<std::string>(std::move(run->out));
}

} // namespace

std::optional<std::string> safe_directory_command(std::string_view said) {
    const auto at = said.find(kLetIn);
    return at == std::string_view::npos ? std::nullopt
                                        : std::optional<std::string>{first_line(said.substr(at))};
}

search::Tracked parse_tracked(std::string_view ls_files_z) {
    search::Tracked out;
    fields(ls_files_z, [&](std::string_view path) {
        if (path.empty()) {
            return;
        }
        // every prunable component on the way names a tracked directory
        for (std::size_t start = 0;;) {
            const auto slash = path.find('/', start);
            if (slash == std::string_view::npos) {
                if (search::prunable_file(path.substr(start))) {
                    out.files.emplace_back(path);
                }
                break;
            }
            if (search::prunable_name(path.substr(start, slash - start))) {
                out.dirs.emplace_back(path.substr(0, slash));
            }
            start = slash + 1;
        }
    });
    sort_unique(out.dirs);
    sort_unique(out.files);
    return out;
}

std::vector<std::string> parse_generated(std::string_view check_attr_z) {
    // path NUL attribute NUL value NUL, repeated
    std::vector<std::string> out;
    std::array<std::string_view, 3> row{};
    std::size_t at = 0;
    fields(check_attr_z, [&](std::string_view f) {
        row.at(at++) = f;
        if (at < row.size()) {
            return;
        }
        at = 0;
        if (row[2] == "set" || row[2] == "true") {
            out.emplace_back(row[0]);
        }
    });
    sort_unique(out);
    return out;
}

namespace {

// An answer, and the files it was read from as they were then. A `.gitattributes` inside a vendored
// directory that git does not know yet is none of them: it counts once it is added.
struct Answer {
    std::vector<std::pair<std::filesystem::path, std::optional<FileStamp>>> read_from;
    search::Tracked tracked;

    [[nodiscard]] bool holds() const {
        return std::ranges::all_of(
            read_from, [](const auto& file) { return stamp_of(file.first) == file.second; });
    }
};

// The last answers, each good while what it was read from has not changed: git reads all of the
// index to answer, a third of a second of every search in a repository of 200,000 files.
class Answers {
public:
    std::shared_ptr<const Answer> find(const std::filesystem::path& root) {
        const std::scoped_lock lock(m_);
        const auto* const last = answers_.touch(root.native());
        return last != nullptr ? *last : nullptr;
    }

    void keep(const std::filesystem::path& root, std::shared_ptr<const Answer> answer) {
        const std::scoped_lock lock(m_);
        answers_.put(root.native(), std::move(answer));
    }

private:
    std::mutex m_;
    Lru<std::shared_ptr<const Answer>> answers_{64};
};

Answers& answers() {
    static Answers all;
    return all;
}

// What is asked about: a directory or a file that goes when git calls all of its files generated.
struct Probe {
    std::string_view target;
    std::span<const std::string_view> files;
};

// The `.gitattributes` that decide on `probes`, whether they are there or not: in each directory
// from the top of the checkout down to a target, and those that git tracks below one.
std::vector<std::filesystem::path> deciding(const std::vector<Probe>& probes,
                                            const std::filesystem::path& root,
                                            const std::filesystem::path& top) {
    constexpr std::string_view kName = ".gitattributes";
    std::vector<std::string> below;
    for (const auto& probe : probes) {
        const auto first = probe.files.front(); // in the target, or the target itself
        for (auto slash = first.find('/'); slash <= probe.target.size();
             slash = first.find('/', slash + 1)) {
            below.push_back(std::format("{}/{}", first.substr(0, slash), kName));
        }
        for (const auto file : probe.files) {
            if (file.substr(file.rfind('/') + 1) == kName) {
                below.emplace_back(file);
            }
        }
    }
    sort_unique(below);
    std::vector<std::filesystem::path> out;
    for (auto dir = root; dir != top; dir = dir.parent_path()) {
        out.push_back(dir / kName);
    }
    out.push_back(top / kName);
    for (const auto& file : below) {
        out.push_back(root / file);
    }
    return out;
}

} // namespace

asio::awaitable<std::expected<std::shared_ptr<const search::Tracked>, std::string>>
tracked_prunables(std::filesystem::path root, const Ctx& ctx) {
    const auto top = search::enclosing_repo(root);
    if (top.empty()) {
        co_return nullptr; // outside a repo, and no git asked
    }
    if (const auto last = answers().find(root); last && last->holds()) {
        co_return std::shared_ptr<const search::Tracked>(last, &last->tracked);
    }
    auto answer = std::make_shared<Answer>();
    const auto read_from = [&answer](std::filesystem::path file) { // before git reads it
        auto stamp = stamp_of(file);
        answer->read_from.emplace_back(std::move(file), stamp);
    };
    read_from(search::git_dir(top) / "index");
    std::vector<std::string> args{"ls-files", "-z", "--"};
    for (const auto name : search::prunable_names()) {
        args.push_back(std::format(":(glob)**/{}/**", name));
    }
    args.emplace_back(":(glob)**/*.min.js");
    auto got = co_await git(std::move(args), root, ctx);
    if (!got) {
        co_return std::unexpected(std::move(got.error()));
    }
    const std::optional<std::string> listed = std::move(*got);
    if (!listed) {
        co_return nullptr; // outside a repo
    }
    auto& tracked = answer->tracked;
    tracked = parse_tracked(*listed);
    // Tracked but generated (vendored code, bundles): pruned all the same. A vendor dir goes only
    // when every tracked file below it is marked: one handwritten file keeps the whole dir in
    // the search. All are asked in one check-attr; `paths` is sorted, so each dir's files are one
    // range found by binary search.
    std::vector<std::string_view> paths;
    fields(*listed, [&](std::string_view path) { paths.push_back(path); });
    std::ranges::sort(paths);
    std::vector<Probe> probes;
    for (const auto& d : tracked.dirs) {
        const auto name = std::string_view(d).substr(d.rfind('/') + 1);
        if (name != "vendor" && name != "third_party") {
            continue;
        }
        const auto below = d + "/";
        const auto first = std::ranges::lower_bound(paths, std::string_view(below));
        const auto last = std::find_if(
            first, paths.end(), [&](std::string_view p) { return !p.starts_with(below); });
        if (first != last) {
            probes.push_back(Probe{.target = d, .files = std::span(first, last)});
        }
    }
    for (const auto& f : tracked.files) {
        const auto at = std::ranges::lower_bound(paths, std::string_view(f));
        if (at != paths.end() && *at == f) {
            probes.push_back(Probe{.target = f, .files = std::span(at, at + 1)});
        }
    }
    std::string ask;
    for (const auto& probe : probes) {
        for (const auto file : probe.files) {
            ask += file;
            ask += '\0';
        }
    }
    if (!ask.empty()) {
        std::ranges::for_each(deciding(probes, root, top), read_from);
        std::vector<std::string> check{
            "check-attr", "-z", "--stdin", "linguist-generated", "linguist-vendored"};
        auto attrs = co_await git(std::move(check), root, ctx, std::move(ask));
        if (!attrs) {
            co_return std::unexpected(std::move(attrs.error()));
        }
        if (const std::optional<std::string> marked = std::move(*attrs); marked) {
            const auto generated = parse_generated(*marked);
            std::vector<std::string> gone;
            for (const auto& probe : probes) {
                if (std::ranges::all_of(probe.files, [&](std::string_view file) {
                        return std::ranges::binary_search(generated, file);
                    })) {
                    gone.emplace_back(probe.target); // copied: target views into the lists below
                }
            }
            std::ranges::sort(gone);
            const auto goes = [&gone](const std::string& path) {
                return std::ranges::binary_search(gone, path);
            };
            std::erase_if(tracked.dirs, goes);
            std::erase_if(tracked.files, goes);
        }
    }
    answers().keep(root, answer);
    co_return std::shared_ptr<const search::Tracked>(answer, &answer->tracked);
}

asio::awaitable<std::expected<std::vector<std::string>, std::string>>
tracked_ignored(std::filesystem::path root, const Ctx& ctx) {
    std::vector<std::string> out;
    if (search::enclosing_repo(root).empty()) {
        co_return out;
    }
    std::vector<std::string> args{"ls-files", "-z", "--cached", "--ignored", "--exclude-standard"};
    auto listed = co_await git(std::move(args), root, ctx);
    if (!listed) {
        co_return std::unexpected(std::move(listed.error()));
    }
    fields(listed->value_or(std::string()), [&](std::string_view path) {
        std::error_code ec;
        if (std::filesystem::exists(root / path, ec) && !search::in_lol_state(root / path)) {
            out.emplace_back(path);
        }
    });
    sort_unique(out); // a path in conflict is listed once a side
    co_return out;
}

asio::awaitable<std::expected<std::optional<std::string>, std::string>>
working_files(std::filesystem::path root, std::string below, std::string skip, const Ctx& ctx) {
    std::vector<std::string> args{"ls-files",
                                  "-z",
                                  "--cached",
                                  "--others",
                                  "--exclude-standard",
                                  "--",
                                  ":(top,literal)" + below};
    if (!skip.empty()) {
        args.push_back(":(top,literal,exclude)" + skip);
    }
    co_return co_await git(std::move(args), root, ctx);
}

asio::awaitable<std::expected<std::optional<std::filesystem::path>, std::string>>
toplevel(std::filesystem::path dir, const Ctx& ctx) {
    std::vector<std::string> args{"rev-parse", "--show-toplevel"};
    auto got = co_await git(std::move(args), dir, ctx);
    if (!got) {
        co_return std::unexpected(std::move(got.error()));
    }
    const std::optional<std::string> out = std::move(*got);
    if (!out) {
        co_return std::nullopt;
    }
    std::string_view top = *out;
    while (top.ends_with('\n') || top.ends_with('\r')) {
        top.remove_suffix(1);
    }
    if (top.empty()) { // inside .git itself: no work tree
        co_return std::nullopt;
    }
    co_return std::optional<std::filesystem::path>(std::filesystem::path(top));
}

} // namespace lol::tools::gitq
