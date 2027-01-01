// 09 § Guards: the spec of the shell reading, as a table of the commands a working day is made of.
// Every one runs unless its row names why not; a refusal costs a round trip, a miss costs work.
#include "lol/guards/guards.hpp"

#include "support/tools_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <filesystem>
#include <string>
#include <string_view>
#include <variant>

using namespace lol::guards;
using lol::test::put;

namespace {

namespace fs = std::filesystem;

// The day's commands: each runs, past bash's own guards and the commit plan.
constexpr auto kRuns = std::to_array<std::string_view>({
    // build and test
    "make -j8",
    "make 2>&1 | tail -40",
    "cmake --build build --target app 2>&1 | grep -E 'error|warning'",
    "ctest --test-dir build -j4 --output-on-failure",
    "npm test",
    "npm run build >/dev/null 2>&1 && echo ok",
    "pnpm install --frozen-lockfile",
    "bun test 2>&1 | tail -20",
    "out=\"$(git status --short)\"; [ -z \"$out\" ] || echo \"$(git log -1 --format=%s): $out\"",
    "echo \"$(rm -f /tmp/lol-everyday; echo gone)\"",
    "bash -euo pipefail -c 'make test 2>&1 | tail -5'",
    "cargo test -- --nocapture",
    "cargo build --release &>build.log",
    "go test ./... 2>&1 | head -50",
    "go vet ./...",
    "pytest -x -q tests/test_api.py",
    "python3 -m pytest -k 'parse and not slow'",
    "python3 - <<'EOF'\nprint(1)\nEOF",
    "ruff check . && ruff format --check .",
    "tsc --noEmit -p .",
    "./gradlew test --info 2>&1 | tail",
    "mvn -q package -DskipTests",
    "bundle exec rspec spec/models",
    // reading the tree
    "ls -la",
    "ls src/*.cpp | wc -l",
    "cat README.md",
    "head -n 50 src/main.cpp",
    "tail -f log.txt &",
    "wc -l $(git ls-files '*.ts')",
    "find . -name '*.py' -not -path './venv/*'",
    "find src -type f | xargs grep -l TODO",
    "grep -rn 'git stash' docs/",
    "rg -n 'fn main' --type rust",
    "tree -L 2",
    "du -sh node_modules 2>/dev/null",
    "stat -c %s build/app",
    "diff -u a.txt b.txt > tmp/lol/ab.diff",
    "jq '.dependencies' package.json",
    "sed -n '10,40p' src/app.ts",
    "awk '{print $1}' access.log | sort | uniq -c | sort -rn | head",
    "echo \"$PATH\" | tr ':' '\\n'",
    "which clang-format || true",
    "env | sort",
    // git, reading
    "git status",
    "git status --short 2>&1",
    "git diff",
    "git diff --cached --stat",
    "git log --oneline -20",
    "git log -p --follow -- src/a.ts | head -100",
    "git show HEAD~1 --stat",
    "git show HEAD:calc.py > tmp/lol/calc.old.py",
    "git blame -L 10,20 src/a.ts",
    "git branch -a",
    "git remote -v",
    "git fetch origin",
    "git stash list",
    "git worktree list",
    "git rev-parse --abbrev-ref HEAD",
    "git ls-files | wc -l",
    // git, writing
    "git add -A",
    "git add src/a.ts tests/a_test.ts",
    "git commit -m 'fix: parse empty input'",
    "git commit -m 'fix: x' 2>&1",
    "git commit -m 'fix: x' >/dev/null 2>&1",
    "git commit -m 'fix: x' | tail -5",
    "git add -A && git commit -m x",
    "make fmt && git commit -am x",
    "sed -i 's/a/b/' src/a.ts && git commit -qam x && git pull",
    "sed -i 's/a/b/' src/a.ts && git commit -qam x && git pull --rebase",
    "git add -A && git reset -q notes.txt && git commit -m x && git push",
    "git add -A && git reset -q -- old.txt && git commit -m x && git push",
    "echo a > a.txt && git add a.txt && git commit -qm x && echo b >> a.txt",
    "make fmt && git commit -am x && git push",
    "git checkout -b x && npm test && git add -A && git commit -m x && git push -u origin x",
    "rm -rf __pycache__ && git checkout -b x && git commit -am x && git push && gh pr create -t x "
    "-b y",
    // a function's own `$1` is what the line gives it
    "c() { git commit -qm \"$1\"; }; git add a && c 'fix: x' && git push",
    "post() { gh api repos/a/b/pulls/1/comments/$1/replies -f body=\"$2\"; }; post 7 'Fixed.'",
    // refused in four of 18 real runs, for the harmless steps in front
    "rm -f tmp/lol/smoke.db; git add src && git commit -m 'x' -- src && git push -u origin x | "
    "tail -2",
    "cd sub && git fetch origin 2>&1 | tail -1; git status -sb | head -1; git rev-list --count "
    "origin/main...main 2>/dev/null; git add a && git commit -q -m 'x' -- a && git push",
    "sed -i 's/1/2/' ci.yml && git checkout -b x && git add a && git commit -qm 'x' -- a && git "
    "push "
    "-qu origin x 2>&1 | tail -3; git log --oneline -1; cargo test -q | grep -c ok; rm -rf "
    "tmp/lol/a",
    "(pgrep -fa 'php -S' || echo none) && git add a && git commit -qm 'x' -- a && git push -q; ls",
    "v=$(cat VERSION); git commit -am \"release $v\" && git tag \"v$v\" && git push --tags",
    "git rm old.ts && git commit -m 'chore: x' && git push",
    "git rm --cached .env && git commit -m 'chore: x' && git push",
    "git add -A && git rm -q --cached .env && git commit -m x",
    "cat > tmp/lol/msg <<'EOF'\nfix: `x`\nEOF\ngit add -A && git commit -F tmp/lol/msg",
    "git commit -m x --trailer 'Reviewed-by: A <a@example.com>'",
    "git add src/a.ts && git commit -m 'fix(a): x' && git push -u origin feat/parser",
    "git commit -m \"$(cat <<'EOF'\nfeat: z\n\nbody with `code`\nEOF\n)\"",
    "cd sub && git commit -am 'feat: y'",
    "git commit -F - <<'EOF'\nfeat: z\n\nbody\nEOF",
    "git checkout -b feat/parser",
    "git switch main",
    "git pull --rebase origin main",
    "git merge origin/main",
    "git rebase origin/main",
    "git push -u origin feat/parser",
    "git push --force-with-lease origin feat/parser",
    "git push origin --delete feat/old",
    "git restore --staged calc.py",
    "git reset HEAD~1",
    "git tag v1.2.0 && git push origin v1.2.0",
    "git worktree add .claude/worktrees/x -b x",
    // files of the run's own
    "mkdir -p tmp/lol && touch tmp/lol/a",
    "rm -rf build dist",
    "rm -f tmp/lol/*.log",
    "mv old.txt new.txt",
    "cp -r assets dist/",
    "chmod +x scripts/run.sh",
    "echo 'export A=1' >> .envrc",
    "printf '%s\\n' a b > tmp/lol/list.txt",
    "printf 'x\\n' > calc.py", // a rewrite, as the run means it
    "tar czf tmp/lol/out.tgz dist",
    // processes and services
    "docker compose up -d",
    "docker ps --format '{{.Names}}'",
    "kill %1",
    "pkill -f 'node server.js' || true",
    "curl -sS --retry 20 --retry-delay 1 --retry-connrefused localhost:3000/health",
    "for i in 1 2 3; do curl -sf localhost:3000 && break; sleep 1; done",
    "sleep 2 && curl -s localhost:3000",
    "timeout 60 bash -c 'until curl -sf localhost:3000; do sleep 1; done'",
    "timeout 30 watch -n 1 make",
    "timeout 60 npm run e2e",
    "gh pr view 12 --json state",
    "gh pr checks 12",
    "gh run view 7 --log-failed | tail -100",
    "gh pr create --title 'fix: x' --body-file tmp/lol/pr.md",
    "gh pr comment 12 --body 'Done in abc1234'",
    "cat > tmp/lol/b.md <<'EOF'\nuse `x`\nEOF\ngh pr edit 12 --body-file tmp/lol/b.md",
    "b=$(mktemp); cat > \"$b\" <<'EOF'\nx\nEOF\ngh pr edit 12 --body-file \"$b\"",
    "cat <<'EOF' | gh pr comment 12 --body-file -\nuse `x`\nEOF",
    "gh pr edit 12 --body-file tmp/lol/pr.md",
    "cd tmp && gh pr edit 12 --body-file lol/pr.md",
    "(cd tmp && gh pr create --title x --body-file lol/pr.md)",
    "mkdir -p tmp/lol && cat > tmp/lol/b.md <<'EOF'\nx\nEOF\ngh pr create -t x -F tmp/lol/b.md",
    "npm test && cat > tmp/lol/b.md <<'EOF'\nx\nEOF\ngh pr edit 12 --body-file tmp/lol/b.md",
    "cat > tmp/lol/b.md <<'EOF' && gh pr comment 12 --body-file tmp/lol/b.md\nx\nEOF",
    "cd tmp && cat > b.md <<'EOF'\nx\nEOF\ngh pr edit 12 --body-file b.md",
    "cat > tmp/b.md <<'EOF'\nx\nEOF\ncd tmp && gh pr edit 12 --body-file b.md",
    "cat > tmp/b.md <<'EOF'\nx\nEOF\ncat >> tmp/b.md <<'EOF'\ny\nEOF\ngh pr edit 12 -F tmp/b.md",
    "printf 'Done in abc1234\\n' > tmp/lol/c.md && gh pr comment 12 --body-file tmp/lol/c.md",
    "echo Done > c.md; echo \"- one more\" >> c.md; gh pr comment 12 --body-file c.md",
    "for i in $(seq 1 30); do curl -sf localhost:3000 && break; sleep 1; done",
    "find . -name '*.orig' -o -name '*.rej' | xargs rm -f",
    "find . -name __pycache__ -type d | xargs rm -rf",
    "find . -type d -empty -delete",
    "f=tmp/lol/a; rm -f \"$f\"",
    "for f in a.o b.o; do rm -f \"$f\"; done",
    // a place that the line itself says: stopped in 160 of 5,200 lines real runs wrote
    "(cd build && rm -rf *)",
    "mkdir -p build && cd build && rm -rf ./* && cmake ..",
    "S=/tmp/lol-everyday; H=$S/home; rm -rf \"$H\"; mkdir -p \"$H\"",
    "S=$PWD/tmp/lol; rm -rf $S/out && mkdir -p $S/out",
    "S=$PWD/tmp/lol; gh pr edit 12 --body-file $S/pr.md 2>&1 | tail -1",
    "rm -rf $(pwd)/build",
    "rm -rf \"$(git rev-parse --show-toplevel)/build\"",
    "t=$(mktemp -d) && cp -r src $t/ && (cd $t/src && make); rm -rf $t",
    "rm -rf \"${TMPDIR:-/tmp}/lol-everyday\"",
    "rm -f /tmp/lol-everyday-$(date +%s) /tmp/lol-everyday-$$",
    "for i in $(seq 1 3); do rm -f /tmp/lol-everyday-$i.log; done",
    "find . -name '*.pyc' -not -path './node_modules/*' -delete",
    "find $PWD/build -name '*.o' -delete",
    // helpers, and checkouts of the run's own
    "run() { echo \"+ $*\"; \"$@\"; }; run npm ci; run npm test; run rm -rf build",
    "G=\"git -C sub\"; $G status && $G add -A",
    "git worktree add .claude/worktrees/y -b y && cd .claude/worktrees/y && git reset --hard HEAD",
    "git clone -q . tmp/lol/c && cd tmp/lol/c && git checkout . && git clean -fdx",
    "for d in */; do (cd \"$d\" && rm -rf dist); done",
});

// What the guards are for: refused, the refusal holding `refused`.
struct Refused {
    std::string_view command;
    std::string_view refused;
};

constexpr auto kRefused = std::to_array<Refused>({
    Refused{.command = "git stash", .refused = "stash"},
    Refused{.command = "git push --force origin main", .refused = "force-push"},
    Refused{.command = "git push origin :main", .refused = "deletes main"},
    Refused{.command = "git worktree add ../x", .refused = ".claude/worktrees"},
    Refused{.command = "while true; do curl -s localhost:3000 && break; sleep 2; done",
            .refused = "until:"},
    Refused{.command = "watch -n 5 make", .refused = "poll loop"},
    // Through the wrappers a line may have around them.
    Refused{.command = "timeout 60 git push --force origin main", .refused = "force-push"},
    Refused{.command = "env A=1 git push -f origin main", .refused = "force-push"},
    Refused{.command = "PATH+=:bin git push -f origin main", .refused = "force-push"},
    Refused{.command = "A+=1 B=2 git stash", .refused = "stash"},
    Refused{.command = "PATH+=:bin rm -f calc.py", .refused = "calc.py"},
    Refused{.command = "if git stash; then make; fi", .refused = "stash"},
    Refused{.command = "bash -lc 'make && git stash'", .refused = "stash"},
    Refused{.command = "eval 'git stash'", .refused = "stash"},
    Refused{.command = "bash -euo pipefail -c 'git stash'", .refused = "stash"},
    Refused{.command = "bash -o pipefail -c 'rm -f calc.py'", .refused = "calc.py"},
    Refused{.command = "out=\"$(git push --force origin main 2>&1)\"", .refused = "force-push"},
    Refused{.command = "echo \"stashed: $(git stash)\"", .refused = "stash"},
    Refused{.command = "f=calc.py; echo \"$(rm -v \"$f\")\"", .refused = "calc.py"},
    Refused{.command = "bash <<'EOF'\ngit stash\nEOF", .refused = "stash"},
    Refused{.command = "bash <<'EOF'\nrm calc.py\nEOF", .refused = "calc.py"},
    Refused{.command = "sudo -n bash -c 'rm -f calc.py'", .refused = "calc.py"},
    Refused{.command = "bash -c 'while ! nc -z localhost 1; do sleep 1; done'",
            .refused = "until:"},
    Refused{.command = "git commit -m \"fix `foo`\"", .refused = "'fix `foo`'"},
    Refused{.command = "sh -c 'git commit -am x'", .refused = "Run that line itself"},
    Refused{.command = "f=calc.py; rm \"$f\"", .refused = "calc.py"},
    Refused{.command = "find . -name '*.py' | xargs rm -f", .refused = "calc.py"},
    Refused{.command = "find . -name '*.o' -o -name '*.txt' -delete", .refused = "notes.txt"},
    Refused{.command = "gh pr create --title x --body \"$(cat notes)\"", .refused = "pr_write"},
    Refused{.command = "git checkout -- .", .refused = "calc.py"},
    Refused{.command = "git clean -fd", .refused = "notes.txt"},
    Refused{.command = "rm calc.py", .refused = "calc.py"},
    Refused{.command = "git show HEAD:calc.py > calc.py", .refused = "calc.py"},
    Refused{.command = "S=$PWD; rm -f \"$S/calc.py\"", .refused = "calc.py"},
    Refused{.command = "(cd build && ls); rm -f *", .refused = "calc.py"},
    Refused{.command = "if [ -d sub ]; then cd sub; fi; rm -f calc.py", .refused = "calc.py"},
    Refused{.command = "find $(pwd) -name '*.py' -delete", .refused = "calc.py"},
    Refused{.command = "rm -rf !(sub)", .refused = "calc.py"},
});

} // namespace

TEST_CASE("guards: a hundred everyday commands, each as the table says", "[guards]") {
    STATIC_REQUIRE(kRuns.size() + kRefused.size() >= 100);
    const lol::test::TempDir dir;
    put(dir, ".git/HEAD", "ref: refs/heads/feat/parser\n");
    put(dir, "calc.py", "x");
    put(dir, "notes.txt", "x");
    put(dir, "tmp/lol/pr.md", "## Why\nthe parser\n");
    put(dir, "sub/.keep", "");
    put(dir, "build/a.o", "");
    const auto root = fs::canonical(dir.path());
    const UserWork work{.root = root,
                        .files = {{.path = "calc.py", .hash = 1, .untracked = false},
                                  {.path = "notes.txt", .hash = 1, .untracked = true}},
                        .incomplete = {}};
    const Where where{
        .repo_root = root, .cwd = root, .scratch = root / "tmp" / "lol", .user_work = &work};
    const auto refusal = [&](std::string_view command) {
        const auto v = inspect_command(command, where);
        const auto* r = std::get_if<Redirect>(&v);
        return r != nullptr ? r->message : git_stops(command).refusal;
    };
    for (const auto command : kRuns) {
        CAPTURE(command);
        CHECK(refusal(command).empty());
    }
    for (const auto& row : kRefused) {
        CAPTURE(row.command);
        CHECK(refusal(row.command).contains(row.refused));
    }
}
