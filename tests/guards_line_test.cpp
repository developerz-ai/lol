// 09 § The user's uncommitted work: long lines, functions, and commands that a line does not write
// out. What reading a line takes is bounded by count, never by the clock.
#include "lol/guards/guards.hpp"
#include "lol/guards/keeper.hpp"
#include "lol/guards/shell.hpp"

#include "support/process_state.hpp"
#include "support/tools_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <filesystem>
#include <format>
#include <functional>
#include <random>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

using namespace lol::guards;
using lol::test::put;

namespace {

namespace fs = std::filesystem;

struct Checkout {
    lol::test::TempDir dir;
    UserWork work;

    // `below`: as far down as a checkout may lie; `cd ..` may lead to each directory above it.
    explicit Checkout(const std::string& below = "") {
        for (const auto* path : {".git/HEAD",
                                 "calc.py",
                                 "notes.txt",
                                 "src/new.ts",
                                 "data/a.csv",
                                 "docs/x.md",
                                 "own.txt",
                                 "build/x.o"}) {
            put(dir, below + path, "x");
        }
        work.root = fs::canonical(dir / below);
        work.files = {{.path = "calc.py", .hash = 1, .untracked = false},
                      {.path = "data/", .hash = {}, .untracked = true},
                      {.path = "notes.txt", .hash = 1, .untracked = true},
                      {.path = "src/new.ts", .hash = 1, .untracked = true}};
    }

    [[nodiscard]] Where where() const {
        return {.repo_root = work.root,
                .cwd = work.root,
                .scratch = work.root / "tmp" / "lol",
                .user_work = &work};
    }

    [[nodiscard]] std::string refusal(std::string_view command) const {
        const auto v = inspect_command(command, where());
        const auto* r = std::get_if<Redirect>(&v);
        return r == nullptr ? std::string{} : r->message;
    }

    struct Read {
        std::size_t looks = 0;
        bool refused = false;
    };

    [[nodiscard]] Read read(const std::string& line) const {
        Read out;
        const auto v = keeps_user_work(line, parse_commands(line), where(), work, &out.looks);
        out.refused = std::holds_alternative<Redirect>(v);
        return out;
    }
};

// Deeper than people work, as a temporary directory on macOS is.
constexpr const char* kDeep = "home/me/work/a/b/c/d/e/f/g/h/i/j/k/";

std::string repeated(int times, const std::function<std::string(int)>& piece) {
    std::string out;
    for (int i = 0; i < times; ++i) {
        out += piece(i);
    }
    return out;
}

} // namespace

TEST_CASE("guards: each package of a line costs what the first one did", "[guards]") {
    const Checkout c(kDeep);
    const auto packages = [](int n) {
        return repeated(
            n, [](int i) { return std::format("mkdir -p p{0} && cd p{0}; touch x; cd ..; ", i); });
    };
    const auto forty = c.read(packages(40));
    const auto eighty = c.read(packages(80));
    CAPTURE(forty.looks, eighty.looks);
    CHECK_FALSE(forty.refused);
    CHECK_FALSE(eighty.refused);
    // Four commands each, in some places at once: linear, where it doubled with each package.
    CHECK(forty.looks < std::size_t{40} * 4 * kMostPlaces);
    CHECK(eighty.looks < 3 * forty.looks);
    // It still knows where the last command may run.
    CHECK(c.read(packages(40) + "rm -f calc.py").refused);
}

TEST_CASE(
    "guards: no line takes more than a line may take, and one that would is told how to go on",
    "[guards]") {
    const Checkout c;
    const auto deep = [](std::string line) {
        for (int k = 0; k < 3; ++k) {
            line = repeated(20, [](int i) { return std::format("test -d s{0} && cd s{0}; ", i); }) +
                   "echo \"$(" + line + ")\"";
        }
        return line;
    };
    // Nothing is lost here, and it ends: what a name holds is asked in thousands of blocks.
    CHECK_FALSE(c.read(repeated(2000, [](int i) { return std::format("v{0}=a{0}; ", i); }) +
                       repeated(2000,
                                [](int i) {
                                    return std::format("if test -f x; then echo $v{}; fi; ", i);
                                }) +
                       "rm -f \"$v5\"")
                    .refused);
    const auto cds = repeated(3000, [](int i) { return std::format("cd d{}; ", i); });
    for (const auto& line :
         {cds + "rm x",
          repeated(3000, [](int i) { return std::format("test -d d{0} && cd d{0}; ", i); }) +
              "rm x",
          deep("rm calc.py"),
          "while read x; do " +
              repeated(1500, [](int i) { return std::format("a{}=$a{}; ", i, i + 1); }) +
              "a1500=z; done; rm $a0",
          "a0=xxxxxxxxxxxxxxxx; " +
              repeated(60, [](int i) { return std::format("a{1}=$a{0}$a{0}; ", i, i + 1); }) +
              "rm $a60",
          std::string("for a in 1 2 3 4 5 6 7; do for b in 1 2 3 4 5 6 7; do for c in 1 2 3 4 5 6 "
                      "7; do rm $a$b$c; done; done; done")}) {
        CAPTURE(line.substr(0, 80));
        const auto read = c.read(line);
        CHECK(read.looks <= Looks::kMost);
        CHECK(read.refused);
    }
    CHECK(c.refusal(cds + "rm x").contains("calls of their own"));
    CHECK(std::get<Redirect>(
              keeps_user_work(cds + "rm x", parse_commands(cds + "rm x"), c.where(), c.work))
              .message.contains("in a call of its own"));
    // Nothing in it deletes: nothing to refuse.
    CHECK_FALSE(c.read(cds + "ls").refused);
}

TEST_CASE("guards: long ordinary lines are read to their end", "[guards]") {
    // Each piece as people and models write it, 40 to 160 of them on one line, by chance.
    static constexpr std::array<std::string_view, 24> kPieces{
        "mkdir -p pkg/p@ && cd pkg/p@; npm init -y; cd ../..; ",
        "cd src && ls && cd ..; ",
        "(cd build && make -j8 2>&1 | tail -5); ",
        "S=/tmp/x@; H=$S/home; rm -rf \"$H\"; mkdir -p \"$H\"; ",
        "if [ -d build ]; then echo yes; else echo no; fi; ",
        "for f in a@ b@ c@; do echo \"$f\"; rm -f \"/tmp/$f\"; done; ",
        "out=$(git status --short | wc -l); echo \"$out\"; ",
        "echo \"now $(git log -1 --format=%h) at $(date +%s)\"; ",
        "git add -A && git commit -qm 'step @'; ",
        "cat > /tmp/n@ <<'EOF'\nline @\nEOF\n",
        "rm -f /tmp/build/x@.o; ",
        "test -f gone && cd src; ls; cd \"$PWD\"; ",
        "T@=$(mktemp -d); cp -r docs \"$T@\"/ && rm -rf \"$T@\"; ",
        "find /tmp/build -name '*.o' -delete; ",
        "run@() { echo \"+ $*\"; \"$@\"; }; run@ make test; ",
        "while read -r l; do echo \"$l\"; done < own.txt; ",
        "bash -c 'cd build && ls'; ",
        "X@=$PWD/build; [ -d \"$X@\" ] && ls \"$X@\"; ",
        "pushd src > /dev/null; ls; popd > /dev/null; ",
        "case $HOME in /x) echo x;; *) echo y;; esac; ",
        "git -C . log --oneline -3 | head -1; ",
        "python3 - <<'EOF'\nprint(@)\nEOF\n",
        "npm test || npm test; ",
        "{ echo a; echo b; } | sort; "};
    const Checkout c(kDeep);
    std::mt19937 random(20261226); // NOLINT(*-msc51-cpp): the same lines every time
    std::size_t most = 0;
    for (int line = 0; line < 20; ++line) {
        std::string text;
        const auto pieces = 40 + random() % 120;
        for (std::size_t k = 0; k < pieces; ++k) {
            for (const char at : kPieces.at(random() % kPieces.size())) {
                text += at == '@' ? std::to_string(k) : std::string(1, at);
            }
        }
        CAPTURE(line, text);
        const auto read = c.read(text);
        most = std::max(most, read.looks);
        CHECK(read.looks < Looks::kMost / 2);
        REQUIRE(c.refusal(text).empty());
        if (line % 10 == 0) {
            CHECK(c.read(text + "rm -f calc.py").refused);
        }
    }
    CAPTURE(most);
    CHECK(most > 0);
}

TEST_CASE("guards: what a function is given is not known in it", "[guards]") {
    const Checkout c;
    for (const auto* refused : {"clean() { local d=\"$1\"; rm -rf \"$d\"; }; clean data",
                                "clean() { local d=$1; rm -rf \"$d\"; }; clean data",
                                "clean() { d=$1; rm -rf \"$d\"/*; }; clean data",
                                "clean() { for d in \"$@\"; do rm -rf \"$d\"; done; }; clean data",
                                "clean() { for d in $*; do rm -rf \"$d\"; done; }; clean data",
                                "f() { local f=$1; git checkout -- \"$f\"; }; f calc.py",
                                "f() { local d=${1}; git clean -fd \"$d\"; }; f data",
                                "set -- data; for d in \"$@\"; do rm -rf \"$d\"; done",
                                "bash -c 'd=$1; rm -rf \"$d\"' _ data",
                                // The first command of a body.
                                "function clean { rm -rf data; }; clean",
                                "function clean { git checkout .; }; clean",
                                "function clean() { rm notes.txt; }; clean",
                                "coproc rm notes.txt; wait"}) {
        CAPTURE(refused);
        CHECK(c.refusal(refused).starts_with("refused: "));
    }
    CHECK(c.refusal("flock /tmp/x rm notes.txt").contains("notes.txt"));
    for (const auto* runs : {"clean() { local d=\"$1\"; rm -rf \"/tmp/x/$d\"; }; clean a",
                             "greet() { local n=\"$1\"; echo \"$n\"; }; greet a; rm -f own.txt",
                             "function build { make \"$1\"; }; build all"}) {
        CAPTURE(runs);
        CHECK(c.refusal(runs).empty());
    }
}

TEST_CASE("guards: a command that a variable or a function's arguments name is read", "[guards]") {
    const Checkout c;
    for (const auto* refused :
         {"RM='rm -rf'; $RM data",
          "RM=rm; $RM -rf data",
          "GIT=\"git -C $PWD\"; $GIT checkout -- .",
          "G=git; $G reset --hard",
          "\"$(which git)\" checkout .",
          "for c in status 'checkout .'; do git $c; done",
          "CMD='git checkout .'; $CMD",
          "CMD='git checkout .'; eval \"$CMD\"",
          "CMD='rm notes.txt'; bash -c \"$CMD\"",
          "CMD='rm $f'; f=notes.txt; eval \"$CMD\"",
          "test -f gone && cd src; CMD='rm $PWD/calc.py'; eval \"$CMD\"",
          "run() { echo \"+ $*\"; \"$@\"; }; run git reset --hard",
          "run() { echo \"+ $*\"; \"$@\"; }\nrun rm -rf data",
          "run() { local n=$1; shift; \"$@\" || true; }; run clean rm -rf data",
          "run() { local o; o=$(\"$@\" 2>&1); }; run rm data/a.csv",
          "run() { local o; o=\"$(\"$@\")\"; }; run rm data/a.csv",
          "run() { eval \"$*\"; }; run 'rm notes.txt'",
          "run() { timeout 9 \"$@\"; }; run git clean -fd",
          "g() { git -C . \"$@\"; }; g checkout .",
          "g() { git \"$1\" .; }; g checkout",
          "bash -c '\"$@\"' _ rm notes.txt"}) {
        CAPTURE(refused);
        CHECK(c.refusal(refused).starts_with("refused: "));
    }
    for (const auto* runs : {"run() { echo \"+ $*\"; \"$@\"; }; run npm test; run rm -rf build",
                             "run() { \"$@\" || exit 1; }; run git add own.txt; run git status",
                             "g() { git -C . \"$@\"; }; g status; g log -1",
                             "BIN=./build/app; $BIN --help && \"$BIN\" run",
                             "$LOL_NOBODY_SET_THIS --version",
                             "\"$(pwd)/build/app\" --help",
                             "for c in status diff; do git $c; done",
                             "PY=python3; $PY -c 'print(1)'; rm -f own.txt"}) {
        CAPTURE(runs);
        CHECK(c.refusal(runs).empty());
    }
    // The other rules hold for them, too.
    CHECK(c.refusal("G=git; $G stash").contains("stash"));
    CHECK(c.refusal("run() { \"$@\"; }; run git push --force origin main").contains("force-push"));
}

TEST_CASE("guards: a `cd` to what a glob finds, and one back, lead there", "[guards]") {
    const Checkout c;
    CHECK(c.refusal("for d in */; do (cd \"$d\" && rm -f *.csv); done").contains("data/"));
    CHECK(c.refusal("for d in s*; do cd $d; rm new.ts; cd ..; done").contains("src/new.ts"));
    CHECK(c.refusal("cd d*a && rm a.csv").contains("data/"));
    CHECK(c.refusal("cd src && cd - && rm notes.txt").contains("notes.txt"));
    CHECK(c.refusal("cd src; ls; cd -; cd docs; rm x.md").empty());
    // To a file or to two directories a `cd` fails, and the line goes on where it was.
    CHECK(c.refusal("for f in *; do cd $f; rm -f notes.txt; done").contains("notes.txt"));
    CHECK(c.refusal("cd d*; rm -f notes.txt").contains("notes.txt"));
    CHECK(c.refusal("cd b*; rm -f notes.txt; for d in s*; do cd $d; rm -f calc.py; done").empty());
    // `data/` is the user's as a whole, but nothing in it matches.
    CHECK(c.refusal("for d in */; do (cd \"$d\" && rm -f *.o); done").empty());
    CHECK(c.refusal("for d in */; do (cd \"$d\" && rm -rf dist); done").empty());
    CHECK(c.refusal("for d in b*; do (cd \"$d\" && rm -f *.o); done").empty());
}

TEST_CASE("guards: `popd` leads back to where `pushd` was called", "[guards]") {
    const Checkout c;
    for (const auto* refused : {"pushd src; ls; popd; rm notes.txt",
                                "pushd src && ls && popd && rm notes.txt",
                                "pushd src && make && popd; rm new.ts", // when make fails
                                "pushd src; rm new.ts; popd",
                                "pushd src; pushd ../docs; popd; rm new.ts",
                                "pushd src; pushd gone; popd; rm notes.txt",
                                "pushd src; pushd; rm notes.txt",
                                "popd; rm notes.txt"}) {
        CAPTURE(refused);
        CHECK(c.refusal(refused).starts_with("refused: "));
    }
    CHECK(c.refusal("pushd src > /dev/null; ls; popd > /dev/null; rm -f new.ts").empty());
    CHECK(c.refusal("pushd src; pushd ../docs; popd; popd; rm -f new.ts").empty());
}

TEST_CASE("guards: where a `cd` that went wrong may lead is still looked at", "[guards]") {
    const Checkout c;
    // By a name: in a list, a literal in two parts looks like a missing comma.
    static constexpr const char* kUpAndBack =
        "test -d x && cd a; cd b/c/d/e/f; cd ../..; cd ../..; cd ..; cd src; rm -f new.ts";
    for (const auto* refused : {"test -d x && cd src; rm -f new.ts",
                                "cd gone; cd src; cd ..; cd src; rm -f new.ts",
                                "cd gone; cd src; rm ../calc.py",
                                "cd gone; mkdir -p a && cd a; rm -f ../calc.py",
                                "cd gone; cd a/b/c/d/e; cd ../..; cd ../..; cd ..; rm calc.py",
                                "test -d x && cd a; cd b/c/d/e/f; cd ../../../../..; rm -f calc.py",
                                kUpAndBack}) {
        CAPTURE(refused);
        const auto told = c.refusal(refused);
        CHECK(told.starts_with("refused: "));
        CHECK_FALSE(told.contains("LOL_"));
    }
}

TEST_CASE("guards: the next round of a loop starts where the one before ended", "[guards]") {
    const Checkout c;
    for (const auto* refused :
         {"cd build && for d in gone src; do cd $d; rm -f new.ts; cd ..; done",
          "cd build && for d in a b; do rm -f calc.py; cd ..; done",
          "cd build; while read -r x; do rm -f notes.txt; cd ..; done < list",
          "(cd build; for d in a b; do for e in a b; do rm -f new.ts; done; cd ../src; done)"}) {
        CAPTURE(refused);
        CHECK(c.refusal(refused).starts_with("refused: "));
    }
    for (const auto* runs :
         {"for d in */; do cd \"$d\"; rm -f *.o; cd ..; done",
          "for d in b*; do cd $d; rm -f *.o calc.py; cd ..; done",
          "for d in docs build; do cd $d && rm -rf dist && cd ..; done; ls",
          "for a in 1 2; do for b in 1 2; do cd build; rm -f x.o; cd ..; done; done"}) {
        CAPTURE(runs);
        CHECK(c.refusal(runs).empty());
    }
}

TEST_CASE("guards: a checkout that the line makes is nobody's yet", "[guards]") {
    const Checkout c;
    const std::string add = "git worktree add -q .claude/worktrees/x -b x";
    const std::string reset = "cd .claude/worktrees/x && git reset --hard HEAD";
    const std::string clone = "git clone -q https://example.com/a/lib.git";
    for (const auto& runs :
         {add + " && " + reset,
          add + " && git -C .claude/worktrees/x clean -fdx",
          std::string("D=$(mktemp -d) && git clone -q . \"$D/r\" && cd \"$D/r\" && git reset "
                      "--hard HEAD"),
          std::string("D=/tmp/lol-line-test; git clone -q . $D && git -C $D checkout -f other"),
          clone + " tmp/lol/lib && cd tmp/lol/lib && git reset --hard",
          "cd docs && " + clone + " && cd lib && git checkout .",
          std::string("mkdir -p /tmp/lol-line-test && cd /tmp/lol-line-test && git init -q && git "
                      "reset --hard")}) {
        CAPTURE(runs);
        CHECK(c.refusal(runs).empty());
    }
    fs::create_directories(c.work.root / "tmp/lol");
    fs::create_directories(c.work.root / ".claude/worktrees/taken/sub");
    for (const std::string refused :
         {"cd tmp/lol && git reset --hard", // the user's checkout
                                            // One that git does not make: something is there.
          "git worktree add .claude/worktrees/taken && cd .claude/worktrees/taken && git reset "
          "--hard",
          "cd data && git init && git clean -fd",
          "git init && git reset --hard"}) {
        CAPTURE(refused);
        CHECK(c.refusal(refused).contains("uncommitted work"));
    }
    // Where making it may have failed, the line runs on in the user's checkout, and is told so.
    const auto told = c.refusal(add + "; cd .claude/worktrees/x; git reset --hard");
    CHECK(told.contains("when the `cd` before it fails"));
    CHECK(told.contains("Join them with `&&`"));
}

TEST_CASE("guards: a name that the line may not have set yet holds what it held before",
          "[guards]") {
    const Checkout c;
    const lol::test::ScopedEnv env({{"LOL_F", "notes.txt"}, {"HOME", c.work.root.c_str()}});
    for (const auto* refused : {"test -f gone && unset LOL_F; rm -f \"$LOL_F\"",
                                "test -f gone && LOL_F=x; rm -f \"$LOL_F\"",
                                "test -f gone || LOL_F=x; rm -f \"$LOL_F\"",
                                "if test -f gone; then LOL_F=x; fi; rm -f \"$LOL_F\"",
                                "rm -f \"$LOL_F\"; LOL_F=x",
                                "LOL_F=x make; rm -f \"$LOL_F\"",
                                "D=$PWD/$LOL_F; LOL_F=x; rm -f \"$D\"",
                                // However it is read.
                                "test -f gone && LOL_F=x; rm -f \"${LOL_F:-other}\"",
                                "test -f gone && LOL_F=x; rm -f \"${LOL_F-other}\"",
                                "test -f gone && LOL_F=x; rm -f \"${LOL_F:?}\"",
                                "test -f gone && LOL_F=x; rm -f \"${LOL_F:=other}\"",
                                "test -f gone && LOL_F=x; rm -f \"${LOL_F%.bak}\"",
                                "D=; : \"${D:=a.csv}\"; rm -f \"data/$D\"",
                                // Set in another shell, or by a function that did not run.
                                "LOL_F=x & rm -f \"$LOL_F\"",
                                "LOL_F=x && ls & rm -f \"$LOL_F\"",
                                "for i in 1 2; do D=x && ls & rm -rf \"data/$D\"; done",
                                "LOL_F=x | cat; rm -f \"$LOL_F\"",
                                "{ LOL_F=x; } & rm -f \"$LOL_F\"",
                                "(LOL_F=x); rm -f \"$LOL_F\"",
                                "go() { LOL_F=x; }; rm -f \"$LOL_F\"",
                                "go() { rm -f \"$LOL_F\"; }; test -f gone && LOL_F=x; go",
                                "cd gone && D=x; rm -rf \"data/$D\"",
                                // Nothing: it is the directory itself.
                                "test -f gone && D=x; rm -rf \"data/$D\""}) {
        CAPTURE(refused);
        CHECK(c.refusal(refused).starts_with("refused: "));
    }
    for (const auto* runs : {"unset LOL_F; rm -f \"$LOL_F\"",
                             "LOL_F=x; rm -f \"$LOL_F\"",
                             "test -f gone && LOL_F=x && rm -f \"$LOL_F\"",
                             "if test -f gone; then D=x; rm -rf \"data/$D\"; fi",
                             "for d in x y; do f=$d.o; rm -rf \"data/$f\"; done",
                             "test -d docs && for d in x y; do rm -rf \"data/$d\"; done",
                             "D=${D:-x}; rm -rf \"data/$D\"",
                             "test -d gone && D=x; rm -rf \"data/${D:-y}\"",
                             "test -d gone && D=x; rm -rf \"data/${D:?}\"",
                             "D=x; ls & rm -rf \"data/$D\"",
                             // Until the list ends it is set in the shell that runs it.
                             "for i in 1 2; do D=x$i && rm -rf \"data/$D\" & done; wait",
                             "D=x && rm -rf \"data/$D\" && mkdir \"data/$D\" &",
                             "cd ~/docs && D=x; rm -rf \"../data/$D\"",
                             "go() { D=x; }; go; rm -rf \"data/$D\""}) {
        CAPTURE(runs);
        CHECK(c.refusal(runs).empty());
    }
}

TEST_CASE("guards: `seq` prints a number for sure only when its own numbers say so", "[guards]") {
    const Checkout c;
    put(c.dir, "data/-1", "x");
    for (const auto* refused : {"rm -f \"data/$(seq -1 -1)\"",
                                "rm -f \"notes$(seq 1 0).txt\"",
                                "rm -f \"notes$(seq 0).txt\"",
                                "rm -f \"data/$(seq $A $B)\"",
                                "rm -f \"data/$(seq -f 'a.csv' 1)\""}) {
        CAPTURE(refused);
        CHECK(c.refusal(refused).starts_with("refused: "));
    }
    for (const auto* runs : {"rm -f \"data/$(seq 1 3)\"",
                             "rm -f \"data/$(seq -w 0 2 8)\"",
                             "for i in $(seq 1 $N); do rm -f \"notes-$i.txt\"; done"}) {
        CAPTURE(runs);
        CHECK(c.refusal(runs).empty());
    }
}

TEST_CASE("guards: a public text is read in each place the line may run in", "[guards]") {
    const Checkout c;
    const auto key =
        "k = " + std::string("sk-") + "abcdefghijklmnopqrstuvwxyz1234567890"; // made up
    put(c.dir, "body.md", key);
    put(c.dir, "src/body.md", "fine");
    put(c.dir, "docs/body.md/a", "a directory");
    for (const auto* file : {"body.md", "\"$PWD/body.md\"", "$PWD/body.md"}) {
        const auto edit = std::string("gh pr edit 3 --body-file ") + file;
        CAPTURE(edit);
        CHECK(c.refusal("test -d gone && cd src; " + edit).contains("a secret"));
        CHECK(c.refusal("cd src; test -d gone && cd ..; " + edit).contains("a secret"));
        CHECK(c.refusal("cd src && " + edit).empty());
        CHECK(
            c.refusal("cd src; test -d gone && cd ../docs; " + edit).contains("lol cannot check"));
    }
}

TEST_CASE("guards: git's plumbing that writes the tree counts as a revert", "[guards]") {
    const Checkout c;
    for (const auto* refused : {"git read-tree -u --reset HEAD",
                                "printf 'calc.py\\n' | git checkout-index -f --stdin",
                                "ls | xargs git checkout-index -f",
                                "git checkout-index -f $(ls)",
                                "git checkout-index -f -a",
                                "git checkout-index -af",
                                "git checkout-index -f -- calc.py"}) {
        CAPTURE(refused);
        CHECK(c.refusal(refused).contains("calc.py"));
    }
    CHECK(c.refusal("git read-tree HEAD").empty());
    CHECK(c.refusal("git checkout-index -f docs/x.md").empty());
    // An export goes where its prefix says, from the top.
    for (const auto* prefix : {"./", "src/", "''", "../", "$X", "src/n"}) {
        CAPTURE(prefix);
        const auto line = std::format("git checkout-index -f -a --prefix={}", prefix);
        CHECK_FALSE(c.refusal(line).empty());
    }
    CHECK_FALSE(c.refusal("git checkout-index -f --prefix ./ calc.py").empty());
    CHECK_FALSE(c.refusal(std::format("git checkout-index -af --prefix={}/", c.work.root.string()))
                    .empty());
    for (const auto* runs :
         {"git checkout-index -a -f --prefix=/tmp/lol-line-test/",
          "git checkout-index -a -f --prefix=build/out/",
          "git checkout-index -a -f --prefix=../out/",
          "git checkout-index -a -f --prefix=../out",
          "git ls-files | git checkout-index -f --stdin --prefix=\"$(mktemp -d)/\""}) {
        CAPTURE(runs);
        CHECK(c.refusal(runs).empty());
    }
    CHECK(c.refusal("ls | git checkout-index --stdin").empty()); // it keeps what is there
}

TEST_CASE("guards: a pathspec's glob reaches into an untracked directory", "[guards]") {
    // It is one entry of the record when it holds very many files.
    const Checkout c;
    CHECK(c.refusal("git clean -fd -- '*.csv'").contains("data/"));
    CHECK(c.refusal("git clean -fd '*/a.*'").contains("data/"));
    CHECK(c.refusal("git clean -fd -- '*.log'").empty());
}

TEST_CASE("guards: a git that a variable names is stopped before it commits or pushes",
          "[guards]") {
    const auto calls = [](std::string_view line, std::string_view program) {
        const auto stops = git_stops(line);
        CHECK(stops.refusal.empty());
        return std::ranges::contains(stops.programs, program);
    };
    for (const auto* line : {"G=git; $G push -q origin feat",
                             "G=git; $G add -A && \"$G\" commit -qm x",
                             "run() { echo \"+ $*\"; \"$@\"; }; run git push origin feat",
                             "for c in 'commit -qm x' 'push -q'; do git $c; done",
                             "g() { git -C . \"$@\"; }; g push",
                             "CMD='git push'; eval \"$CMD\"",
                             "CMD='git push'; bash -c \"$CMD\""}) {
        CAPTURE(line);
        CHECK(calls(line, "git"));
    }
    CHECK(calls("G=/usr/bin/git; $G push", "/usr/bin/git"));
    CHECK(calls("G=git; timeout 60 $G push", "timeout"));
    CHECK(calls("$(which git) push -q", "git"));
    CHECK(calls("timeout 60 $(which git) -C . push", "timeout"));
    // No stop reaches it behind these.
    for (const auto* line : {"for c in 'push -q'; do command git $c; done",
                             "G=git; command $G push -q",
                             "command $(which git) push -q",
                             "run() { command \"$@\"; }; run git push",
                             "run() { command \"$@\"; }; echo \"$(run git push)\"",
                             "run() { command \"$@\"; }; run timeout 9 git push",
                             "G=git; run() { command \"$@\"; }; run $G commit -qm x",
                             "G=git; run() { command \"$@\"; }; run \"$G\" -C . push",
                             "G=git; run() { command \"$@\"; }; run timeout 9 $G push",
                             "run() { command \"$@\"; }; run \"$(which git)\" push",
                             "run() { command \"$@\"; }; run $(which git) push",
                             "run() { command \"$@\"; }; run $(which git) -C . commit -qm x",
                             "run() { shift; command \"$@\"; }; run label git -C . commit -qm x",
                             "git() { echo git; command git \"$@\"; }; git push",
                             "bash -c 'X=push; exec git $X'"}) {
        CAPTURE(line);
        CHECK(git_stops(line).refusal.contains("hides them from it"));
    }
    for (const auto* line : {"for t in gh jq; do command -v $t; done; git push",
                             "command \"$BIN\" --help; git commit -qm x",
                             "run() { command \"$@\"; }; run npm test; git commit -qm x",
                             "g() { command git \"$@\"; }; g status; git push",
                             "run() { command \"$@\"; }; run echo push",
                             "run() { command \"$@\"; }; run $BIN --help; (ls); echo push",
                             "run() { command \"$@\"; }; run git log --grep push",
                             "run() { command \"$@\"; }; run npm run push; git commit -qm x",
                             "command $BIN run push",
                             "for c in status diff; do command git $c; done"}) {
        CAPTURE(line);
        CHECK(git_stops(line).refusal.empty());
    }
    // Nothing on the line can be a commit or a push: no stop to set up.
    CHECK(git_stops("BIN=./app; $BIN --help").programs.empty());
    CHECK(git_stops("run() { \"$@\"; }; run npm test").programs.empty());
    CHECK(git_stops("sh -c '$BIN push'").refusal.empty());
}
