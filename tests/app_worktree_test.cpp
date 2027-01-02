#include "lol/app/worktree.hpp"
#include "lol/config/scrub.hpp"

#include "support/app_fakes.hpp"
#include "support/fake_key.hpp"
#include "support/tools_fakes.hpp"
#include <unistd.h>

#include <boost/asio/io_context.hpp>
#include <boost/asio/thread_pool.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <fstream>
#include <future>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <thread>

using namespace lol::app;
using lol::app::test::GitRunner;
using lol::app::test::make_repo;
using lol::app::test::TempDir;
using lol::app::test::write_file;

namespace {

std::string slurp(const std::filesystem::path& p) {
    std::ifstream in(p);
    return {std::istreambuf_iterator<char>(in), {}};
}

} // namespace

TEST_CASE("app: worktree names that could escape or confuse git are refused", "[app]") {
    for (const auto* bad :
         {"",
          ".hidden",
          "-x",
          "a/b",
          "../up",
          "a..b",
          "x.lock",
          "sp ace",
          "0123456789012345678901234567890123456789012345678901234567890123456789"}) {
        INFO(bad);
        const auto r = check_worktree_name(bad);
        REQUIRE(!r.has_value());
        CHECK(r.error().exit == Exit::config);
    }
    CHECK(check_worktree_name("feat-1.2_x").has_value());
}

namespace {

std::string line_of(std::string_view claude_md) {
    return setup_command(claude_md).value_or(SetupCommand{}).line;
}

} // namespace

TEST_CASE("app: a key in a worktree's name is refused, never quoted: it would be its branch's",
          "[app]") {
    const std::string token = "ghp_" + std::string(36, 'a');
    const auto shaped = check_worktree_name("fix." + token);
    REQUIRE_FALSE(shaped.has_value());
    CHECK(shaped.error().message ==
          "the worktree name holds a key: it would be published as the name of its branch");
    CHECK_FALSE(shaped.error().message.contains(token));
    // One of the user's own, of no known shape.
    const std::vector<std::string> mine{"correct-horse-battery"};
    const lol::config::Scrubber keys{mine};
    CHECK_FALSE(check_worktree_name("try-correct-horse-battery", keys).has_value());
    CHECK(check_worktree_name("try-correct-horse-battery").has_value());
    CHECK(check_worktree_name("task-sk-learn", keys).has_value());
}

TEST_CASE("app: setup_command reads the Commands block of CLAUDE.md", "[app]") {
    CHECK_FALSE(setup_command("").has_value());
    CHECK_FALSE(setup_command("# x\n```\nbin/setup\n```\n").has_value()); // not a Commands section
    CHECK_FALSE(setup_command("## Commands\nbin/setup outside a fence\n").has_value());
    CHECK_FALSE(
        setup_command("## Commands\n```bash\nheavy bin/check   # the gate\n```\n").has_value());

    CHECK(line_of("## Commands\n```bash\nbin/setup    # toolchain check\nbin/dev -v\n```\n") ==
          "bin/setup    # toolchain check");
    CHECK(line_of("## Commands\n```\nmake test\nmake setup\n```\n") == "make setup");
    CHECK(line_of("## Commands\n```\nbun install   # install deps\n```\n") ==
          "bun install   # install deps");
    CHECK(line_of("## Commands\n```\n./scripts/bootstrap.sh\n```\n") == "./scripts/bootstrap.sh");
    // A comment that only mentions setup further in says nothing about its own line.
    CHECK(line_of("## Commands\n```\nbin/rails db:reset   # wipes the db; run setup after\n"
                  "bin/setup   # Setup: deps and the db\n```\n") ==
          "bin/setup   # Setup: deps and the db");
    CHECK_FALSE(setup_command("## Commands\n```\nmake db   # the db, needs bootstrap first\n```\n")
                    .has_value());
    // Only the Commands section counts; a later section with a setup line does not.
    CHECK_FALSE(
        setup_command("## Commands\n```\nmake\n```\n## Other\n```\nbin/setup\n```\n").has_value());
}

TEST_CASE("app: setup_command reads a section on the setup, and a list line that names it",
          "[app]") {
    // Failure first: all of these were passed over without a word.
    CHECK(line_of("## Setup\n```bash\nmake setup\n```\n") == "make setup");
    CHECK(line_of("# shop\n\n### Installation\n```\nnpm ci   # install deps\n```\n") ==
          "npm ci   # install deps");
    CHECK(line_of("- Setup: `make setup`\n- Test: `make test`\n") == "make setup");
    CHECK(line_of("## Commands\n* **Install dependencies**: `npm ci` (once)\n") == "npm ci");
    // Under "Setup" the one command there is needs no word of its own.
    CHECK(line_of("## Setup\n```bash\n# Node 24\nnpm ci\n```\n") == "npm ci");
    CHECK(setup_command("## Setup\n```bash\nnpm ci\n```\n").value_or(SetupCommand{}).shell ==
          "bash");

    // Nothing that is not plainly the setup: one of several, a program that installs itself, a
    // sentence, a list line inside a block, or two commands in one line.
    CHECK_FALSE(setup_command("## Setup\n```\ncp .env.example .env\nnpm ci\n```\n").has_value());
    CHECK_FALSE(setup_command("## Setup and run\n```\nmake dev\n```\n").has_value());
    CHECK_FALSE(setup_command("## Install\n```\nmake install\n```\n").has_value());
    CHECK_FALSE(setup_command("- Install: `make install`\n").has_value());
    CHECK_FALSE(setup_command("## Setup\nRun `npm ci` first.\n").has_value());
    CHECK_FALSE(setup_command("- Setup is done by hand\n- Set up: later\n").has_value());
    CHECK_FALSE(setup_command("- Setup: see `docs/setup.md` or run `npm ci`\n").has_value());
    CHECK_FALSE(setup_command("```\n- Setup: `npm ci`\n```\n").has_value());
    CHECK_FALSE(setup_command("- Setup: `npm ci`, then `make db`\n").has_value());
    CHECK_FALSE(setup_command("- Setup: `npm ci\n").has_value());
    CHECK_FALSE(setup_command("- Setup: ` `\n").has_value());
}

TEST_CASE("app: setup_command runs nothing that only stands where a command could", "[app]") {
    // Failure first: each of these went to sh, which failed, and so `lol -w` did not open.
    const auto is_run = [](std::string_view rules) {
        INFO(rules);
        const auto found = setup_command(rules);
        CHECK_FALSE(found.has_value());
    };
    const auto block = [](std::string_view heading, std::string_view tag, std::string_view line) {
        return std::format("## {}\n```{}\n{}\n```\n", heading, tag, line);
    };
    // A block for anything but a shell: a config file, a transcript with its output.
    for (const auto* tag :
         {"json", "yaml", "toml", "env", "text", "console", "powershell", "{.bash}"}) {
        is_run(block("Setup", tag, "npm ci"));
        is_run(block("Commands", tag, "npm ci   # install deps"));
        is_run(block("Commands", tag, "bin/setup"));
    }
    // One without a tag can be anything.
    for (const auto* line : {"{}",
                             "\"node\": 24",
                             "[tools]",
                             "node: 24",
                             "node = 24",
                             "DATABASE_URL=postgres://localhost/shop",
                             "- npm ci",
                             "$ npm ci",
                             "% npm ci",
                             "> npm ci",
                             "❯ npm ci",
                             "me@host:~$ npm ci",
                             "me@host:~% npm ci",
                             "npm ci <dir>",
                             "npm ci [--all]",
                             "npm ci \\",
                             "npm ci \"a",
                             "\"npm ci\"",
                             "\"./src/index.js\",",
                             "[ \"a\", \"b\" ]",
                             "[ -d node_modules ]",
                             "npm ci \"a b\" [--all]",
                             "...",
                             "/init",
                             "docs/setup.md",
                             ".env",
                             ".env.local",
                             "scripts/"}) {
        is_run(block("Setup", "", line));
        is_run(block("Commands", "", std::format("{}   # install deps", line)));
    }
    is_run(block("Commands", "", "/setup"));
    is_run(block("Commands", "", "bin/setup <env>"));
    is_run(block("Commands", "", "bin/setup [--all]"));
    is_run(block("Commands", "", "bin/setup \\\n  --all"));
    is_run(block("Test setup", "", "src/setup.ts   # setup for the tests"));
    // What a command prints stands in a block of its own behind it.
    is_run("## Setup\n```bash\ncp a b\nnpm ci\n```\nIt prints:\n```\nReady in 3s\n```\n");
    // Code within a line opens no block, and one of four marks is not closed by three.
    is_run(
        "## Setup\n```npm ci```\nRead this first.\n```bash\na\nb\n```\nGo on.\n```\nx\ny\n```\n");
    is_run("## Setup\n````markdown\n```bash\nnpm ci\n```\n````\n");
    is_run("## Setup\n~~~json\n- Setup: `npm ci`\n~~~\n");
    // A list line about another thing than the command.
    is_run("- Setup: `docs/setup.md`\n");
    is_run("- Setup files: `tests/setup`\n");
    is_run("- Setup time: `5 min`\n");

    // And what is one stays one.
    CHECK(line_of(block("Setup", "sh", "CI=1 npm ci")) == "CI=1 npm ci");
    CHECK(line_of(block("Setup", "shell", "cd web && npm ci")) == "cd web && npm ci");
    CHECK(line_of(block("Setup", "zsh", "./setup.py")) == "./setup.py");
    const auto shell_for = [&](std::string_view tag, std::string_view line) {
        return setup_command(block("Setup", tag, line)).value_or(SetupCommand{}).shell;
    };
    CHECK(shell_for("zsh", "npm ci") == "zsh");
    CHECK(shell_for("zsh", "[[ -d x ]] || npm ci") == "zsh");
    for (const auto* tag : {"", "sh", "bash"}) { // dash has no `[[`
        CHECK(shell_for(tag, "[[ -d x ]] || npm ci") == "bash");
    }
    CHECK(shell_for("", "[ -d x ] || npm ci '[[ '") == "sh");
    CHECK(line_of(block("Setup", "sh", "npm ci  # it's quick")) == "npm ci  # it's quick");
    CHECK(line_of(block("Setup", "bash title=\"once\"", "npm ci  # [deps]")) == "npm ci  # [deps]");
    CHECK(line_of("## Setup\n~~~bash\nnpm ci\n~~~\n") == "npm ci");
    CHECK(line_of("## Setup\n```json\n{}\n```\n```bash\nnpm ci\n```\n") == "npm ci");
    CHECK(line_of(block("Commands", "", "$HOME/bin/setup")) == "$HOME/bin/setup");
    CHECK(line_of(block("Commands", "", "(cd web && npm ci)   # install")) ==
          "(cd web && npm ci)   # install");
    CHECK(line_of(block("Commands", "", "/opt/shop/bin/setup")) == "/opt/shop/bin/setup");
    CHECK(line_of("- Setup command: `scripts/setup.sh`\n") == "scripts/setup.sh");
    CHECK(line_of(block("Setup", "", "sqlite3 dev.db < seed.sql")) == "sqlite3 dev.db < seed.sql");
    for (const auto* line : {"[ -d node_modules ] || npm ci",
                             "[[ ! -f .env ]] && cp .env.example .env",
                             R"("./my tools/setup.sh")",
                             R"('/opt/my tools/bin/setup' --all)",
                             R"(./my\ tools/setup.sh)",
                             R"(./setup.sh "deps [local]" '<all>')",
                             R"(NODE_OPTIONS="--a --b" npm ci)"}) {
        CHECK(line_of(block("Setup", "", line)) == line);
        CHECK(line_of(block("Commands", "", std::format("{}   # install deps", line))) ==
              std::format("{}   # install deps", line));
    }
    CHECK(line_of(block("Setup", "", "test -d x || [ -d y ]")) == "test -d x || [ -d y ]");
}

TEST_CASE("app: ensure_worktree outside a git repo fails with git's reason", "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto r = ensure_worktree(dir.path(), "wt", git.runner(), git.runner());
    REQUIRE(!r.has_value());
    CHECK(r.error().message.contains("git"));
}

TEST_CASE("app: ensure_worktree creates, hides, copies .env, runs setup, then reuses", "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    write_file(root / ".gitignore", ".env*\n!.env.example\n");
    write_file(root / ".env", "TOKEN=x\n");
    write_file(root / ".env.local", "LOCAL=y\n");
    write_file(root / ".env.example", "TOKEN=\n");
    write_file(root / "CLAUDE.md", "## Commands\n```\n./setup.sh   # install deps\n```\n");
    write_file(root / "setup.sh", "#!/bin/sh\necho ran > .setup-ran\n");
    std::filesystem::permissions(
        root / "setup.sh", std::filesystem::perms::owner_exec, std::filesystem::perm_options::add);
    git.git(root, {"add", ".gitignore", ".env.example", "CLAUDE.md", "setup.sh"});
    git.git(root, {"commit", "-q", "-m", "setup"});

    const auto wt = ensure_worktree(root, "wt1", git.runner(), git.runner());
    INFO((wt ? std::string{} : wt.error().message));
    REQUIRE(wt.has_value());
    CHECK(wt->created);
    CHECK(wt->path == root / ".claude" / "worktrees" / "wt1");
    CHECK(wt->branch == "lol/wt1");
    CHECK(git.git(wt->path, {"branch", "--show-current"}) == "lol/wt1\n");
    CHECK(slurp(wt->path / ".env") == "TOKEN=x\n");
    CHECK(slurp(wt->path / ".env.local") == "LOCAL=y\n");
    CHECK(wt->copied_env.size() == 2); // .env.example is tracked: git already put it there
    CHECK(wt->setup == "./setup.sh   # install deps");
    CHECK(std::filesystem::exists(wt->path / ".setup-ran"));
    CHECK(git.git(root, {"status", "--porcelain"}).find(".claude") == std::string::npos);

    const auto again = ensure_worktree(root, "wt1", git.runner(), git.runner());
    REQUIRE(again.has_value());
    CHECK_FALSE(again->created);
    CHECK_FALSE(again->setup.has_value()); // setup runs once, at creation
    // The exclude line is written once, not per run.
    const auto common = git.git(root, {"rev-parse", "--path-format=absolute", "--git-common-dir"});
    const auto exclude =
        slurp(std::filesystem::path{common.substr(0, common.size() - 1)} / "info" / "exclude");
    CHECK(exclude.find(".claude/worktrees/") == exclude.rfind(".claude/worktrees/"));
}

TEST_CASE("app: the setup is read from AGENTS.md where CLAUDE.md names none", "[app]") {
    const TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    write_file(root / "AGENTS.md", "- Setup: `echo agents > setups`\n");
    git.git(root, {"add", "AGENTS.md"});
    git.git(root, {"commit", "-q", "-m", "rules"});
    const auto alone = ensure_worktree(root, "alone", git.runner(), git.runner());
    REQUIRE(alone.has_value());
    CHECK(slurp(alone->path / "setups") == "agents\n");

    write_file(root / "CLAUDE.md", "# no command here\n");
    git.git(root, {"add", "CLAUDE.md"});
    git.git(root, {"commit", "-q", "-m", "more rules"});
    const auto silent = ensure_worktree(root, "silent", git.runner(), git.runner());
    REQUIRE(silent.has_value());
    CHECK(slurp(silent->path / "setups") == "agents\n");

    write_file(root / "CLAUDE.md", "- Setup: `echo claude > setups`\n");
    git.git(root, {"commit", "-qam", "its own"});
    const auto both = ensure_worktree(root, "both", git.runner(), git.runner());
    REQUIRE(both.has_value());
    CHECK(slurp(both->path / "setups") == "claude\n");
}

TEST_CASE("app: the setup runs in the shell its block names, or in sh without that one", "[app]") {
    for (const bool is_there : {true, false}) {
        TempDir dir;
        GitRunner git{dir.path()};
        const auto root = make_repo(git, dir.path(), false);
        write_file(root / "CLAUDE.md", "## Setup\n```zsh\ntypeset -a deps=(one two)\n```\n");
        git.git(root, {"add", "CLAUDE.md"});
        git.git(root, {"commit", "-q", "-m", "setup"});
        const auto bin = dir.path() / "bin";
        write_file(bin / "zsh", "#!/bin/sh\n");
        if (is_there) {
            std::filesystem::permissions(bin / "zsh", std::filesystem::perms::owner_all);
        } else if (std::filesystem::exists("/bin/zsh") || std::filesystem::exists("/usr/bin/zsh")) {
            continue; // every Mac has it
        }
        const auto own = std::format("{}:/usr/bin:/bin", bin.string());
        const lol::test::ScopedEnv path{{"PATH", own.c_str()}};
        std::string shell;
        const auto wt = ensure_worktree(
            root, "wt", git.runner(), [&](std::span<const std::string> argv, const auto&) {
                shell = argv.front();
                CommandResult done;
                done.exit = 0;
                return std::expected<CommandResult, std::string>{std::move(done)};
            });
        INFO((wt ? std::string{} : wt.error().message));
        REQUIRE(wt.has_value());
        CHECK(shell == (is_there ? "zsh" : "sh"));
    }
}

TEST_CASE("app: a failing setup command is an error with the fix", "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    write_file(root / "CLAUDE.md", "## Commands\n```\nbin/setup\n```\n");
    git.git(root, {"add", "CLAUDE.md"});
    git.git(root, {"commit", "-q", "-m", "c"});
    const auto r = ensure_worktree(root, "wt", git.runner(), git.runner());
    REQUIRE(!r.has_value());
    CHECK(r.error().message.contains("bin/setup"));
    CHECK(r.error().fix.contains("bin/setup"));
}

TEST_CASE("app: the setup runs on its own runner, never under git's short limit", "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    write_file(root / "CLAUDE.md", "## Commands\n```\n./setup.sh   # install deps\n```\n");
    write_file(root / "setup.sh", "#!/bin/sh\necho ran > .setup-ran\n");
    std::filesystem::permissions(
        root / "setup.sh", std::filesystem::perms::owner_exec, std::filesystem::perm_options::add);
    git.git(root, {"add", "-A"});
    git.git(root, {"commit", "-q", "-m", "setup"});
    // Failure first: git's runner refuses the setup, as a 2-minute limit kills a long install.
    const auto inner = git.runner();
    const RunCommand git_only = [&](std::span<const std::string> argv,
                                    const std::filesystem::path& cwd) {
        if (argv.front() != "git") {
            return std::expected<CommandResult, std::string>(
                std::unexpected("timed out after 2 min"));
        }
        return inner(argv, cwd);
    };
    std::vector<std::string> setups;
    const RunCommand setup = [&](std::span<const std::string> argv,
                                 const std::filesystem::path& cwd) {
        setups.push_back(argv.back());
        return inner(argv, cwd);
    };
    const auto wt = ensure_worktree(root, "wt", git_only, setup);
    INFO((wt ? std::string{} : wt.error().message));
    REQUIRE(wt.has_value());
    CHECK(setups == std::vector<std::string>{"./setup.sh   # install deps"});
    CHECK(std::filesystem::exists(wt->path / ".setup-ran"));
}

TEST_CASE("app: the checkout of a worktree is not under git's short limit either", "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    const auto inner = git.runner();
    // Failure first: a repository whose files take over two minutes to write got no worktree, ever,
    // and the advice to install git.
    const RunCommand short_limit = [&](std::span<const std::string> argv,
                                       const std::filesystem::path& cwd) {
        if (std::ranges::contains(argv, std::string{"add"})) {
            return std::expected<CommandResult, std::string>(
                std::unexpected("git timed out after 2min"));
        }
        return inner(argv, cwd);
    };
    const auto cut = ensure_worktree(root, "big", short_limit, inner);
    REQUIRE_FALSE(cut.has_value());
    CHECK(cut.error().message == "git timed out after 2min");
    CHECK(cut.error().fix.empty());

    std::vector<std::string> checkouts;
    const RunCommand checkout = [&](std::span<const std::string> argv,
                                    const std::filesystem::path& cwd) {
        checkouts.push_back(argv.back());
        return inner(argv, cwd);
    };
    const auto wt = ensure_worktree(root, "big", short_limit, inner, nullptr, checkout);
    INFO((wt ? std::string{} : wt.error().message));
    REQUIRE(wt.has_value());
    CHECK(checkouts == std::vector<std::string>{wt->path.string()}); // of its git calls that one
    CHECK(ensure_worktree(root, "big", short_limit, inner, nullptr, checkout).has_value());
    CHECK(checkouts.size() == 1); // used again, nothing is checked out

    boost::asio::io_context io;
    boost::asio::thread_pool pool{1};
    lol::app::GitWorktrees trees{
        root, short_limit, pool.get_executor(), nullptr, nullptr, {}, {}, checkout};
    const auto lease = lol::test::run(io, trees.open("worker"));
    INFO((lease ? std::string{} : lease.error()));
    CHECK(lease.has_value());
    pool.join();
}

TEST_CASE("app: a .env ignored only by an uncommitted .gitignore stays ignored in the worktree",
          "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    write_file(root / ".gitignore", ".env\n"); // never committed: the worktree has no copy of it
    write_file(root / ".env", "TOKEN=x\n");

    const auto wt = ensure_worktree(root, "wt", git.runner(), git.runner());
    INFO((wt ? std::string{} : wt.error().message));
    REQUIRE(wt.has_value());
    REQUIRE(wt->copied_env.size() == 1);
    CHECK(slurp(wt->path / ".env") == "TOKEN=x\n");
    // git add -A in the worktree must not stage the secret.
    CHECK_FALSE(
        git.git(wt->path, {"status", "--porcelain", "--untracked-files=all"}).contains(".env"));
    git.git(wt->path, {"check-ignore", "-q", "--", ".env"});
}

TEST_CASE("app: a .env the worktree deliberately un-ignores is not copied", "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    write_file(root / ".gitignore", "!.env.shared\n");
    git.git(root, {"add", ".gitignore"});
    git.git(root, {"commit", "-q", "-m", "c"});
    write_file(root / ".gitignore", ".env.shared\n"); // ignored in this checkout only (uncommitted)
    write_file(root / ".env.shared", "S=1\n");

    const auto wt = ensure_worktree(root, "wt", git.runner(), git.runner());
    INFO((wt ? std::string{} : wt.error().message));
    REQUIRE(wt.has_value());
    CHECK(wt->copied_env.empty());
    CHECK_FALSE(std::filesystem::exists(wt->path / ".env.shared"));
}

TEST_CASE("app: a worktree switched off its lol/<name> branch is not reused", "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto base = dir.path() / "a b; exit 3";
    std::filesystem::create_directories(base);
    const auto root = make_repo(git, base, false);
    const auto wt = ensure_worktree(root, "demo", git.runner(), git.runner());
    REQUIRE(wt.has_value());
    git.git(wt->path, {"switch", "-q", "-c", "other"});

    const auto again = ensure_worktree(root, "demo", git.runner(), git.runner());
    REQUIRE(!again.has_value());
    CHECK(again.error().exit == Exit::config);
    CHECK(again.error().message.contains("other"));
    // The fix is for pasting into a shell: it works whatever the path holds.
    const std::vector<std::string> fix{"sh", "-c", again.error().fix};
    const auto fixed = git.runner()(fix, dir.path());
    REQUIRE(fixed.has_value());
    INFO(again.error().fix << "\n" << fixed->err.shown());
    CHECK(fixed->exit == 0);
    CHECK(ensure_worktree(root, "demo", git.runner(), git.runner()).has_value());
}

TEST_CASE("app: a separate repository in the worktree slot is not reused", "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    const auto slot = root / ".claude" / "worktrees" / "alien";
    std::filesystem::create_directories(slot);
    git.git(slot, {"init", "-q", "-b", "lol/alien"});
    write_file(slot / "f", "x\n");
    git.git(slot, {"add", "f"});
    git.git(slot, {"commit", "-q", "-m", "alien"});

    const auto r = ensure_worktree(root, "alien", git.runner(), git.runner());
    REQUIRE(!r.has_value());
    CHECK(r.error().exit == Exit::config);
}

TEST_CASE("app: a setup that failed runs again when the worktree is reused", "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    const auto flag = dir.path() / "deps-reachable";
    write_file(root / "CLAUDE.md", "## Commands\n```\n./setup.sh   # install deps\n```\n");
    write_file(
        root / "setup.sh",
        std::format("#!/bin/sh\ntest -f '{}' || exit 1\necho ran > .setup-ran\n", flag.string()));
    std::filesystem::permissions(
        root / "setup.sh", std::filesystem::perms::owner_exec, std::filesystem::perm_options::add);
    git.git(root, {"add", "CLAUDE.md", "setup.sh"});
    git.git(root, {"commit", "-q", "-m", "setup"});

    const auto failed = ensure_worktree(root, "wt", git.runner(), git.runner());
    REQUIRE(!failed.has_value());
    CHECK(failed.error().message.contains("./setup.sh"));

    write_file(flag, "");
    const auto retried = ensure_worktree(root, "wt", git.runner(), git.runner());
    INFO((retried ? std::string{} : retried.error().message));
    REQUIRE(retried.has_value());
    CHECK_FALSE(retried->created);
    CHECK(retried->setup == "./setup.sh   # install deps");
    CHECK(std::filesystem::exists(retried->path / ".setup-ran"));
    // The setup marker lives in git's own dir: the status shows only what the script wrote.
    CHECK(git.git(retried->path, {"status", "--porcelain"}) == "?? .setup-ran\n");

    const auto done = ensure_worktree(root, "wt", git.runner(), git.runner());
    REQUIRE(done.has_value());
    CHECK_FALSE(done->setup.has_value()); // succeeded once: not run again
}

TEST_CASE("app: what is told of a setup that failed has no part of a key", "[app]") {
    // Failure first: the last 2,000 bytes of what it said were cut wherever they began, in the key,
    // and then in the mark of it.
    const lol::config::Scrubber known{std::vector<std::string>{std::string(lol::test::kWideKey)}};
    TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    write_file(root / "CLAUDE.md", "## Commands\n```\nsh setup.sh   # install deps\n```\n");
    // On stderr, or on stdout alone; from a run whose own cut is far away.
    const auto* const stream = GENERATE("", " >&2");
    const auto said = std::format("a\n{}\n{}", lol::test::kWideKey, std::string(1992, '.'));
    write_file(root / "setup.sh", std::format("echo '{}'{}\nexit 1\n", said, stream));
    git.git(root, {"add", "CLAUDE.md", "setup.sh"});
    git.git(root, {"commit", "-q", "-m", "setup"});
    std::string told;
    SECTION("lol -w") {
        const auto failed = ensure_worktree(root, "wt", git.runner(), git.runner(), &known);
        REQUIRE_FALSE(failed.has_value());
        told = failed.error().message;
    }
    SECTION("a worker's") {
        boost::asio::io_context io;
        boost::asio::thread_pool pool{1};
        lol::app::GitWorktrees trees{
            root, git.runner(), pool.get_executor(), nullptr, nullptr, {}, [&known] {
                return &known;
            }};
        const auto failed = lol::test::run(io, trees.open("wt"));
        REQUIRE_FALSE(failed.has_value());
        told = failed.error();
        pool.join();
    }
    INFO(told);
    CHECK_FALSE(lol::test::holds_part_of_wide(told));
    CHECK(told.contains(std::format("{}\n....", lol::config::kRedacted)));
}

TEST_CASE("app: a worker's setup that says more than lol reads is not cut in a key", "[app]") {
    // Failure first: what is read of its stdout ended in one, and those are its last words then.
    const lol::config::Scrubber known{std::vector<std::string>{std::string(lol::test::kWideKey)}};
    TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    write_file(root / "CLAUDE.md", "## Commands\n```\nsh setup.sh   # install deps\n```\n");
    write_file(
        root / "setup.sh",
        std::format("head -c {} /dev/zero | tr '\\0' '.'; printf '\\n{}\\nmore\\n'; exit 1\n",
                    lol::app::kSetupOutput - (lol::test::kWideKey.size() / 2),
                    lol::test::kWideKey));
    git.git(root, {"add", "CLAUDE.md", "setup.sh"});
    git.git(root, {"commit", "-q", "-m", "setup"});
    boost::asio::io_context io;
    boost::asio::thread_pool pool{1};
    lol::app::GitWorktrees trees{
        root, git.runner(), pool.get_executor(), nullptr, nullptr, {}, [&known] { return &known; }};
    const auto failed = lol::test::run(io, trees.open("wt"));
    REQUIRE_FALSE(failed.has_value());
    pool.join();
    INFO(failed.error());
    CHECK(failed.error().contains("...."));
    CHECK_FALSE(lol::test::holds_part_of_wide(failed.error()));
}

TEST_CASE("app: a dir in the worktree slot that is not a worktree is refused", "[app]") {
    TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    std::filesystem::create_directories(root / ".claude" / "worktrees" / "junk");
    const auto r = ensure_worktree(root, "junk", git.runner(), git.runner());
    REQUIRE(!r.has_value());
    CHECK(r.error().exit == Exit::config);
}

TEST_CASE("app: two `lol -w` starts for one new name share the checkout, set up once",
          "[app][concurrency]") {
    const TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    write_file(root / "CLAUDE.md", "## Commands\n```bash\n./setup.sh\n```\n");
    write_file(root / "setup.sh", "echo ran >> setups\n");
    std::filesystem::permissions(root / "setup.sh", std::filesystem::perms::owner_all);
    git.git(root, {"add", "-A"});
    git.git(root, {"commit", "-q", "-m", "setup"});

    GitRunner other_git{dir.path()};
    std::future<std::expected<Worktree, Error>> other;
    // The second start runs while the first has decided to create but has not yet: without a lock
    // it finishes in that gap, and the first one's `git worktree add` then fails.
    const RunCommand first = [&, run = git.runner()](std::span<const std::string> argv,
                                                     const std::filesystem::path& cwd) {
        if (!other.valid() && std::ranges::find(argv, "add") != argv.end()) {
            other = std::async(std::launch::async, [&] {
                return ensure_worktree(root, "demo", other_git.runner(), other_git.runner());
            });
            (void)other.wait_for(std::chrono::seconds{1});
        }
        return run(argv, cwd);
    };
    const auto a = ensure_worktree(root, "demo", first, first);
    REQUIRE(other.valid());
    const auto b = other.get();
    INFO((a ? std::string{} : a.error().message) << (b ? std::string{} : b.error().message));
    REQUIRE(a.has_value());
    REQUIRE(b.has_value());
    CHECK(a->created);
    CHECK_FALSE(b->created);
    CHECK(a->path == b->path);
    CHECK(slurp(a->path / "setups") == "ran\n");
}

TEST_CASE("app: lol state is excluded from git only inside a repo", "[app]") {
    const TempDir dir;
    GitRunner git{dir.path()};
    const auto plain = dir.path() / "plain";
    std::filesystem::create_directories(plain);
    const auto outside = exclude_lol_state(plain, git.runner());
    REQUIRE(outside.has_value());
    CHECK_FALSE(*outside);
    CHECK_FALSE(std::filesystem::exists(plain / ".git"));
}

TEST_CASE("app: a checkout that git refuses as another user's comes with git's way in", "[app]") {
    // Failure first: a project mounted into a container was worked on as if it had no repository.
    const TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    const auto asked = [&] { return git.calls.size(); };
    const auto before = asked();
    const auto somebody = ::geteuid() + 1;
    CHECK_FALSE(let_git_in(root, git.runner()).has_value());
    CHECK(asked() == before); // one's own: no git is started for it
    CHECK_FALSE(let_git_in(root, git.runner(), somebody).has_value()); // git lets this one in
    CHECK(asked() == before + 1);

    const lol::test::ScopedEnv others{{"GIT_TEST_ASSUME_DIFFERENT_OWNER", "1"}};
    CHECK(let_git_in(root, git.runner(), somebody) ==
          "git config --global --add safe.directory " + root.string());
}

TEST_CASE("app: first use adds tmp/lol/ and .claude/worktrees/ to info/exclude, once", "[app]") {
    const TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    const auto exclude = root / ".git" / "info" / "exclude";
    write_file(exclude, "# mine\n*.log"); // no trailing newline: kept, then extended
    const auto first = exclude_lol_state(root, git.runner());
    REQUIRE(first.has_value());
    CHECK(*first);
    CHECK(slurp(exclude) == "# mine\n*.log\ntmp/lol/\n.claude/worktrees/\n");

    const auto second = exclude_lol_state(root, git.runner());
    REQUIRE(second.has_value());
    CHECK_FALSE(*second);
    CHECK(slurp(exclude) == "# mine\n*.log\ntmp/lol/\n.claude/worktrees/\n");

    // A line that already covers one entry (leading slash, no trailing slash) counts.
    write_file(exclude, "/tmp/lol\n");
    REQUIRE(exclude_lol_state(root, git.runner()).value());
    CHECK(slurp(exclude) == "/tmp/lol\n.claude/worktrees/\n");

    std::filesystem::create_directories(root / "tmp" / "lol");
    write_file(root / "tmp" / "lol" / "spill.txt", "x");
    std::filesystem::create_directories(root / ".claude" / "worktrees" / "w");
    write_file(root / ".claude" / "worktrees" / "w" / "f", "x");
    CHECK(git.git(root, {"status", "--porcelain"}).empty());
}

TEST_CASE("app: a repo that holds lol's own state dir ($HOME as dotfiles) never stages it",
          "[app]") {
    const TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    const lol::test::ScopedEnv home{{"HOME", root.c_str()}};
    REQUIRE(exclude_lol_state(root, git.runner()).value());
    CHECK(slurp(root / ".git" / "info" / "exclude").contains("/.lol/\n"));
    write_file(root / ".lol" / "lol.db", "db");
    write_file(root / ".lol" / "lol.db-wal", "wal");
    write_file(root / ".lol" / "logs" / "lol.log", "log");
    CHECK(git.git(root, {"status", "--porcelain"}).empty());
    CHECK_FALSE(exclude_lol_state(root, git.runner()).value()); // once
}

TEST_CASE("app: a state dir whose path has ignore metacharacters is hidden literally", "[app]") {
    const TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    const auto home = root / "profile[1]" / "#x *";
    std::filesystem::create_directories(home);
    const lol::test::ScopedEnv env{{"HOME", home.c_str()}};
    REQUIRE(exclude_lol_state(root, git.runner()).value());
    write_file(home / ".lol" / "lol.db", "db");
    write_file(root / "profile1" / "#x a" / ".lol" / "keep", "not lol's"); // the glob's other match
    const auto status = git.git(root, {"status", "--porcelain", "--untracked-files=all"});
    CHECK(status.contains("profile1/"));
    CHECK_FALSE(status.contains("profile[1]"));
    CHECK_FALSE(exclude_lol_state(root, git.runner()).value()); // once
}

TEST_CASE("app: lol state is excluded where GIT_COMMON_DIR or GIT_DIR points git", "[app]") {
    const TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    const auto elsewhere = dir.path() / "elsewhere";
    std::filesystem::copy(root / ".git", elsewhere, std::filesystem::copy_options::recursive);
    const auto before = slurp(root / ".git" / "info" / "exclude");
    for (const auto* variable : {"GIT_COMMON_DIR", "GIT_DIR"}) {
        INFO(variable);
        write_file(elsewhere / "info" / "exclude", "");
        const lol::test::ScopedEnv env{{variable, elsewhere.c_str()}};
        // The fixture's git drops inherited GIT_* variables; this one keeps them, as lol does.
        const auto hidden = exclude_lol_state(
            root, [](std::span<const std::string> argv, const std::filesystem::path& cwd) {
                return run_command(argv, cwd);
            });
        REQUIRE(hidden.has_value());
        CHECK(*hidden);
        CHECK(slurp(elsewhere / "info" / "exclude") == "tmp/lol/\n.claude/worktrees/\n");
        CHECK(slurp(root / ".git" / "info" / "exclude") == before);
    }
}

TEST_CASE("app: a setup line keeps its quoted arguments", "[app]") {
    const auto command =
        setup_command("## Commands\n```bash\n./setup.sh \"build #2\"   # deps\n```\n");
    REQUIRE(command.has_value());
    const TempDir dir;
    write_file(dir.path() / "setup.sh", "printf '%s|%s' \"$#\" \"$1\"\n");
    std::filesystem::permissions(dir.path() / "setup.sh", std::filesystem::perms::owner_all);
    const std::vector<std::string> argv{"sh", "-c", command.value_or(SetupCommand{}).line};
    const auto ran = run_command(argv, dir.path());
    REQUIRE(ran.has_value());
    CHECK(ran->out == "1|build #2");
}

TEST_CASE("app: a setup line in a bash fence runs in bash, and so does the printed retry",
          "[app]") {
    const TempDir dir;
    GitRunner git{dir.path()};
    const auto root = make_repo(git, dir.path(), false);
    write_file(root / "CLAUDE.md", "## Commands\n```bash\n./setup.sh <(echo fed)\n```\n");
    const auto deps = dir.path() / "deps-reachable";
    write_file(root / "setup.sh",
               std::format("#!/bin/sh\ntest -f '{}' || exit 1\ncat \"$1\" > ran\n", deps.string()));
    std::filesystem::permissions(root / "setup.sh", std::filesystem::perms::owner_all);
    git.git(root, {"add", "-A"});
    git.git(root, {"commit", "-q", "-m", "setup"});
    const auto failed = ensure_worktree(root, "demo", git.runner(), git.runner());
    REQUIRE(!failed.has_value());
    write_file(deps, "");
    // The printed retry, pasted into a POSIX shell, runs the same line in the same shell.
    const std::vector<std::string> retry{"sh", "-c", failed.error().fix};
    const auto retried = git.runner()(retry, dir.path());
    REQUIRE(retried.has_value());
    INFO(failed.error().fix << "\n" << retried->err.shown());
    CHECK(retried->exit == 0);

    const auto wt = ensure_worktree(root, "demo", git.runner(), git.runner());
    INFO((wt ? std::string{} : wt.error().message));
    REQUIRE(wt.has_value());
    CHECK(slurp(wt->path / "ran") == "fed\n");
}
