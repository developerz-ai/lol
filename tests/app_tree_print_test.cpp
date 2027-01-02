// What the files of a checkout hold: real git, in repositories of the test's own.
#include "lol/app/run_facts.hpp"
#include "lol/app/toolbox.hpp"
#include "lol/app/tree_print.hpp"
#include "lol/config/scrub.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/process.hpp"

#include "support/app_fakes.hpp"
#include "support/process_state.hpp"
#include "support/tools_fakes.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

using namespace lol::app;
using namespace std::chrono_literals;
using lol::app::test::write_file;

namespace fs = std::filesystem;

namespace {

constexpr std::uintmax_t kMiB{1024ULL * 1024};

Patience patient() {
    return {.until = std::chrono::steady_clock::now() + 1min};
}

struct Repo {
    test::TempDir dir;
    test::GitRunner run{dir.path()};
    fs::path root = test::make_repo(run, dir.path(), false);
    GitTrees trees{dir / "store"};

    Repo() {
        write("a.txt", "one\n");
        write("b.txt", "two\n");
        commit("files");
    }

    void write(std::string_view path, std::string_view text) const {
        write_file(root / path, text);
    }

    std::string git(std::vector<std::string> args) { return run.git(root, std::move(args)); }

    void commit(const std::string& message) {
        git({"add", "-A"});
        git({"commit", "-q", "-m", message});
    }

    TreePrint read() {
        auto print = trees.read(root, patient());
        INFO((print ? std::string{} : print.error()));
        REQUIRE(print.has_value());
        return *print;
    }

    Files since(const TreePrint& before) {
        const auto changed = trees.changed(before, read(), patient());
        INFO((changed ? std::string{} : changed.error()));
        REQUIRE(changed.has_value());
        return *changed;
    }

    // Every file below the root, `.git` too, with its bytes.
    [[nodiscard]] std::map<std::string, std::string> on_disk() const {
        std::map<std::string, std::string> out;
        for (const auto& entry : fs::recursive_directory_iterator(root)) {
            std::ifstream file(entry.path(), std::ios::binary);
            out[entry.path().string()] = entry.is_regular_file()
                                             ? std::string{std::istreambuf_iterator<char>(file), {}}
                                             : "";
        }
        return out;
    }

    std::string why_not() {
        const auto print = trees.read(root, patient());
        return print ? "it can" : print.error();
    }
};

} // namespace

TEST_CASE("app tree: a file with other content is told, however it was changed", "[app]") {
    Repo r;
    const auto before = r.read();
    CHECK(before.top == fs::canonical(r.root));
    CHECK(r.since(before).empty());
    SECTION("written") {
        r.write("a.txt", "1\n");
        CHECK(r.since(before) == Files{"a.txt"});
        r.write("a.txt", "one\n"); // and taken back
        CHECK(r.since(before).empty());
    }
    SECTION("new, gone, moved, and below a new directory") {
        r.write("sub/new file\n.txt", "x");
        fs::rename(r.root / "b.txt", r.root / "c.txt");
        CHECK(r.since(before) == Files{"b.txt", "c.txt", "sub/new file\n.txt"});
    }
    SECTION("its mode, and a link's target") {
        fs::permissions(r.root / "a.txt", fs::perms::owner_exec, fs::perm_options::add);
        fs::remove(r.root / "b.txt");
        fs::create_symlink("a.txt", r.root / "b.txt");
        CHECK(r.since(before) == Files{"a.txt", "b.txt"});
        const auto linked = r.read();
        fs::remove(r.root / "b.txt");
        fs::create_symlink("README.md", r.root / "b.txt");
        CHECK(r.since(linked) == Files{"b.txt"});
    }
    SECTION("staged, with the disk as it was") {
        r.write("a.txt", "1\n");
        r.git({"add", "a.txt"});
        r.write("a.txt", "one\n");
        CHECK(r.since(before).empty());
    }
    SECTION("not what git ignores, or the agent's notes") {
        write_file(r.root / ".git/info/exclude", "*.log\n");
        r.write("x.log", "x");
        r.write("tmp/notes.md", "x");
        CHECK(r.since(before).empty());
    }
    SECTION("a repository inside it by the commit it is at") {
        r.write("clone/x", "x");
        const auto clone = r.root / "clone";
        r.run.git(clone, {"init", "-q"});
        r.run.git(clone, {"add", "x"});
        r.run.git(clone, {"commit", "-q", "-m", "x"});
        CHECK(r.since(before) == Files{"clone"});
    }
}

TEST_CASE("app tree: a file changed twice before a look and after it is told", "[app]") {
    Repo r;
    r.write("a.txt", "1\n");
    r.write("new.txt", "1\n");
    const auto before = r.read();
    CHECK(r.since(before).empty());
    r.write("a.txt", "2\n"); // as long as before, within the same moment
    r.write("new.txt", "2\n");
    CHECK(r.since(before) == Files{"a.txt", "new.txt"});
}

TEST_CASE("app tree: what is committed holds what it held", "[app]") {
    Repo r;
    const auto clean = r.read();
    r.write("a.txt", "1\n");
    r.write("new.txt", "x\n");
    fs::remove(r.root / "b.txt");
    const auto dirty = r.read();
    r.commit("the same");
    CHECK(r.since(dirty).empty());
    CHECK(r.since(clean) == Files{"a.txt", "b.txt", "new.txt"});
    const auto committed = r.read();
    SECTION("amended, or squashed away under it") {
        r.git({"commit", "-q", "--amend", "-m", "other words"});
        CHECK(r.since(dirty).empty());
        r.git({"reset", "-q", "HEAD~1"}); // the files stay: from committed to not
        CHECK(r.since(committed).empty());
        CHECK(r.since(dirty).empty());
    }
    SECTION("rebased onto what others did") {
        r.git({"checkout", "-q", "-b", "other", "HEAD~1"});
        r.write("theirs.txt", "x");
        r.commit("theirs");
        r.git({"checkout", "-q", "main"});
        r.git({"rebase", "-q", "other"});
        CHECK(r.since(dirty) == Files{"theirs.txt"});
    }
    SECTION("changed again by a later commit") {
        r.write("a.txt", "2\n");
        r.commit("more");
        CHECK(r.since(dirty) == Files{"a.txt"});
        r.git({"revert", "--no-edit", "HEAD"});
        CHECK(r.since(dirty).empty());
    }
}

TEST_CASE("app tree: a repository without a commit yet, then with one", "[app]") {
    Repo r;
    fs::remove_all(r.root / ".git");
    r.git({"init", "-q", "-b", "main"});
    const auto before = r.read();
    r.commit("first");
    CHECK(r.since(before).empty());
    r.write("a.txt", "1\n");
    CHECK(r.since(before) == Files{"a.txt"});
}

TEST_CASE("app tree: a worktree is a checkout of its own, also seen from a directory in it",
          "[app]") {
    Repo r;
    const auto tree = r.root / ".claude/worktrees/x";
    r.git({"worktree", "add", "-q", tree.string()});
    write_file(r.root / ".git/info/exclude", ".claude/worktrees/\n");
    const auto main = r.read();
    const auto before = r.trees.read(tree / "not/there/yet", patient());
    REQUIRE(before.has_value());
    CHECK(before->top == fs::canonical(tree));
    write_file(tree / "a.txt", "1\n"); // from outside it
    const auto after = r.trees.read(tree, patient());
    REQUIRE(after.has_value());
    CHECK(r.trees.changed(*before, *after, patient()).value_or(Files{}) == Files{"a.txt"});
    CHECK(r.since(main).empty());
    r.git({"worktree", "remove", "--force", tree.string()});
    const auto gone = r.trees.read(tree, patient()); // the checkout around it
    REQUIRE(gone.has_value());
    CHECK(r.trees.changed(*before, *gone, patient()).error() ==
          "its checkout was made or removed since");
}

TEST_CASE("app tree: a look writes nothing in the repository, and runs none of its hooks",
          "[app]") {
    Repo r;
    const bool split = GENERATE(false, true); // the index in two files
    r.git({"config", "core.splitIndex", split ? "true" : "false"});
    write_file(r.root / ".git/hooks/post-index-change", "#!/bin/sh\ntouch ran-hook\n");
    fs::permissions(r.root / ".git/hooks/post-index-change", fs::perms::owner_all);
    r.write("mine.sh", "#!/bin/sh\ntouch ran-monitor\n");
    fs::permissions(r.root / "mine.sh", fs::perms::owner_all);
    r.write("new.txt", "x");
    r.write("a.txt", "1\n");
    r.git({"add", "a.txt"});
    fs::remove(r.root / "ran-hook");
    r.git({"config", "core.fsmonitor", (r.root / "mine.sh").string()});
    const auto before = r.on_disk();
    const auto print = r.read();
    CHECK((r.on_disk() == before)); // not printed: hundreds of files
    r.write("new.txt", "y");
    CHECK(r.since(print) == Files{"new.txt"});
    // What it keeps, maybe a .env, is this user's alone.
    CHECK((fs::status(r.dir / "store").permissions() &
           (fs::perms::group_all | fs::perms::others_all)) == fs::perms::none);
}

TEST_CASE("app tree: a file a filter rewrites on its way into git is the same once committed",
          "[app]") {
    Repo r;
    r.write(".gitattributes", "*.txt text eol=crlf\n*.up filter=up\n");
    r.git({"config", "filter.up.clean", "tr a-z A-Z"});
    r.commit("attributes");
    r.write("a.txt", "1\r\n2\n");
    r.write("x.up", "x");
    r.git({"config", "core.safecrlf", "true"}); // it refuses such a file, but not here
    const auto before = r.read();
    r.git({"config", "core.safecrlf", "false"});
    r.commit("in git with other bytes");
    CHECK(r.since(before).empty());
    CHECK(r.trees.committed(before.top, {"a.txt", "x.up", "new.txt"}, patient()) ==
          Files{"a.txt", "x.up"});
}

TEST_CASE("app tree: Git LFS keeps its copies with the look's own, not in the repository",
          "[app]") {
    if (lol::tools::find_program("git-lfs").empty()) {
        SKIP("git-lfs not installed");
    }
    Repo r;
    r.git({"config", "filter.lfs.clean", "git-lfs clean -- %f"});
    r.git({"config", "filter.lfs.process", "git-lfs filter-process"});
    r.git({"config", "filter.lfs.required", "true"});
    r.write(".gitattributes", "*.bin filter=lfs -text\n");
    r.write("first.bin", "Git LFS writes its version into .git/config when it first runs");
    r.commit("attributes");
    r.write("x.bin", "many bytes");
    // Not older than the index: git runs the filter once more when it makes the tree.
    fs::last_write_time(r.root / "x.bin", fs::file_time_type::clock::now() + 1h);
    const auto disk = r.on_disk();
    const auto before = r.read();
    CHECK((r.on_disk() == disk));
    r.commit("the pointer"); // the same id as git's own
    CHECK(r.since(before).empty());
    r.write("x.bin", "other bytes");
    CHECK(r.since(before) == Files{"x.bin"});
    for (const auto& left : fs::directory_iterator(r.dir / "store")) {
        CHECK(left.path().filename() == "objects"); // the pointer is enough to compare
    }
    fs::resize_file(r.root / "x.bin", 210 * kMiB);
    CHECK(r.why_not() == "a file above 100 MB changed");
}

TEST_CASE("app tree: what git was told not to look at is not known", "[app]") {
    const auto* const flag = GENERATE("--assume-unchanged", "--skip-worktree");
    CAPTURE(flag);
    Repo r;
    r.git({"update-index", flag, "a.txt"});
    CHECK(r.why_not() ==
          "git was told not to look at some files here (assume-unchanged or skip-worktree)");
}

TEST_CASE("app tree: a sparse checkout is read like any other", "[app]") {
    Repo r;
    r.write("far/x.txt", "x");
    r.commit("far");
    r.git({"sparse-checkout", "set", "near"});
    REQUIRE_FALSE(fs::exists(r.root / "far/x.txt"));
    const auto before = r.read();
    r.write("a.txt", "1\n");
    CHECK(r.since(before) == Files{"a.txt"});
}

TEST_CASE("app tree: a repository that ignores its tmp/ is read like any other", "[app]") {
    // Seen with git 2.43: `git add` fails on an exclusion that is ignored already, and every check
    // of the run was `unknown`. lol's own /init writes that line.
    const auto* const ignored =
        GENERATE("tmp/\n", "tmp\n", "/tmp\n", "tmp/*\n!tmp/.keep\n", "tmp/x\n", "*.o\n");
    CAPTURE(ignored);
    Repo r;
    r.write(".gitignore", ignored);
    SECTION("made by the run") {
        r.commit("ignored");
    }
    SECTION("there before, one file of it tracked") {
        r.write("tmp/.keep", "");
        r.git({"add", "-f", "tmp/.keep"});
        r.commit("ignored");
    }
    SECTION("a link to somewhere else") {
        fs::create_directory(r.dir / "elsewhere");
        fs::create_directory_symlink(r.dir / "elsewhere", r.root / "tmp");
        r.commit("ignored");
    }
    const auto before = r.read();
    r.write("tmp/lol/notes.txt", "x");
    r.write("tmp/.keep", "y");
    CHECK(r.read() == before); // no copy of any is made, whatever its size
    r.write("a.txt", "1\n");
    CHECK(r.since(before) == Files{"a.txt"});
}

TEST_CASE("app tree: a submodule with changes of its own is not known", "[app]") {
    Repo r;
    test::TempDir other;
    const auto lib = test::make_repo(r.run, other.path(), false);
    r.git({"-c", "protocol.file.allow=always", "submodule", "add", "-q", lib.string(), "lib"});
    r.commit("a submodule");
    // Another time on a file makes `git status` in there write its index anew; a look does not.
    fs::last_write_time(r.root / "lib/README.md", fs::file_time_type::clock::now() - 1h);
    const auto disk = r.on_disk();
    CHECK(r.why_not() == "it can");
    for (const auto& [path, bytes] : r.on_disk()) {
        INFO(path);
        CHECK((disk.contains(path) && disk.at(path) == bytes));
    }
    write_file(r.root / "lib/README.md", "changed\n");
    CHECK(r.why_not() == "a submodule has changes of its own");
}

TEST_CASE("app tree: what changed beside a submodule is not taken for a change of its own",
          "[app]") {
    // Before: any file that still differed after the look was blamed on the submodule, and the
    // agent's own notes are left out of it, so a checkout that tracks some in tmp/ had no print.
    Repo r;
    const auto lib = test::make_repo(r.run, r.dir / "other", false);
    r.git({"-c", "protocol.file.allow=always", "submodule", "add", "-q", lib.string(), "lib"});
    r.write("tmp/notes.md", "one\n");
    r.git({"add", "-f", "tmp/notes.md"});
    r.commit("a submodule, and notes");
    const auto before = r.read();
    r.write("tmp/notes.md", "other\n");
    CHECK(r.since(before).empty());
    r.write("a.txt", "1\n");
    CHECK(r.since(before) == Files{"a.txt"});
}

TEST_CASE("app tree: the print is the tree `git add -A` would write, on a random walk", "[app]") {
    // The look adds what differs by name: a name that it misses, or that git passes over, would
    // make the print an old one.
    Repo r;
    const auto seed = GENERATE(1U, 2U, 3U);
    std::mt19937 dice(seed);
    const auto pick = [&dice](std::size_t n) { return dice() % n; };
    const std::vector<std::string> names{"a.txt",
                                         "b.txt",
                                         "d",
                                         "d/x",
                                         "d/y.c",
                                         "e/f/g",
                                         "-dash",
                                         "[a]*",
                                         ":top",
                                         "sp ace",
                                         "new\nline",
                                         "ünï",
                                         "x.log",
                                         "clone",
                                         "link/in",
                                         "tmp/note"};
    const auto by_git = [&r] {
        const std::vector<std::string> argv{
            "sh",
            "-c",
            "cp -p .git/index .git/copy && export GIT_INDEX_FILE=.git/copy && "
            "git add -A -- . ':(exclude,glob)tm[p]' ':(exclude,glob)tm[p]/**' && git write-tree"};
        const auto ran = run_command(argv, r.root);
        REQUIRE(ran.has_value());
        INFO(ran->err.shown());
        REQUIRE(ran->exit == 0);
        return ran->out.substr(0, ran->out.find('\n'));
    };
    std::string done;
    for (int step = 0; step < 14; ++step) {
        for (auto changes = 1 + pick(3); changes > 0; --changes) {
            const auto& name = names[pick(names.size())];
            const auto at = r.root / name;
            std::error_code ec; // a step that does not fit the files as they are is none
            const auto what = pick(9);
            done += std::format("{} {}; ", what, name);
            switch (what) {
            case 0:
                fs::remove_all(at, ec);
                break;
            case 1:
                fs::rename(at, r.root / names[pick(names.size())], ec);
                break;
            case 2:
                (void)run_command(std::vector<std::string>{"git", "add", "-Af", "--", name},
                                  r.root);
                break;
            case 3:
                (void)run_command(
                    std::vector<std::string>{"git", "rm", "-rq", "--cached", "--", name}, r.root);
                break;
            case 4:
                (void)run_command(std::vector<std::string>{"git", "add", "-N", "--", name}, r.root);
                break;
            case 5:
                fs::permissions(at, fs::perms::owner_exec, fs::perm_options::add, ec);
                break;
            case 6:
                fs::remove_all(r.root / "link", ec);
                fs::create_directory_symlink("d", r.root / "link", ec);
                break;
            case 7:
                r.write(".gitignore", pick(2) == 0 ? "*.log\nd/\n" : "*.txt\n");
                break;
            default:
                fs::remove_all(at, ec);
                fs::create_directories(at.parent_path(), ec);
                std::ofstream(at) << pick(100);
            }
        }
        INFO(done);
        const auto want = by_git(); // names the walk's own copy: no file of the checkout
        CHECK(r.read().tree == want);
    }
}

TEST_CASE("app tree: where git cannot tell, it says why in plain words", "[app]") {
    SECTION("no repository") {
        const test::TempDir dir;
        GitTrees trees{dir / "store"};
        CHECK(trees.read(dir.path(), patient()).error() ==
              "this folder is not in a git repository");
    }
    SECTION("no git") {
        Repo r;
        const auto bin = (r.dir / "bin").string();
        fs::create_directories(bin);
        fs::create_symlink("/bin/sh", bin + "/sh");
        const lol::test::ScopedEnv path{{"PATH", bin.c_str()}};
        CHECK(r.why_not() == "git is not installed");
    }
    SECTION("a file nobody should keep a copy of") {
        Repo r;
        r.write("a.txt", "1\n");
        fs::resize_file(r.root / "a.txt", 210 * kMiB);
        CHECK(r.why_not() == "a file above 100 MB changed");
    }
    SECTION("more new files than anybody should keep copies of") {
        Repo r;
        for (const auto* const name : {"1", "2", "3", "4", "5", "6"}) {
            r.write(name, "");
            fs::resize_file(r.root / name, 90 * kMiB);
        }
        CHECK(r.why_not() == "more than 512 MB of files changed in this session");
        CHECK(fs::is_empty(r.dir / "store/objects")); // told before one was copied
    }
    SECTION("what it ran on is gone") {
        Repo r;
        auto lost = r.read();
        lost.tree.assign(40, 'a');
        CHECK(
            r.trees.changed(lost, r.read(), patient()).error().starts_with("git could not tell ("));
    }
}

TEST_CASE("app tree: why git cannot tell is known also where a key is a part of it", "[app]") {
    // Failure first: the key had its mark already as the words were looked for.
    const lol::config::Scrubber known{std::vector<std::string>{"not a git repository"}};
    const test::TempDir dir;
    GitTrees trees{dir / "store", {.scrubber = [&known] { return &known; }}};
    CHECK(trees.read(dir.path(), patient()).error() == "this folder is not in a git repository");
}

TEST_CASE("app tree: a git that hangs is given up on, and at once when lol is stopped", "[app]") {
    Repo r;
    fs::create_directories(r.dir / "bin");
    write_file(r.dir / "bin/git", "#!/bin/sh\necho > \"${0%/*}/asked\"\nexec sleep 1000\n");
    fs::permissions(r.dir / "bin/git", fs::perms::owner_all);
    const auto bin = (r.dir / "bin").string() + ":" +
                     std::getenv("PATH"); // NOLINT(concurrency-mt-unsafe): one thread yet
    const lol::test::ScopedEnv path{{"PATH", bin.c_str()}};
    SECTION("its time is up") {
        const auto print =
            r.trees.read(r.root, {.until = std::chrono::steady_clock::now() + 200ms});
        CHECK(print.error() == "git did not read the files within 5s");
    }
    SECTION("stopped") {
        std::stop_source stop;
        const std::jthread stopper([&] {
            while (!fs::exists(r.dir / "bin/asked")) {
                std::this_thread::sleep_for(1ms);
            }
            stop.request_stop();
        });
        const auto print =
            r.trees.read(r.root, {.until = patient().until, .stop = stop.get_token()});
        CHECK(print.error() == "lol was stopped first");
    }
}

TEST_CASE("app tree: an agent's loop guard hears of any file that changed, and of no commit",
          "[app]") {
    Repo r;
    RunFacts facts{r.root};
    CHECK(facts.files_now(r.root, {}, {}).empty()); // nobody reads them yet
    facts.read_with(std::make_unique<GitTrees>(r.dir / "looks"));
    const auto first = facts.files_now(r.root, {}, {});
    REQUIRE_FALSE(first.empty());
    r.write("tmp/notes.md", "the agent's own");
    CHECK(facts.files_now(r.root / "tmp", first, {}) == first);
    r.write("a.txt", "other\n"); // as `sed -i` does
    const auto edited = facts.files_now(r.root, first, {});
    CHECK(edited != first);
    r.commit("edit"); // the same files, and the notes among them now: they are still no work
    CHECK(facts.files_now(r.root, edited, {}) == edited);
    r.write("new.txt", "a generator's\n");
    CHECK(facts.files_now(r.root, edited, {}) != edited);
    r.write("a.txt", "one\n");
    fs::remove(r.root / "new.txt");
    CHECK(facts.files_now(r.root, first, {}) == first);
    const test::TempDir bare;
    CHECK(facts.files_now(bare.path(), first, {}).empty()); // no git there: nobody can tell
}

TEST_CASE("app tree: what lol prints into a file of the checkout is no change for the loop guard",
          "[app]") {
    // Failure first: with `lol -p --json > run.jsonl` in the repo no call was ever a loop.
    const Repo r;
    RunFacts facts{r.root};
    facts.read_with(std::make_unique<GitTrees>(r.dir / "looks"));
    const lol::test::ScopedStderr redirected((r.root / "run.err").string());
    REQUIRE(redirected.ok());
    const auto first = facts.files_now(r.root, {}, {});
    r.write("run.err", "lol: waiting for the provider\n"); // the same file, grown
    CHECK(facts.files_now(r.root, first, {}) == first);
    r.write("a.txt", "other\n");
    CHECK(facts.files_now(r.root, first, {}) != first);
}

TEST_CASE("app tree: the bash tool's calls are looked at around a check, in the background too",
          "[app][concurrency]") {
    Repo r;
    r.write("Makefile", "test:\n\t@true\n");
    r.commit("a check");
    lol::test::ToolHarness h;
    h.services.bash.fast_fail_window = 1ms;
    RunFacts facts{r.root};
    facts.read_with(std::make_unique<GitTrees>(r.dir / "looks"));
    // As the session wires them.
    h.tasks.on_end([&facts](const std::string& id, const lol::tools::Job& job) {
        facts.task_ended(id, lol::tools::render_job(job), {});
    });
    lol::tools::Registry registry;
    REQUIRE(lol::tools::register_builtins(registry, {.forge = false}));
    lol::tools::LocalExecutor executor{registry};
    RegistryToolbox box{registry,
                        executor,
                        h.services,
                        {.repo_root = r.root,
                         .scratch_dir = h.dir.path(),
                         .session_id = "s",
                         .around = [&facts](const std::string& agent,
                                            const std::string& call,
                                            const fs::path& cwd,
                                            const std::string* result,
                                            const std::stop_token& stop) {
                             if (result == nullptr) {
                                 facts.starts(agent, call, cwd, stop);
                             } else {
                                 facts.ended(agent, call, *result, stop);
                             }
                         }}};
    int calls = 0;
    const auto bash = [&](const std::string& command, bool background = false) {
        lol::provider::ToolCall call;
        call.id = std::format("c{}", ++calls);
        call.name = "bash";
        call.args = {{"command", command}, {"background", background}};
        facts.on_tool("main", call);
        const auto out = lol::test::run(
            h.io, box.call(call, lol::agent::CallContext{.agent = "main", .cwd = r.root}));
        INFO(out.result.content);
        REQUIRE_FALSE(out.result.is_error);
        facts.on_tool_result("main", out.result);
    };
    const auto held = [&facts] {
        facts.look({});
        std::vector<std::string> out;
        for (const auto& check : facts.checks()) {
            out.push_back(check.command + standing_text(check.standing));
        }
        return out;
    };
    using Names = std::vector<std::string>;
    bash("make test");
    CHECK(held() == Names{"make test"});
    bash("mv a.txt c.txt");
    CHECK(held() == Names{"make test, before the last change: a.txt, c.txt"});

    lol::test::TalkPipe gate(h.dir); // the check ends when told, long after its call returned
    bash(std::format("read -r _ < '{}'; echo made > made.txt; make test", gate.path()), true);
    CHECK(held() == Names{"make test, before the last change: a.txt, c.txt"});
    REQUIRE(gate.say("\n"));
    REQUIRE(lol::test::run_until(h.io, [&] { return held() == Names{"make test"}; }));
    r.write("made.txt", "again");
    CHECK(held() == Names{"make test, before the last change: made.txt"});
}
