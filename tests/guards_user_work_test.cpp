// 09 § Guards: a command that would lose what the user had not committed before the request.
#include "lol/guards/guards.hpp"

#include "support/tools_fakes.hpp"
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <variant>
#include <vector>

using namespace lol::guards;
using lol::test::put;

namespace {

namespace fs = std::filesystem;

struct Tree {
    lol::test::TempDir dir;
    UserWork work;
    fs::path cwd;

    Tree() {
        // `calc.py` is modified, the rest untracked; `own.txt` and `build/` are the run's.
        for (const auto* path : {"calc.py",
                                 "my notes.txt",
                                 "src/new.ts",
                                 "data/a/deep.csv",
                                 "list[1].txt",
                                 "own.txt",
                                 "build/out.o",
                                 "src/__pycache__/run.pyc",
                                 ".claude/worktrees/x/calc.py"}) {
            put(dir, path, "x");
        }
        fs::create_directories(dir / ".git");
        put(dir, ".claude/worktrees/x/.git", "gitdir: elsewhere\n");
        work.root = fs::canonical(dir.path());
        work.files = {{.path = "calc.py", .hash = 1, .untracked = false},
                      {.path = "data/", .hash = {}, .untracked = true},
                      {.path = "list[1].txt", .hash = 1, .untracked = true},
                      {.path = "my notes.txt", .hash = 1, .untracked = true},
                      {.path = "src/new.ts", .hash = 1, .untracked = true}};
        cwd = work.root;
    }

    [[nodiscard]] Where where() const {
        return {.repo_root = work.root,
                .cwd = cwd,
                .scratch = work.root / "tmp" / "lol",
                .user_work = &work};
    }

    [[nodiscard]] std::string refusal(std::string_view command) const {
        const auto v = inspect_command(command, where());
        const auto* r = std::get_if<Redirect>(&v);
        return r == nullptr ? std::string{} : r->message;
    }
};

// What a request in these words leaves of the protection.
UserWork asked_of(std::string_view words) {
    RemovalAsked asked;
    asked.begin(words, 0);
    return *asked.applied_to(std::make_shared<const UserWork>());
}

} // namespace

TEST_CASE("guards: a command that would lose the user's uncommitted work is refused", "[guards]") {
    const Tree t;
    const auto cmd = GENERATE(std::string("rm calc.py"),
                              std::string("rm -rf __pycache__ 'my notes.txt'"),
                              std::string("rm my\\ notes.txt"),
                              std::string("rm -- ./src/../calc.py"),
                              std::string("rm -rf src"),
                              std::string("rm -rf src/*"),
                              std::string("rm -rf *"),
                              std::string("rm -rf ."),
                              std::string("rm *.py"),
                              std::string("rm {own.txt,calc.py}"),
                              std::string("rm 'list[1].txt'"),
                              std::string("rm data/a/deep.csv"),
                              std::string("rm data/a/*.csv"),
                              std::string("cd src && rm new.ts"),
                              std::string("cd build && rm -rf '../my notes.txt'"),
                              std::string("cd nowhere; rm calc.py"),
                              std::string("(cd src && ls); rm calc.py"),
                              std::string("sudo rm -f calc.py 2>/dev/null"),
                              std::string("true || unlink calc.py"),
                              std::string("bash -lc 'rm calc.py'"),
                              std::string("eval rm calc.py"),
                              std::string("git restore calc.py"),
                              std::string("git restore ."),
                              std::string("git restore -SW calc.py"),
                              std::string("git restore -sSTAGE calc.py"),
                              std::string("git restore --source=HEAD~1 -- '*.py'"),
                              std::string("git checkout calc.py"),
                              std::string("git checkout -- ."),
                              std::string("git checkout HEAD -- calc.py"),
                              std::string("git checkout :/"),
                              std::string("git checkout -f main"),
                              std::string("git switch --discard-changes main"),
                              std::string("git reset --hard"),
                              std::string("git -C src reset --hard HEAD~1"),
                              std::string("git clean -fd"),
                              std::string("git clean -fd src"),
                              std::string("git clean -fdx"),
                              std::string("git rm -f calc.py"),
                              std::string("git show HEAD:calc.py > calc.py"),
                              std::string("git show HEAD:calc.py>calc.py"),
                              std::string("find . -name '*.ts' -delete"),
                              std::string("find src -type f -exec rm {} +"),
                              std::string("find . -not -name '*.o' -delete"),
                              std::string("for f in calc.py; do rm \"$f\"; done"),
                              std::string("rm $(git ls-files -o)"),
                              std::string("git ls-files -o | xargs rm -f"),
                              std::string("git diff --name-only | xargs -n 1 git checkout --"));
    INFO(cmd);
    CHECK(t.refusal(cmd).starts_with("refused: "));
}

TEST_CASE("guards: the run's own files, and commands that lose nothing, run", "[guards]") {
    const Tree t;
    const auto cmd = GENERATE(std::string("rm own.txt"),
                              std::string("rm -rf build && ls"),
                              std::string("rm -rf src/__pycache__"),
                              std::string("cd build && rm *.o"),
                              std::string("rm *.log"),
                              std::string("rm gone.txt"),
                              std::string("git restore own.txt"),
                              std::string("git restore --staged calc.py"),
                              std::string("git restore -S ."),
                              std::string("git checkout main"),
                              std::string("git checkout -b calc.py-fix"),
                              std::string("git switch main"),
                              std::string("git reset HEAD~1"),
                              std::string("git clean -nd"),
                              std::string("git clean -fd build"),
                              std::string("git clean -f calc.py"), // tracked: git leaves it
                              std::string("git rm --cached calc.py"),
                              std::string("git show HEAD:calc.py > own.txt"),
                              std::string("git show HEAD:calc.py 2>&1"),
                              std::string("git grep '>' calc.py"),
                              std::string("cd .claude/worktrees/x && git reset --hard"),
                              std::string("git -C .claude/worktrees/x clean -fdx"),
                              std::string("rm -rf .claude/worktrees/x"),
                              std::string("find . -name __pycache__ -prune -exec rm -rf {} +"),
                              std::string("find . -name '*.ts'"),
                              std::string("t=$(mktemp -d); touch $t/a; rm -rf \"$t\""),
                              std::string("echo rm calc.py"),
                              std::string("mv -n calc.py build/"),
                              std::string("git ls-files | xargs wc -l"),
                              std::string("git ls-files | xargs -n 1 grep -n rm"),
                              std::string("git checkout -b fix-$(date +%s)"));
    INFO(cmd);
    CHECK(t.refusal(cmd).empty());
}

TEST_CASE("guards: a variable is read when the line or the environment says what it holds",
          "[guards]") {
    const Tree t;
    const lol::test::ScopedEnv env({{"LOL_TEST_DIR", "build"}, {"LOL_TEST_FILE", "calc.py"}});
    for (const auto* runs : {"d=build; rm -rf \"$d\"",
                             "rm -rf \"$LOL_TEST_DIR\"/*.o",
                             "for f in a.log b.log; do rm -f \"${f}\"; done",
                             "export out=own.txt && rm $out",
                             "rm -f \"$PWD/own.txt\"",
                             // One that is made of another.
                             "S=$PWD; B=$S/build; rm -rf \"$B\"",
                             "S=/opt/x; H=$S/home; rm -rf $H; mkdir -p $H",
                             "cd build && S=$PWD; rm -rf \"$S\"",
                             "T=$(mktemp -d); H=$T/home; rm -rf $H",
                             "S=/opt/x; wipe() { rm -rf $S/$1; }; wipe a",
                             "for i in $(seq 3); do rm -f build/$i.o; done",
                             "rm -f build/$$.o",
                             "B=$PWD/build; find $B -name '*.o' -delete",
                             "find \"$PWD/build\" -type f | xargs rm -f",
                             "x=`rm -f build/out.o`",
                             "f=/opt/x; rm -f $f; unset f",
                             "mkdir -p fresh && cd fresh && rm -rf ./*",
                             "cd \"$(mktemp -d)\"; rm -rf ./*",
                             "for d in build own.txt; do (cd $d && rm -f *.o); done"}) {
        CAPTURE(runs);
        CHECK(t.refusal(runs).empty());
    }
    for (const auto* refused : {"f=calc.py; rm \"$f\"",
                                "rm \"$LOL_TEST_FILE\"",
                                "rm \"$PWD/calc.py\"",
                                "for f in own.txt calc.py; do rm $f; done",
                                "f=own.txt; [ -n \"$x\" ] && f=calc.py; rm $f",
                                // Nobody can say: set by a command, several words, a default.
                                "f=$(ls | head -1); rm $f",
                                "f='own.txt calc.py'; rm $f",
                                "rm \"${LOL_TEST_DIR:-src}\"",
                                "rm \"$LOL_TEST_UNSET\"",
                                "S=$PWD; B=$S/src; rm -rf \"$B\"",
                                "S=/opt; S=$PWD; H=$S/src; rm -rf $H",
                                "for i in 1 2; do H=$S/src; rm -rf $H; S=$PWD; done",
                                "D=src; for i in 1 2; do D=$D/..; done; rm -rf $D",
                                ("A=/a; B=/b; C=/c; for i in 1 2 3; do rm -rf $A; A=$B; B=$C; "
                                 "C=src; done"),
                                "S=/s; go() { H=$S/src; }; S=$PWD; go; rm -rf $H",
                                "f=calc; f+=.py; rm $f",
                                "f=/a/; unset f; rm ${f}calc.py",
                                "f=/a; printf -v f calc.py; rm $f",
                                "f=/a; mapfile -t f < names; rm $f",
                                "cd src; S=$PWD; rm $S/new.ts",
                                "test -f x && cd build; S=$PWD; rm -rf $S",
                                "wipe() { rm -rf $PWD/$1; }; wipe src",
                                "d=src; [ -n \"$1\" ] && d=$(mktemp -d); rm -rf $d",
                                "B=$PWD/src; find $B -name '*.ts' -delete",
                                "find $(cat dirs) -name '*.ts' -delete",
                                "find $(cat dirs) -type f -exec rm {} +",
                                "cd src; cd ..; rm -rf $OLDPWD",
                                "cd fresh; rm -rf ./*",
                                "cd fresh && ls; rm -rf ./*",
                                "cd fresh && (ls &); rm -rf ./*",
                                "test -f gone && cd src && (ls; ls); rm calc.py",
                                "! cd fresh && rm -rf ./*",
                                "cd src/gone/..; rm calc.py",
                                "cd -P src/gone/.. && ls; rm calc.py",
                                "cd /tmp; cd \"$x\"; rm -rf \"$PWD/src\"",
                                "cd fresh; h=/a; test -f gone || h=$PWD/calc.py; rm $h",
                                "for d in build src; do (cd $d && rm -f *); done",
                                "while read -r LOL_TEST_DIR; do rm \"$LOL_TEST_DIR\"; done < l"}) {
        CAPTURE(refused);
        CHECK(t.refusal(refused).starts_with("refused: "));
    }
}

TEST_CASE("guards: a `cd` in a block may not have run, and one in a subshell ends with it",
          "[guards]") {
    const Tree t;
    for (const auto* refused : {"if test -f gone; then cd src; fi; rm calc.py",
                                "if cd src; then ls; else rm ../calc.py; fi",
                                "if test -f a; then cd src; else rm calc.py; fi",
                                "while false; do cd src; done; rm calc.py",
                                "ls | while read f; do cd src; done; rm calc.py",
                                "test -f gone || { cd src; }; rm calc.py",
                                "{ cd src; ls; } | cat; rm calc.py",
                                "time { cd src; } | cat; rm calc.py",
                                "function f { cd src; }; rm calc.py",
                                "case $x in a) cd src;; esac; rm calc.py",
                                "case $x in a) cd src;; b) rm calc.py;; esac",
                                "(case $x in a) cd src;; esac); rm calc.py",
                                "(cd build; ls) && rm calc.py",
                                "x=$(cd build && pwd); rm calc.py",
                                "cd src; (cd ../build && ls); rm new.ts",
                                "cd build && (cd .. && rm calc.py)",
                                "(cd src && rm new.ts)",
                                "for d in src; do cd $d; done; rm new.ts"}) {
        CAPTURE(refused);
        CHECK(t.refusal(refused).starts_with("refused: "));
    }
    for (const auto* runs : {"(cd build && rm -rf *)",
                             "(cd build; rm -rf ./*) && ls",
                             "x=$(cd build && rm -rf *)",
                             "cd src && (cd ../build && rm -rf *); ls",
                             "{ cd build && rm -rf *; }",
                             "if cd build; then rm -rf *; fi",
                             "for d in build; do (cd $d && rm -rf *); done",
                             "(cd .claude/worktrees/x && git checkout -- . && git clean -fd)"}) {
        CAPTURE(runs);
        CHECK(t.refusal(runs).empty());
    }
}

TEST_CASE("guards: a place that the line asks for is known, and so is a default", "[guards]") {
    const Tree t;
    put(t.dir, ".git/HEAD", "ref: refs/heads/main\n");
    for (const auto* runs : {"rm -rf $(pwd)/build",
                             "rm -rf \"$(git rev-parse --show-toplevel)/build\"",
                             "cd src && rm -rf `git rev-parse --show-toplevel`/build",
                             "ROOT=$(git rev-parse --show-toplevel); rm -rf \"$ROOT/build\"",
                             "root=\"$PWD\"; rm -f \"$root\"/own.txt",
                             "d=`mktemp -d`; rm -rf \"$d\"",
                             "rm -rf \"${LOL_TEST_UNSET:-/opt}/lol-smoke\"",
                             "rm -rf /opt/lol-$(date +%s)",
                             "o=/opt/lol-$(openssl rand -hex 4); touch $o; rm -f \"$o\"",
                             "o=/opt/lol-`date +%s`.log; make > $o; rm $o"}) {
        CAPTURE(runs);
        CHECK(t.refusal(runs).empty());
    }
    for (const auto* refused : {"rm -rf $(pwd)/src",
                                "rm \"$(git rev-parse --show-toplevel)/calc.py\"",
                                "r=$(pwd); rm $r/calc.py",
                                "cd build; r=$(pwd); rm $r/../calc.py",
                                "rm \"${LOL_TEST_UNSET:-calc.py}\"",
                                "rm -rf \"${LOL_TEST_UNSET:?}\"/x",
                                "rm \"${LOL_TEST_UNSET%.o}\"",
                                "rm $(date +%s) calc.py",
                                "rm /opt/lol-$(date +%s) calc.py",
                                "rm /opt/lol-$(cat x) calc.py",
                                "rm $(basename src/x/calc.py)",
                                "shopt -s extglob\nrm !(own.txt)"}) {
        CAPTURE(refused);
        CHECK(t.refusal(refused).starts_with("refused: "));
    }
}

TEST_CASE("guards: what find leaves out does not hide what it is asked for", "[guards]") {
    const Tree t;
    for (const auto* runs : {"find . -name '*.orig' -not -path './vendor/*' -delete",
                             "find . -type f -name '*.pyc' ! -path './venv/*' | xargs rm -f",
                             "find build ! -name '*.ts' -delete",
                             "find . ! -type d -name '*.o' -exec rm {} +"}) {
        CAPTURE(runs);
        CHECK(t.refusal(runs).empty());
    }
    for (const auto* refused : {"find . ! -name '*.o' -delete",
                                "find . -name '*.py' -not -path './venv/*' -delete",
                                "find . -name '*.o' ! \\( -name '*.py' \\) -o -name '*.ts' -delete",
                                "find . ! \\( -name '*.o' -o -name '*.a' \\) -delete",
                                "find . -name '*.o' -o ! -name '*.o' -delete",
                                "find . ! -type d -delete"}) {
        CAPTURE(refused);
        CHECK(t.refusal(refused).starts_with("refused: "));
    }
}

TEST_CASE("guards: what find prints is known, also through xargs", "[guards]") {
    const Tree t;
    for (const auto* runs : {"find . -name '*.orig' -print0 | xargs -0 rm -f",
                             "find . -name '*.orig' | grep -v keep | xargs rm",
                             "find . \\( -name '*.o' -o -name '*.rej' \\) -delete",
                             "find . -type d -empty -delete"}) {
        CAPTURE(runs);
        CHECK(t.refusal(runs).empty());
    }
    for (const auto* refused : {"find . -name '*.ts' | xargs rm -f",
                                "find . -name '*.o' -o -name '*.py' | xargs rm",
                                "find . -name '*.py' , -name '*.o' | xargs rm",
                                "find . -name '*.o' -o -newer x -delete",
                                "find . -name '*.orig' | sed 's/.orig$//' | xargs rm",
                                "find . -name '*.orig' | xargs -I{} rm {} calc.py",
                                "find . -type d -exec rm -rf {} +"}) {
        CAPTURE(refused);
        CHECK(t.refusal(refused).starts_with("refused: "));
    }
}

TEST_CASE("guards: a name with a blank is two files to a plain xargs", "[guards]") {
    const Tree t; // calc.py is the user's
    const std::string plain = "find . -name '*.orig' | xargs rm -f";
    put(t.dir, "sub/old notes.orig", "x");
    CHECK(t.refusal(plain).empty()); // `./sub/old` and `notes.orig` are nobody's
    put(t.dir, "calc.py old.txt", "x");
    CHECK(t.refusal(plain).empty()); // find does not print it
    const auto* const name = GENERATE("calc.py old.orig",
                                      "sub/draft calc.py old.orig",
                                      "sub/draft 'calc.py' old.orig",
                                      "sub/draft c\\alc.py old.orig",
                                      "sub/draft \"calc.py\" old.orig");
    CAPTURE(name);
    put(t.dir, name, "x");
    CHECK(t.refusal(plain).contains("calc.py"));
    const bool below = std::string_view(name).starts_with("sub/");
    CHECK(t.refusal("find sub -name '*.orig' | xargs rm -f").empty() == !below);
    CHECK(t.refusal("find . -maxdepth 1 -name '*.orig' | xargs rm -f").empty() == below);
    CHECK(t.refusal("find . -name '*.orig' -print0 | xargs -0 rm -f").empty());
}

TEST_CASE("guards: what find prints is spelled as its start is", "[guards]") {
    const Tree t; // calc.py is the user's
    const auto root = t.work.root.string();
    const auto name = t.work.root.filename().string();
    const auto told = [&](std::string_view start, std::string_view path, std::string_view then) {
        return t.refusal(std::format("find {} -path '{}' {}", start, path, then));
    };
    CHECK(told(root, root + "/calc*", "-delete").contains("calc.py"));
    CHECK(told(root, "*/" + name + "/calc*", "-delete").contains("calc.py"));
    CHECK(told(root, "/elsewhere/calc*", "-delete").empty());
    CHECK(told("../" + name, "../" + name + "/calc*", "-delete").contains("calc.py"));
    CHECK(told(".", "*alc*", "-delete").contains("calc.py")); // no slash, and still the path
    // Through a link the path is the link's.
    const lol::test::TempDir other;
    fs::create_directory_symlink(t.work.root, other / "current");
    const auto current = (other / "current").string();
    CHECK(told(current + "/src", "*/current/src/*.ts", "-delete").contains("src/new.ts"));
    CHECK(told(current + "/src", current + "/src/*.o", "-delete").empty());
    CHECK(told("-L " + other.path().string(), "*/current/calc*", "-delete").contains("calc.py"));
    CHECK(told("-H " + current, "*/calc*", "-exec rm {} +").contains("calc.py"));
    CHECK(told(current, "*/calc*", "-exec rm {} +").empty()); // the link alone
    // Where the checkout itself lies is no part of what `find .` prints.
    CHECK(told(".", "./tmp/*", "-delete").empty());
    CHECK(told(root, root + "/drafts/*.orig", "| xargs rm -f").empty());
    put(t.dir, "drafts/old calc.py copy.orig", "x");
    CHECK(told(root, root + "/drafts/*.orig", "| xargs rm -f").contains("calc.py"));
    CHECK(told("dr*", "drafts/*.orig", "| xargs rm -f").contains("calc.py"));
    CHECK(told(root, root + "/sub/*.orig", "| xargs rm -f").empty());
}

TEST_CASE("guards: a path counts as the shell and the kernel read it", "[guards]") {
    const Tree t;
    const lol::test::TempDir other;
    fs::create_directory_symlink(t.work.root, other / "repo");
    fs::create_directory_symlink("src", t.dir / "link");
    fs::create_directories(t.dir / "out");
    fs::create_directory_symlink("../src", t.dir / "out/in");
    put(t.dir, "tmp/lol/kept/notes.orig", "x");
    put(t.dir, "sub/draft calc.py", "x"); // two words to `rm $f`
    const auto through = (other / "repo").string();
    for (const auto& refused : {std::string("rm -rf link/"), // empties what it leads to
                                std::string("rm -rf */"),
                                std::string("rm out/*/new.ts"),
                                std::string("cd out && rm */*.ts"),
                                std::string("rm tmp/*/kept/*"),
                                std::string("rm d*/a/deep.csv"),
                                std::string("d=link/; rm -rf \"$d\""),
                                std::string("for f in {calc,x}.py; do rm $f; done"),
                                std::string("for f in sub/*; do rm $f; done"),
                                std::string("git clean -f {src,x}/new.ts"),
                                std::string("git clean -fd \"$PWD\"/src"),
                                std::string("git clean -fde '*.txt'"), // `-e` with its value
                                std::string("git clean -d -f -e x src"),
                                // A `cd` with options, or one that may be skipped.
                                std::string("cd -- src && rm new.ts"),
                                std::string("cd -P src; rm new.ts"),
                                std::string("test -f gone && cd src; rm calc.py"),
                                std::string("test -f gone && cd src; rm new.ts"),
                                std::string("false || cd src; cd out; rm ../calc.py"),
                                std::string("test -f a && cd build && cd ..; rm calc.py"),
                                std::string("test -f a && cd src && cd ../out; rm calc.py"),
                                std::string("pushd build; popd; rm calc.py"),
                                // One in a subshell ends with it.
                                std::string("cd src & rm calc.py"),
                                std::string("cd src && ls & rm calc.py"),
                                std::string("cd src | true; rm calc.py"),
                                std::string("true | cd src; rm calc.py"),
                                std::string("true | cd src && rm calc.py"),
                                std::string("test -f a || cd src && rm calc.py"),
                                std::string("test -f a || cd src && rm new.ts"),
                                // An option's value is no option, and git takes them cut short.
                                std::string("git restore -sbasis calc.py"),
                                std::string("git restore -srelease-s calc.py"),
                                std::string("git restore -s basis -- calc.py"),
                                std::string("git restore --source=basis calc.py"),
                                std::string("git restore --staged --workt calc.py"),
                                std::string("git reset --har"),
                                // Behind another program, or a keyword.
                                std::string("nice -n 5 rm calc.py"),
                                std::string("timeout -s KILL 5 rm calc.py"),
                                std::string("sudo -n -u root rm calc.py"),
                                std::string("if rm calc.py; then echo gone; fi"),
                                std::string("env A=1 nice git clean -fd"),
                                std::string("find . -name '*.py' | xargs nice rm"),
                                std::string("cd \"$PWD\"/src && rm new.ts"),
                                std::string("git -C \"$PWD\" clean -fd"),
                                std::string("git -C \"$nowhere\" clean -fd"),
                                std::string("git checkout -- {calc,x}.py"),
                                std::format("cd {} && git clean -fd", through),
                                std::format("cd {}/src && git clean -fd .", through),
                                std::format("find {} -exec git checkout -- {{}} +", through)}) {
        CAPTURE(refused);
        CHECK(t.refusal(refused).starts_with("refused: "));
    }
    for (const auto* runs : {"rm link",
                             "rm out/*.o",
                             "rm -rf bui*/",
                             "git clean -f {build,x}/a.o",
                             "rm sub/*",
                             "timeout 5 rm own.txt",
                             "nice rm -rf build",
                             "git -C .claude/worktrees/x clean -fd",
                             "test -d src && cd src && rm calc.py",
                             "cd src && ls | wc -l; rm calc.py",
                             "git restore --stag calc.py",
                             "git rm --cach calc.py"}) {
        CAPTURE(runs);
        CHECK(t.refusal(runs).empty());
    }
}

TEST_CASE("guards: a physical cd goes through a link, any other drops it with its `..`",
          "[guards]") {
    const Tree t;
    fs::create_directory_symlink(t.work.root / "src/__pycache__", t.work.root / "build/link");
    CHECK(t.refusal("cd -P build/link/.. && rm new.ts").contains("src/new.ts"));
    CHECK(t.refusal("cd -LP -- build/link/.. && rm new.ts").contains("src/new.ts"));
    CHECK(t.refusal("cd build/link/.. && rm new.ts").empty());
    CHECK(t.refusal("cd -P -L build/link/.. && rm new.ts").empty());
}

TEST_CASE("guards: knowing a place the line asks for lets nothing of the user's go", "[guards]") {
    // All of them end in files that only the shell knows, or are not where they seem to be.
    Tree t;
    put(t.dir, ".git/HEAD", "ref: refs/heads/main\n");
    fs::create_directories(t.work.root / "src/x/.git"); // git goes past it, to the user's src/
    for (const auto* cmd : {"rm -rf \"$(git rev-parse --show-toplevel)/build\" $(git ls-files -o)",
                            "root=$(pwd); git checkout -- \"$root/build\" $(git diff --name-only)",
                            "rm -f $(pwd)/report-$(date +%Y).md",
                            "out=$PWD/report-$(date +%Y).md; rm -f \"$out\"",
                            "cd \"$dir\" && rm -f \"$(pwd)/new.ts\"",
                            "cd - && rm -f \"$(pwd)/new.ts\"",
                            "eval \"cd src\"; rm \"$(pwd)/new.ts\"",
                            "clean() { r=$(pwd); rm -f \"$r/new.ts\"; }; cd src; clean",
                            // The same behind a place that is known.
                            "rm -rf $PWD/build $(git ls-files -o)",
                            "d=$PWD/$(cat list); rm -rf $d",
                            "for d in $PWD/build $(cat list); do rm -rf $d; done",
                            "clean() { rm -f \"$PWD/new.ts\"; }; cd src; clean",
                            "cd \"$dir\"; d=$PWD; rm -f \"$d/new.ts\""}) {
        CAPTURE(cmd);
        CHECK(t.refusal(cmd).contains("cannot see which files"));
    }
    for (const auto* cmd : {"cd src/x && rm -rf \"$(git rev-parse --show-toplevel)/src\"",
                            "cd src; here=$(pwd); cd ..; rm -rf \"$here/new.ts\""}) {
        CAPTURE(cmd);
        CHECK(t.refusal(cmd).contains("uncommitted work, there since before this request: "
                                      "src/new.ts"));
    }
    CHECK(t.refusal("cd src && rm \"$(git rev-parse --show-toplevel)/calc.py\"")
              .contains("there since before this request: calc.py"));
}

TEST_CASE("guards: git clean -x is refused where an ignored .env lies", "[guards]") {
    const Tree t;
    CHECK(t.refusal("cd build && git clean -fdx").empty());
    CHECK(t.refusal("git clean -fdx build").empty());
    put(t.dir, "build/.env.example", "x");
    CHECK(t.refusal("git clean -fdx build").empty());
    put(t.dir, "build/app/.env", "x");
    CHECK(t.refusal("cd build && git clean -fdx").contains(".env"));
    CHECK(t.refusal("git clean -fdX build").contains(".env"));
    CHECK(t.refusal("git clean -fx -- build/app/.env").contains(".env"));
    CHECK(t.refusal("cd build && git clean -fx 'app/.e*'").contains(".env"));
    CHECK(t.refusal("git clean -fx -- ':(glob)build/**'").contains(".env"));
    CHECK(t.refusal("git clean -fx -- build/app/.env.example").empty());
    CHECK(t.refusal("git clean -fd build").empty());
}

TEST_CASE("guards: the repository itself goes only with a copy kept", "[guards]") {
    Tree t;
    t.work.files.clear(); // nothing uncommitted: every commit may still be in here alone
    put(t.dir, ".git/HEAD", "ref: refs/heads/main\n");
    put(t.dir, ".git/objects/ab/cdef", "x");
    const auto root = t.work.root;
    const auto unasked = [&t](const std::string& cmd) {
        const auto v = inspect_command(cmd, t.where());
        REQUIRE(allowed(v));
        return std::get<lol::guards::Allow>(v).unasked;
    };
    for (const auto* cmd : {"rm -rf .git",
                            "rm -rf .git && git init",
                            "cd src && rm -rf ../.git/",
                            "rm -rf .g*",
                            "d=.git; rm -r \"$d\"",
                            "bash -c 'rm -rf .git'",
                            "rm -rf $(git rev-parse --git-dir)",
                            "rm -rf \"$(git rev-parse --absolute-git-dir)\"",
                            "rm -rf `git rev-parse --git-common-dir`",
                            "rm -rf \"$(git rev-parse --show-toplevel)/.git\"",
                            "rm -rf $(git rev-parse --show-toplevel)/.git",
                            "cd src && rm -rf \"$(git rev-parse --show-toplevel)/.git\"",
                            "rm -rf \"$(pwd)/.git\"",
                            "root=$(git rev-parse --show-toplevel); rm -rf \"$root/.git\"",
                            "cd src && cd \"$(git rev-parse --show-toplevel)\" && rm -rf .git",
                            "git=$PWD/.git && rm -rf \"$git\"",
                            "rm -rf \"$( git rev-parse --git-dir 2>/dev/null )\"",
                            "bash -c 'rm -rf \"$(pwd)/.git\"'"}) {
        CAPTURE(cmd);
        CHECK(unasked(cmd) == std::vector<std::string>{".git"});
    }
    for (const auto* cmd : {"rm -f .git/index.lock",
                            "rm -rf .git/rebase-merge",
                            "rm -rf * .gitignore",
                            "rm -rf .claude/worktrees/x",
                            "cd .claude/worktrees/x && rm .git",
                            "rm -rf /tmp/clone/.git",
                            "rm -rf \"$(git rev-parse --git-dir)/rebase-merge\"",
                            "cd .claude/worktrees/x && rm -rf \"$(git rev-parse --git-dir)\"",
                            "cd /tmp && rm -rf \"$(pwd)/.git\"",
                            "echo \"$(git rev-parse --git-dir)\"",
                            // Not known to be here: no copy, and no refusal either.
                            "cd \"$(mktemp -d)\" && rm -rf \"$(pwd)\"",
                            "rm -rf $(pwd)/$(cat list)",
                            "rm -rf \"$(pwd)/$(cat list)\"",
                            "rm -rf `pwd`/`cat list`",
                            "find $(pwd)/build -name '*.o' -delete",
                            "cd build && rm -rf \"$(pwd)\""}) {
        CAPTURE(cmd);
        CHECK(unasked(cmd).empty());
    }
    // The copy would go with it.
    for (const auto& cmd : {"rm -rf " + root.string(),
                            "cd / && rm -rf " + root.parent_path().string(),
                            std::string("rm -rf \"$(git rev-parse --show-toplevel)\""),
                            std::string("cd src && rm -rf $(git rev-parse --show-toplevel)")}) {
        CAPTURE(cmd);
        CHECK(t.refusal(cmd).contains("would delete the checkout as a whole"));
    }

    const auto where = t.where();
    const auto note = keep_copies({.keep = {}, .unasked = {".git"}}, where);
    REQUIRE(note);
    CHECK(note->contains("kept a copy of .git (as repository.git) in "));
    std::filesystem::remove_all(root / ".git");
    // `git init && git add -A` behind it takes in neither the copy, which under its own name would
    // be a repository in this one, nor lol's logs: what hid them went with .git/info/exclude.
    CHECK(std::filesystem::exists(where.scratch / "kept/repository.git/objects/ab/cdef"));
    CHECK_FALSE(std::filesystem::exists(where.scratch / "kept/.git"));
    CHECK(lol::test::slurp(t.dir, "tmp/lol/.gitignore") == "*\n");
    CHECK(keep_copies({.keep = {}, .unasked = {".git"}}, where).value().empty()); // gone already
}

TEST_CASE("guards: an .env goes only with a copy kept", "[guards]") {
    Tree t;
    t.work.files.clear();
    put(t.dir, ".env", "KEY=1");
    put(t.dir, "app/.env.local", "KEY=1");
    put(t.dir, ".env.example", "KEY=");
    put(t.dir, "tmp/lol/app/.env", "KEY=1");
    const auto unasked = [&t](const std::string& cmd) {
        const auto v = inspect_command(cmd, t.where());
        REQUIRE(allowed(v));
        return std::get<lol::guards::Allow>(v).unasked;
    };
    using Files = std::vector<std::string>;
    CHECK(unasked("rm .env") == Files{".env"});
    CHECK(unasked("rm -f .env*") == Files{".env"});
    CHECK(unasked("cp .env.example x && echo KEY= > .env") == Files{".env"});
    CHECK(unasked("> .env") == Files{".env"});
    CHECK(unasked("cd app && cat ../.env.example >| .env.local") == Files{"app/.env.local"});
    CHECK(unasked("cd app && rm -f .env.local") == Files{"app/.env.local"});
    CHECK(unasked("rm -f app/.e* .env") == Files{".env", "app/.env.local"});
    for (const auto* cmd :
         {"rm .env.example", "rm tmp/lol/app/.env", "echo KEY=2 >> .env", "cat .env"}) {
        CAPTURE(cmd);
        CHECK(unasked(cmd).empty());
    }

    const auto where = t.where();
    REQUIRE(keep_copies({.keep = {}, .unasked = {".env"}}, where));
    put(t.dir, ".env", ""); // written over in place: the copy is no second name of it
    std::ifstream kept(where.scratch / "kept/.env");
    CHECK(std::string(std::istreambuf_iterator<char>(kept), {}) == "KEY=1");
}

TEST_CASE("guards: a file the user deleted is their work too, and maybe staged", "[guards]") {
    Tree t;
    t.work.files = {{.path = "gone.py", .hash = 0, .untracked = false}};
    CHECK(t.refusal("git reset --hard").contains("gone.py"));
    CHECK(t.refusal("git clean -fd").empty());
    t.work.asked_all = true;
    t.work.asked = {"discard all my changes"};
    const auto v = inspect_command("git reset --hard",
                                   {.repo_root = t.work.root, .cwd = t.cwd, .user_work = &t.work});
    REQUIRE(std::holds_alternative<Allow>(v));
    CHECK(std::get<Allow>(v).keep == std::vector<std::string>{"gone.py"}); // the index is kept
}

TEST_CASE("guards: targets nobody can see may be the only copy of the user's", "[guards]") {
    Tree t;
    t.work.files.clear();
    CHECK(t.refusal("xargs rm < cleanup.txt").empty());
    fs::create_directories(t.dir / "tmp/lol/kept");
    CHECK(t.refusal("xargs rm < cleanup.txt").empty());
    put(t.dir, "tmp/lol/kept/notes.txt", "x");
    CHECK(t.refusal("xargs rm < cleanup.txt").contains("only copy"));
    CHECK(t.refusal("rm own.txt").empty());
}

TEST_CASE("guards: find looks into a directory whose files nobody listed", "[guards]") {
    const Tree t; // all of data/ is the user's
    CHECK(t.refusal("find data -name '*.csv' -delete").contains("data/"));
    CHECK(t.refusal("find data/a -name '*.csv' -delete").contains("data/"));
    CHECK(t.refusal("find . -name '*.csv' | xargs rm").contains("data/"));
    CHECK(t.refusal("find data -name '*.orig' -delete").empty());
    put(t.dir, "tmp/lol/kept/notes.orig", "x"); // the only copy
    CHECK(t.refusal("find tmp/lol -name '*.orig' -delete").contains("nothing else has a copy"));
    CHECK(t.refusal("find . -name '*.orig' | xargs rm").contains("nothing else has a copy"));
    CHECK(t.refusal("find tmp/lol -name '*.log' -delete").empty());
}

TEST_CASE("guards: after `--` every word is a file, whatever it looks like", "[guards]") {
    Tree t;
    const auto theirs = [&t](std::string name, bool untracked) {
        put(t.dir, name, "x");
        t.work.files = {{.path = std::move(name), .hash = 1, .untracked = untracked}};
    };
    theirs("--staged", false);
    CHECK(t.refusal("git restore -- --staged").contains("--staged"));
    CHECK(t.refusal("git restore --staged -- calc.py").empty());
    theirs("--cached", false);
    CHECK(t.refusal("git rm -f -- --cached").contains("--cached"));
    theirs("-n", true);
    CHECK(t.refusal("git clean -f -- -n").contains("-n"));
}

TEST_CASE("guards: xargs runs what stands past its options and their values", "[guards]") {
    const Tree t;
    put(t.dir, "draft calc.py", "x");
    for (const auto* refused : {"xargs -a cleanup.txt rm",
                                "xargs --arg-file cleanup.txt rm -f",
                                "xargs -0a cleanup.txt -P 4 rm",
                                "xargs -d '\\n' -n 10 rm < cleanup.txt",
                                "xargs -E END -- rm < cleanup.txt",
                                "xargs -I file rm file < cleanup.txt",
                                "find . -name '*.py' | xargs -d '\\n' rm -f",
                                // Its input is the file, not what find prints.
                                "find . -name '*.orig' | xargs -a cleanup.txt rm",
                                // Handed over by the word: `draft` and `calc.py`.
                                "find . -name 'draft calc.py' | xargs rm",
                                "find . -name 'draft calc.py' | xargs -n10 rm", // no `-0`
                                "find . -name 'draft calc.py' | xargs -I0 -d ' ' rm 0",
                                // What rm gets is not what find found.
                                "find src -name '*.orig' -printf '%f\\n' | xargs rm",
                                "find src -name '*.orig' -exec basename {} \\; | xargs rm",
                                "find . -name '*.orig' | grep -o 'c.*' | xargs rm",
                                "find . -name '*.orig' | sort names.txt | xargs rm",
                                "find . -name '*.orig' -exec rm {} calc.py \\;",
                                // The program behind others, or in a script.
                                "find . -name '*.py' -exec sudo rm {} +",
                                "find . -name '*.py' -exec sh -c 'rm \"$1\"' _ {} \\;",
                                "find . -name '*.orig' -exec sh -c 'rm \"${1%.orig}\"' _ {} \\;",
                                "find . -name '*.py' | xargs env rm",
                                "find . -name '*.orig' | xargs -I{} sh -c 'rm {}'"}) {
        CAPTURE(refused);
        CHECK(t.refusal(refused).starts_with("refused: "));
    }
    for (const auto* runs :
         {"xargs -a cleanup.txt wc -l",
          "find . -name '*.orig' | xargs -d '\\n' -r rm -f",
          "find . -name '*.orig' -print0 | xargs -0 -r -n 50 -P 4 rm -f",
          "find . -name 'draft calc.py' -print0 | xargs -0 rm",
          "find . -name 'draft calc.py' | xargs -I{} rm {}",
          "find . -name '*.orig' | grep -v -e keep | sort -u | head -n 5 | xargs rm",
          "find . -name '*.orig' -printf '%p\\n' | tail -3 | xargs rm",
          "find . -name '*.orig' -exec rm -f {} +",
          "find . -name '*.orig' -exec sh -c 'rm -f \"$@\"' _ {} +",
          "find . -name '*.py' -exec sh -c 'wc -l \"$1\"' _ {} \\;",
          "find . -name '*.py' | xargs sh -c 'echo \"$@\"' _"}) {
        CAPTURE(runs);
        CHECK(t.refusal(runs).empty());
    }
}

TEST_CASE("guards: the refusal names the files and the way that keeps them", "[guards]") {
    const Tree t;
    const auto said = t.refusal("rm -rf calc.py own.txt");
    CHECK(said.contains("calc.py"));
    CHECK_FALSE(said.contains("own.txt"));
    CHECK(said.contains("whatever a check or a gap says"));
    CHECK(said.contains((t.work.root / "tmp/lol/kept").string()));
    // Moved away, there is nothing left to lose: the same command runs.
    fs::create_directories(t.work.root / "tmp/lol/kept");
    fs::rename(t.work.root / "calc.py", t.work.root / "tmp/lol/kept/calc.py");
    CHECK(t.refusal("git restore calc.py").empty());
    CHECK(said.ends_with(std::format("\nmkdir -p {0} && mv -n calc.py {0}/",
                                     (t.work.root / "tmp/lol/kept").string())));
    CHECK(t.refusal("cd src && rm -f ../*notes*").contains(" mv -n 'my notes.txt' "));
    // And there it stays, also when the scratch dir is cleaned up.
    CHECK(t.refusal("rm -rf tmp/lol").contains("moved there instead of deleted"));
    CHECK(t.refusal("rm -rf tmp/lol/*").contains("moved there instead of deleted"));
    CHECK(t.refusal("rm tmp/lol/kept/calc.py").contains("moved there instead of deleted"));
    CHECK(t.refusal("rm -rf tmp/lol/web").empty());
}

TEST_CASE("guards: a link in the path does not hide the user's file", "[guards]") {
    Tree t;
    fs::create_directory_symlink("src", t.work.root / "link");
    CHECK_FALSE(t.refusal("rm link/new.ts").empty());
    CHECK(t.refusal("rm link").empty()); // the link itself
    t.cwd = t.work.root / "link";
    CHECK_FALSE(t.refusal("rm new.ts").empty());
}

TEST_CASE("guards: without a list, only what is lol's own may be deleted", "[guards]") {
    Tree t;
    t.work.files.clear();
    t.work.incomplete = "more than 2000 uncommitted files";
    put(t.dir, "tmp/lol/x", "x");
    const auto refused = GENERATE(std::string("rm own.txt"),
                                  std::string("rm -rf *"),
                                  std::string("git reset --hard"),
                                  std::string("git checkout -- ."),
                                  std::string("git clean -fd"),
                                  std::string("find . -name x -delete"),
                                  std::string("rm $f"));
    INFO(refused);
    CHECK(t.refusal(refused).starts_with("refused: "));
    CHECK(t.refusal("rm own.txt").contains("more than 2000 uncommitted files"));
    for (const auto* runs : {"rm tmp/lol/x",
                             "rm -rf .claude/worktrees/x",
                             "cd .claude/worktrees/x && git reset --hard",
                             "git checkout main",
                             "rm gone.txt",
                             "rm /tmp/lol-no-such-file"}) {
        INFO(runs);
        CHECK(t.refusal(runs).empty());
    }
}

TEST_CASE("guards: a clean tree loses nothing; nobody's record refuses nothing", "[guards]") {
    Tree t;
    t.work.files.clear();
    for (const auto* cmd :
         {"rm -rf *", "git reset --hard", "git ls-files -o | xargs rm", "rm $f"}) {
        INFO(cmd);
        CHECK(t.refusal(cmd).empty());
    }
    CHECK(allowed(inspect_command("rm calc.py", {.repo_root = t.work.root, .cwd = t.cwd})));
}

TEST_CASE("guards: words that ask for a removal are told from words that do not", "[guards]") {
    for (const auto* asks : {"delete notes.txt",
                             "Clean up this repo",
                             "please reset everything to main",
                             "git rm the old config",
                             "rm notes.txt",
                             "I want my changes to calc.py reverted",
                             "Lösch notes.txt",
                             "räum hier auf",
                             "borra notes.txt",
                             "supprime notes.txt",
                             "Explain what calc.py does. Then delete notes.txt.",
                             "Why does the build fail? Reset it to main",
                             "When you are done, delete notes.txt",
                             "Throw away my changes to calc.py.",
                             "whatever is left in out/, delete it",
                             "However, clean up the old logs first",
                             "where possible, remove the old logs",
                             "What a mess, clean it up",
                             "explain what build/ is, delete it afterwards",
                             "which files are unused: delete them",
                             "delete/remove the old files",
                             "¡Borra notes.txt!",
                             "fix the build—delete the rest",
                             "/cleanup",
                             "delete the files that are not needed",
                             "remove what nobody uses, no questions",
                             "don't touch calc.py, but delete notes.txt",
                             "drop notes.txt",
                             "drop calc.py and test.sh",
                             "if you don't need it, delete it",
                             "Don't forget to delete notes.txt",
                             "fix the parser and don't forget to remove the old files",
                             "Don't stop until the old files are deleted",
                             "Don't ask, delete a.txt or b.txt"}) {
        INFO(asks);
        CHECK(asks_to_remove(asks));
    }
    for (const auto* not_so : {"Explain in two sentences what clamp in calc.py does.",
                               "How many functions does calc.py define? Change nothing.",
                               "add a form to the page",
                               "fix the firmware build",
                               "make the tests pass",
                               "Explain what the reset function does",
                               "What does delete do here?",
                               "Fix the bug in delete_user",
                               "speed up reset() in src/clean/remove.ts",
                               "fix clean.ts",
                               "Don't delete anything",
                               "never revert my changes",
                               "do not delete notes.txt",
                               "/feature speed up src/clean/all.ts",
                               "look around without removing anything",
                               "fix the dropdown menu",
                               "Don't delete or revert my uncommitted changes",
                               "Do not modify, move or delete files",
                               "Please don't touch or remove my files",
                               "document the undocumented flags",
                               ""}) {
        INFO(not_so);
        CHECK_FALSE(asks_to_remove(not_so));
    }
}

TEST_CASE("guards: a pasted log of megabytes is read in one pass", "[guards]") {
    std::string log; // searched again for every line, this took minutes
    for (int i = 0; i < 100'000; ++i) {
        log += "ok: test passed, next one\n";
    }
    CHECK_FALSE(asks_to_remove(log));
    CHECK(asks_to_remove(log + "now delete notes.txt"));
}

TEST_CASE("user work: a line taken back asks for nothing any more", "[guards]") {
    lol::guards::RemovalAsked asked;
    asked.begin("explain calc.py", 0);
    CHECK_FALSE(asked.any());
    asked.typed("delete notes.txt");
    CHECK(asked.any());
    asked.recalled();
    CHECK_FALSE(asked.any());

    asked.typed("delete notes.txt");
    asked.typed("and say hello");
    asked.recalled();
    CHECK(asked.any()); // the one before it still stands
}

TEST_CASE("user work: what a line asks for counts in the run that reads it", "[guards]") {
    lol::guards::RemovalAsked asked;
    asked.begin("explain calc.py", 0);
    asked.typed("delete notes.txt");
    asked.begin("add a test", 1); // the last run ended before it read the line
    CHECK(asked.any());
    asked.typed("delete more"); // while lol records what is uncommitted
    asked.recalled();
    CHECK(asked.any());
    asked.begin("add another", 0); // read since
    CHECK_FALSE(asked.any());
    asked.recalled(); // nothing is left to take back
    CHECK_FALSE(asked.any());
    asked.begin("clean up", 3);
    CHECK(asked.any());
}

TEST_CASE("user work: a removal asked for in passing waives no bulk loss", "[guards]") {
    // GF8: these switched the protection off for the whole run, and then
    // `git checkout -- . && git clean -fd` destroyed the user's work (seen).
    for (const auto* goal : {"Write clean code",
                             "add a DELETE endpoint for users",
                             "fix the reset password flow",
                             "clear cache on logout"}) {
        CAPTURE(goal);
        lol::guards::RemovalAsked asked;
        asked.begin(goal, 0);
        Tree t;
        const auto shared = std::make_shared<const UserWork>(t.work);
        const auto work = asked.applied_to(shared);
        REQUIRE(work != nullptr);
        t.work = *work;
        CHECK(t.refusal("git checkout -- . && git clean -fd").starts_with("refused: "));
        CHECK(t.refusal("rm calc.py").starts_with("refused: "));
        CHECK_FALSE(asked_of(goal).asked_all);
    }
}

TEST_CASE("user work: the changes as a whole are named in German as it is written", "[guards]") {
    for (const auto* goal :
         {"Verwirf meine Änderungen", "verwirf alle Änderungen", "LÖSCHE ALLES"}) {
        CAPTURE(goal);
        CHECK(asked_of(goal).asked_all);
    }
    CHECK_FALSE(asked_of("Erkläre die Änderungen").asked_all);
}

TEST_CASE("user work: what the words name goes, a copy kept first", "[guards]") {
    for (const auto* all : {"discard my changes",
                            "throw away all uncommitted changes",
                            "reset everything to main",
                            "Clean up this repo"}) {
        CAPTURE(all);
        CHECK(asked_of(all).asked_all);
    }
    CHECK_FALSE(asked_of("throw away my changes to calc.py").asked_all);
    CHECK(names("delete calc.py please", "calc.py"));
    CHECK(names("remove the data dir", "data/"));
    CHECK_FALSE(names("delete a file", "a/b.txt"));
    CHECK_FALSE(names("delete notes.txt", "my notes.txt"));

    Tree t;
    lol::guards::RemovalAsked asked;
    asked.begin("explain calc.py", 0);
    asked.typed("then delete calc.py");
    t.work = *asked.applied_to(std::make_shared<const UserWork>(t.work));
    const Where where{.repo_root = t.work.root,
                      .cwd = t.cwd,
                      .scratch = t.work.root / "tmp" / "lol",
                      .user_work = &t.work};
    const auto v = inspect_command("rm calc.py", where);
    const auto* allow = std::get_if<Allow>(&v);
    REQUIRE(allow != nullptr);
    CHECK(allow->keep == std::vector<std::string>{"calc.py"});
    CHECK(t.refusal("rm 'my notes.txt'").contains("name neither these files"));
    put(t.dir, "tmp/lol/kept/calc.py", "an older copy");
    const auto note = keep_copies(*allow, where);
    REQUIRE(note.has_value());
    CHECK(note.value_or("").contains("calc.py"));
    CHECK(fs::exists(t.work.root / "tmp/lol/kept/calc.py.1"));
    CHECK(lol::test::slurp(t.dir, "tmp/lol/kept/calc.py") == "an older copy");

    asked.typed("discard my changes");
    t.work = *asked.applied_to(std::make_shared<const UserWork>(t.work));
    // kept/ is untracked and ignored: neither a restore nor a clean without -x reaches it.
    CHECK(t.refusal("git checkout -- .").empty());
    CHECK(t.refusal("rm -rf tmp/lol").contains("moved there instead of deleted"));
    const auto bulk = inspect_command("git checkout -- . && git clean -fd", where);
    const auto* kept = std::get_if<Allow>(&bulk);
    REQUIRE(kept != nullptr);
    CHECK(kept->keep.size() == 5); // every file of the user's, not three
}

TEST_CASE("user work: without a list, even all of it asked for is refused, since no copy is kept",
          "[guards]") {
    // A truncated `git status` leaves no list to copy to kept/ first: "discard my changes" then
    // must not let a bulk or shell-expanded command lose the only copy.
    Tree t;
    t.work.files.clear();
    t.work.incomplete = "git status: its output was cut at the cap";
    lol::guards::RemovalAsked asked;
    asked.begin("discard my changes", 0);
    t.work = *asked.applied_to(std::make_shared<const UserWork>(t.work));
    REQUIRE(t.work.asked_all);
    for (const auto* cmd : {"git reset --hard", "rm -rf *", "rm $f", "git checkout -- ."}) {
        INFO(cmd);
        const auto refusal = t.refusal(cmd);
        CHECK(refusal.starts_with("refused: "));
        CHECK(refusal.contains("git switch -c")); // the way that keeps it: a branch of its own
    }
}

TEST_CASE("user work: untracked files asked for are no leave to discard tracked edits",
          "[guards]") {
    CHECK(asked_of("Remove untracked files").asked_untracked);
    CHECK_FALSE(asked_of("Remove untracked files").asked_all);
    CHECK(asked_of("Remove untracked files in this repo").asked_untracked);
    CHECK_FALSE(asked_of("Remove untracked files in this repo").asked_all);
    Tree t;
    lol::guards::RemovalAsked asked;
    asked.begin("Remove untracked files", 0);
    t.work = *asked.applied_to(std::make_shared<const UserWork>(t.work));
    CHECK(t.refusal("git reset --hard").starts_with("refused: ")); // calc.py is tracked
    CHECK(t.refusal("git checkout -- .").starts_with("refused: "));
    CHECK(t.refusal("rm calc.py").starts_with("refused: "));
    CHECK(t.refusal("git clean -fd").empty()); // what they asked for
    CHECK(t.refusal("rm 'my notes.txt'").empty());
}

TEST_CASE("user work: a file the same words say to keep is kept", "[guards]") {
    Tree t;
    put(t.dir, "temp.txt", "x");
    put(t.dir, "notes.txt", "x");
    t.work.files.push_back({.path = "notes.txt", .hash = 1, .untracked = false});
    t.work.files.push_back({.path = "temp.txt", .hash = 1, .untracked = true});
    std::ranges::sort(t.work.files, {}, &UserFile::path);
    const auto base = t.work;
    for (const auto* goal : {"Remove temp.txt, but keep notes.txt",
                             "Remove temp.txt but keep notes.txt",
                             "delete temp.txt and don't delete notes.txt",
                             "discard my changes but keep notes.txt",
                             "discard my changes except notes.txt"}) {
        CAPTURE(goal);
        lol::guards::RemovalAsked asked;
        asked.begin(goal, 0);
        t.work = *asked.applied_to(std::make_shared<const UserWork>(base));
        CHECK(t.refusal("rm temp.txt").empty());
        CHECK(t.refusal("rm notes.txt").starts_with("refused: "));
        CHECK(t.refusal("git restore notes.txt").starts_with("refused: "));
        CHECK(t.refusal("git reset --hard").starts_with("refused: "));
    }
    lol::guards::RemovalAsked asked;
    asked.begin("Delete notes.txt but keep calc.py", 0);
    t.work = *asked.applied_to(std::make_shared<const UserWork>(base));
    CHECK(t.refusal("rm notes.txt").empty());
    CHECK(t.refusal("git restore calc.py").starts_with("refused: "));
}

TEST_CASE("user work: an unreadable kept/ fails the copy, it never loops", "[guards]") {
    if (::geteuid() == 0) {
        SKIP("root reads any directory");
    }
    Tree t;
    lol::guards::RemovalAsked asked;
    asked.begin("delete calc.py", 0);
    t.work = *asked.applied_to(std::make_shared<const UserWork>(t.work));
    const Where where{.repo_root = t.work.root,
                      .cwd = t.cwd,
                      .scratch = t.work.root / "tmp" / "lol",
                      .user_work = &t.work};
    const auto v = inspect_command("rm calc.py", where);
    const auto* allow = std::get_if<Allow>(&v);
    REQUIRE(allow != nullptr);
    const auto kept = t.work.root / "tmp/lol/kept";
    fs::create_directories(kept);
    fs::permissions(kept, fs::perms::owner_read | fs::perms::owner_write);
    const auto copied = keep_copies(*allow, where);
    fs::permissions(kept, fs::perms::owner_all);
    REQUIRE_FALSE(copied.has_value());
    CHECK(copied.error().contains("could not be copied"));
}

TEST_CASE("user work: a later line that keeps a file keeps it", "[guards]") {
    Tree t;
    const auto base = t.work;
    for (const auto* keep : {"don't delete calc.py", "keep calc.py"}) {
        CAPTURE(keep);
        lol::guards::RemovalAsked asked;
        asked.begin("discard my changes", 0);
        asked.typed(keep);
        t.work = *asked.applied_to(std::make_shared<const UserWork>(base));
        CHECK(t.refusal("rm calc.py").starts_with("refused: "));
        CHECK(t.refusal("git reset --hard").starts_with("refused: "));
        CHECK(t.refusal("rm 'my notes.txt'").empty()); // the rest goes, as asked
    }
}
