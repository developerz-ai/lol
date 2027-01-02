// bash (contracts § 3): no wall-clock kill. A foreground command dies only after silence_ms without
// new output and moves to the background when still running at the window, or once the user writes
// to the agent that waits for it; background commands (no silence kill unless asked) are checked
// for an instant failure, then report back through a reminder. `until` (decision 019) returns, or
// wakes the agent, at the first line that matches.

#include "lol/config/scrub.hpp"
#include "lol/guards/guards.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/git_stop.hpp"
#include "lol/tools/heavy.hpp"
#include "lol/tools/line_codes.hpp"
#include "lol/tools/listening.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/regex_guard.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/state.hpp"
#include "lol/tools/tasks.hpp"
#include "lol/tools/user_files.hpp"
#include "lol/tools/walk.hpp"
#include "lol/tools/workers.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/deferred.hpp>
#include <boost/asio/experimental/concurrent_channel.hpp>
#include <boost/asio/experimental/parallel_group.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/regex.hpp>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace lol::tools {

namespace asio = boost::asio;
using std::chrono::milliseconds;

namespace {

using Words = std::vector<std::string>;

std::string_view base_of(std::string_view w) {
    const auto slash = w.rfind('/');
    return slash == std::string_view::npos ? w : w.substr(slash + 1);
}

bool one_of(std::string_view w, std::initializer_list<std::string_view> set) {
    return std::ranges::find(set, w) != set.end();
}

bool is_shell(std::string_view name) {
    return one_of(name, {"sh", "bash", "dash", "zsh"});
}

// What runs a program that it is handed as a file.
bool interprets(std::string_view name) {
    return is_shell(name) || name.starts_with("python") ||
           one_of(name, {"node", "ruby", "php", "perl", "tsx", "ts-node"});
}

// The options of an interpreter that matter to where its program stands. Letters may stand together
// (`bash -euo pipefail`, `python3 -Bm pytest`); every other one is a switch.
struct Options {
    std::string_view own{};    // brings the program itself (`perl -pe '…'`), or runs none
    std::string_view value{};  // the next word is its value, where none is attached
    std::string_view rest{};   // all behind it in the word is its value
    std::string_view script{}; // the next word is the program (`python3 -m pytest`)
    std::vector<std::string_view> own_words{};
    std::vector<std::string_view> value_words{};
};

const Options& options_of(std::string_view interpreter) {
    static const Options kShell{
        .own = "cns", .value = "oO", .value_words = {"--rcfile", "--init-file"}};
    static const Options kPython{
        .own = "c", .value = "WX", .script = "m", .value_words = {"--check-hash-based-pycs"}};
    static const Options kRuby{.own = "ec", .value = "IrCE", .rest = "WTFKxi"};
    static const Options kPerl{.own = "eEc", .value = "I", .rest = "MmCiFxVD"};
    static const Options kPhp{.own = "rBRESlim", .value = "cdzgt", .script = "f"};
    static const Options kNode{.own = "epc",
                               .value = "rCPO",
                               .own_words = {"--eval", "--print", "--check", "--test"},
                               .value_words = {"--require",
                                               "--import",
                                               "--loader",
                                               "--experimental-loader",
                                               "--conditions",
                                               "--env-file",
                                               "--tsconfig",
                                               "--project"}};
    static const Options kCoverage{.script = "m",
                                   .value_words = {"--source",
                                                   "--rcfile",
                                                   "--omit",
                                                   "--include",
                                                   "--concurrency",
                                                   "--context",
                                                   "--data-file"}};
    return is_shell(interpreter)               ? kShell
           : interpreter.starts_with("python") ? kPython
           : interpreter == "ruby"             ? kRuby
           : interpreter == "perl"             ? kPerl
           : interpreter == "php"              ? kPhp
           : interpreter == "run"              ? kCoverage // of `coverage run`
                                               : kNode;
}

// Where the program stands that the interpreter `w[at]` runs: `tests/run.py` of `python3 -W error
// tests/run.py`, `pytest` of `python3 -m pytest`. `at` itself when it runs no file.
std::size_t script_index(const Words& w, std::size_t at) {
    const auto& known = options_of(base_of(w[at]));
    const auto or_none = [&w, at](std::size_t i) { return i < w.size() ? i : at; };
    for (auto i = at + 1; i < w.size(); ++i) {
        const std::string_view word = w[i];
        if (word == "-" || std::ranges::contains(known.own_words, word.substr(0, word.find('=')))) {
            return at;
        }
        if (word == "--") {
            return or_none(i + 1);
        }
        if (!word.starts_with('-')) {
            return word.find_first_of("<>") == std::string_view::npos ? i : at;
        }
        if (word.starts_with("--")) {
            i += std::ranges::contains(known.value_words, word) ? 1U : 0U;
            continue;
        }
        for (std::size_t k = 1; k < word.size(); ++k) {
            const char letter = word[k];
            const bool last = k + 1 == word.size();
            if (known.own.contains(letter)) {
                return at;
            }
            if (known.script.contains(letter)) {
                return last ? or_none(i + 1) : at;
            }
            if (known.value.contains(letter) || known.rest.contains(letter)) {
                i += last && known.value.contains(letter) ? 1U : 0U;
                break;
            }
        }
    }
    return at;
}

// Past the launchers in front of the program that runs: `timeout 5m`, `nice -n 5`,
// `heavy --label x`, `npx`, `uv run`, `bundle exec`, `python -m`, `ruby -Itest` and the like.
std::size_t program_index(const Words& w) {
    std::size_t i = 0;
    while (i < w.size()) {
        const auto b = base_of(w[i]);
        if (one_of(b,
                   {"timeout",
                    "nice",
                    "ionice",
                    "heavy",
                    "npx",
                    "bunx",
                    "pnpx",
                    "stdbuf",
                    "env",
                    "xargs",
                    "chronic"})) {
            for (++i; i < w.size() && w[i].starts_with('-'); ++i) {
                if (one_of(w[i],
                           {"-n",
                            "-s",
                            "-k",
                            "-c",
                            "-o",
                            "-e",
                            "-I",
                            "--label",
                            "--signal",
                            "--kill-after",
                            "--adjustment"})) {
                    ++i; // the option's value
                }
            }
            if (b == "timeout" && i < w.size()) {
                ++i; // the duration
            }
            continue;
        }
        if (i + 1 < w.size() &&
            ((one_of(b, {"uv", "poetry", "pipenv", "pdm", "hatch", "rye"}) && w[i + 1] == "run") ||
             (b == "bundle" && w[i + 1] == "exec"))) {
            i += 2;
            continue;
        }
        const bool coverage = b == "coverage" && i + 1 < w.size() && w[i + 1] == "run";
        if (coverage || interprets(b)) {
            const auto from = i + (coverage ? 1 : 0);
            if (const auto script = script_index(w, from); script != from) {
                i = script;
                continue;
            }
        }
        break;
    }
    return i;
}

// The first word after `from` that is not an option.
std::string_view operand(const Words& w, std::size_t from) {
    for (auto i = from; i < w.size(); ++i) {
        if (!w[i].starts_with('-')) {
            return w[i];
        }
    }
    return {};
}

// Where the words behind that one begin.
std::size_t past_operand(const Words& w, std::size_t from) {
    while (from < w.size() && w[from].starts_with('-')) {
        ++from;
    }
    return std::min(from + 1, w.size());
}

// A program or script named for a suite: bin/check, run_tests.sh, build.sh, `npm run typecheck`.
bool suite_name(std::string_view name) {
    static const boost::regex kWord(
        R"((^|[-_./:])(test|tests|runtests?|spec|check|verify|build|typecheck|tsc)([-_./:]|$))");
    return boost::regex_search(name.begin(), name.end(), kWord);
}

// What `path` is as a program of the repository's: `./manage.py`, `bin/dev`, `setup.py`.
bool is_script(std::string_view path) {
    return path.contains('/') ||
           std::ranges::any_of(
               std::to_array<std::string_view>({".py", ".rb", ".js", ".ts", ".php", ".pl", ".sh"}),
               [path](std::string_view ending) { return path.ends_with(ending); });
}

// `name` without what stands behind its last dot.
std::string_view stem_of(std::string_view name) {
    return name.substr(0, name.rfind('.'));
}

// A file with tests in it, run by itself: `test_api.py`, `user_test.rb`, `login.spec.ts`. Not
// `run_tests.py`, and no shell script: these run what others hold.
bool is_test_file(std::string_view name) {
    const auto stem = stem_of(name);
    return stem != name && !name.ends_with(".sh") &&
           (stem.starts_with("test_") ||
            std::ranges::any_of(std::to_array<std::string_view>(
                                    {"_test", "-test", ".test", "_spec", "-spec", ".spec"}),
                                [stem](std::string_view end) { return stem.ends_with(end); }));
}

// What runs the whole of a folder of tests: `tests/run.py`, `test/all.rb`.
bool runs_folder(std::string_view path) {
    const auto slash = path.rfind('/');
    return slash != std::string_view::npos &&
           one_of(stem_of(path.substr(slash + 1)),
                  {"run", "run_all", "all", "main", "runner", "index", "suite"}) &&
           one_of(base_of(path.substr(0, slash)), {"test", "tests", "spec"});
}

bool names_tests(std::string_view name) {
    return name.find("test") != std::string_view::npos ||
           name.find("spec") != std::string_view::npos;
}

// A test run aimed at one file, one filter or one named test is small; the whole suite is heavy.
Weight test_run(const Words& w, std::size_t args_from) {
    std::size_t targets = 0;
    for (auto i = args_from; i < w.size(); ++i) {
        const std::string_view a = w[i];
        if (one_of(a,
                   {"-k",
                    "-R",
                    "-run",
                    "--run",
                    "-t",
                    "--filter",
                    "--testNamePattern",
                    "--test",
                    "--grep",
                    "-g"})) {
            return Weight::small;
        }
        // An option whose value is a place, a config or a count, or one that only excludes
        // (ctest -E, -LE): its value is no target, and alone it still runs the whole suite.
        if (one_of(
                a,
                {"--test-dir", "--preset",     "-C", "--build-config",  "-j",        "--parallel",
                 "-L",         "-LE",          "-E", "--exclude-regex", "-O",        "--output-log",
                 "--timeout",  "--repeat",     "-c", "--config",        "--rootdir", "-p",
                 "-n",         "--maxWorkers", "-w"})) {
            ++i;
            continue;
        }
        if (a.find_first_of("<>") != std::string_view::npos) {
            if (a.ends_with('>') || a.ends_with('<')) {
                ++i; // `> out.log`: the next word is where output goes, not a target
            }
            continue;
        }
        if (a.starts_with('-') ||
            std::ranges::all_of(a, [](char c) { return c >= '0' && c <= '9'; })) {
            continue; // an option, or what is left of `2>&1` once `&` split it
        }
        if (a.find("...") != std::string_view::npos || a == "." || a == "./") {
            return Weight::heavy; // every package below
        }
        ++targets;
    }
    return targets == 1 ? Weight::small : Weight::heavy;
}

// Whether `prog` with `args` only answers a question and does none of its work: `ninja -t
// commands`, `make -n`, `ctest -N`, `cargo --version`. It needs no slot, and nothing was checked by
// it.
bool only_answers(std::string_view prog, std::span<const std::string> args) {
    const auto words = args.first(static_cast<std::size_t>(
        std::ranges::find_if(args, [](const std::string& a) { return a.contains('>'); }) -
        args.begin())); // up to a redirect
    const auto asked = [words](std::initializer_list<std::string_view> options) {
        return std::ranges::any_of(words, [&options](std::string_view a) {
            return one_of(a.substr(0, a.find('=')), options);
        });
    };
    // As the last word, and no option's value: `-h db.local` names a host, `--version 1.2` what to
    // build, `-k --help` a test.
    const bool helps = !words.empty() && one_of(words.back(), {"-h", "--help", "--version"}) &&
                       (words.size() == 1 || !words[words.size() - 2].starts_with('-'));
    return helps || (prog == "ninja" && asked({"-t", "-n"})) ||
           (one_of(prog, {"make", "gmake"}) &&
            asked({"-n", "--dry-run", "--just-print", "--recon"})) ||
           (prog == "ctest" && asked({"-N", "--show-only"})) ||
           (one_of(prog, {"pytest", "py.test"}) && asked({"--collect-only", "--co"})) ||
           (one_of(prog, {"gradle", "gradlew"}) && asked({"-v", "--dry-run"})) ||
           (one_of(prog, {"mvn", "mvnw"}) && asked({"-v"})) ||
           (prog == "tsc" && words.size() == 1 && asked({"-v"})); // `tsc -b -v`: a verbose build
}

bool only_answers(const Words& w) {
    const auto p = program_index(w);
    return p < w.size() && only_answers(base_of(w[p]), std::span{w}.subspan(p + 1));
}

// A program that runs what it is told by name: `just test`, `rails test`, `./manage.py test`.
Weight task_run(const Words& w, std::size_t p) {
    const auto prog = base_of(w[p]);
    auto name = operand(w, p + 1);
    auto args = past_operand(w, p + 1);
    if (!one_of(prog, {"just",  "task",  "rake",  "rails",  "artisan", "composer", "lein",
                       "stack", "cabal", "dune",  "meson",  "ant",     "scons",    "invoke",
                       "inv",   "nx",    "turbo", "moon",   "pants",   "rebar3",   "gleam",
                       "gulp",  "grunt", "mage",  "crystal"})) {
        // Of a script only the bare word: `./deploy.sh build-7` names what it deploys.
        const bool asked =
            is_script(w[p]) && one_of(name, {"test", "tests", "spec", "check", "verify", "build"});
        return !asked ? Weight::light : names_tests(name) ? test_run(w, args) : Weight::heavy;
    }
    if (prog == "rake" && p + 1 == w.size()) {
        return Weight::heavy; // its default task: the tests
    }
    if (one_of(name, {"run", "run-script", "run-many", "affected"})) {
        name = operand(w, args);
        args = past_operand(w, args);
    }
    if (prog == "rebar3" && one_of(name, {"eunit", "ct"})) {
        return test_run(w, args);
    }
    if (!suite_name(name)) {
        return name == "compile" ? Weight::heavy : Weight::light;
    }
    return names_tests(name) ? test_run(w, args) : Weight::heavy;
}

Weight weigh_one(const Words& w) {
    const auto p = program_index(w);
    if (p >= w.size()) {
        return Weight::light;
    }
    const auto prog = base_of(w[p]);
    // The shell's own `test` (spelled bare: `bin/test` is a script) and the readers: their
    // arguments may say "test" or "build".
    if (one_of(w[p],
               {"test",
                "[",
                "[[",
                "echo",
                "printf",
                "cat",
                "grep",
                "rg",
                "ls",
                "find",
                "git",
                "sed",
                "awk",
                "head",
                "tail",
                "wc"})) {
        return Weight::light;
    }
    const auto sub = operand(w, p + 1);
    // Behind it: a launcher in front may have the same word (`uv run vitest run`).
    const auto past_sub = past_operand(w, p + 1);
    if (one_of(prog, {"playwright", "cypress", "vitest", "newman", "k6"})) {
        const bool runs = one_of(sub, {"test", "run"});
        if (!runs && prog != "vitest") {
            return Weight::light; // `playwright install` fetches a browser
        }
        return test_run(w, runs ? past_sub : p + 1);
    }
    if (one_of(prog, {"node", "hurl"})) { // with `--test`; of `node a.js` the program is `a.js`
        const auto tests = std::ranges::find(w, "--test");
        return tests == w.end() ? Weight::light
                                : test_run(w, static_cast<std::size_t>(tests - w.begin()) + 1);
    }
    if (prog == "unittest" && sub == "discover") {
        return Weight::heavy;
    }
    if (one_of(prog, {"pytest", "py.test", "unittest", "nose2",     "nosetests", "jest", "mocha",
                      "ava",    "karma",   "rspec",    "pest",      "phpunit",   "bats", "behave",
                      "busted", "robot",   "cucumber", "gotestsum", "prove",     "ctest"})) {
        return test_run(w, p + 1);
    }
    if (one_of(prog,
               {"make",
                "gmake",
                "ninja",
                "tsc",
                "mvn",
                "mvnw",
                "gradle",
                "gradlew",
                "bazel",
                "bazelisk",
                "sbt",
                "tox",
                "nox",
                "msbuild",
                "xcodebuild"})) {
        return Weight::heavy;
    }
    if (prog == "cmake") {
        return std::ranges::find(w, "--build") != w.end() ? Weight::heavy : Weight::light;
    }
    if (one_of(prog, {"cargo", "go", "dotnet", "swift", "mix", "zig", "deno", "flutter", "dart"})) {
        if (sub == "test") {
            return test_run(w, past_sub);
        }
        return one_of(sub, {"build", "check", "bench", "clippy", "vet", "compile", "nextest"})
                   ? Weight::heavy
                   : Weight::light;
    }
    if (one_of(prog, {"npm", "pnpm", "yarn", "bun"})) {
        if (sub == "test" || sub == "t") {
            return test_run(w, past_sub);
        }
        // `npm run test:unit` runs a whole script: never known to be one file
        const auto script = sub == "run" ? operand(w, past_sub) : sub;
        return suite_name(script) ? Weight::heavy : Weight::light;
    }
    if (is_test_file(prog)) {
        return Weight::small;
    }
    if (suite_name(prog)) {
        return names_tests(prog) ? test_run(w, p + 1) : Weight::heavy;
    }
    if (runs_folder(w[p])) {
        return Weight::heavy;
    }
    return task_run(w, p);
}

// What looks, and programs beside it that never touch a file of the checkout: see proves_nothing().
// These of them do, always or with one of the options (a letter: also among others, `sed -ni`).
struct Writer {
    std::string_view name;
    std::string_view options{};
};

constexpr auto kWriters = std::to_array<Writer>({
    {.name = "source"},
    {.name = "."},
    {.name = "tee"},
    {.name = "mkdir"},
    {.name = "rmdir"},
    {.name = "rm"},
    {.name = "cp"},
    {.name = "mv"},
    {.name = "ln"},
    {.name = "touch"},
    {.name = "chmod"},
    {.name = "chown"},
    {.name = "tar"},
    {.name = "unzip"},
    {.name = "wget"},
    {.name = "scp"},
    {.name = "rsync"},
    {.name = "docker"},
    {.name = "podman"},
    {.name = "curl", .options = "o O --output --remote-name --remote-name-all"},
    {.name = "fd", .options = "x X --exec --exec-batch"},
    {.name = "find", .options = "-delete -exec -execdir -ok -okdir -fprint -fprintf -fls"},
    {.name = "sed", .options = "i --in-place"},
    {.name = "sort", .options = "o --output"},
    {.name = "tree", .options = "o"},
    {.name = "yq", .options = "i --inplace"},
});

// The verbs of git that leave the files of the checkout as they are.
constexpr auto kGitKeeps = std::to_array<std::string_view>(
    {"add",    "blame",  "branch",  "cat-file", "commit",    "config",   "describe",
     "diff",   "fetch",  "grep",    "log",      "ls-files",  "ls-tree",  "merge-base",
     "push",   "reflog", "remote",  "rev-list", "rev-parse", "shortlog", "show",
     "status", "tag",    "version", "show-ref", "ls-remote", "notes",    "check-ignore"});

} // namespace

bool proves_nothing(std::string_view program) {
    // The shell's own, what looks, what moves files, other processes, other machines.
    static constexpr auto kOthers = std::to_array<std::string_view>(
        {"for",      "case",     "done",     "fi",      "esac",   "}",       "cd",       "pushd",
         "popd",     "set",      "unset",    "exit",    "true",   "false",   ":",        "echo",
         "printf",   "export",   "readonly", "read",    "source", ".",       "test",     "[",
         "[[",       "wait",     "sleep",    "cat",     "head",   "tail",    "less",     "grep",
         "egrep",    "rg",       "ls",       "tree",    "find",   "fd",      "sed",      "awk",
         "sort",     "uniq",     "tr",       "cut",     "column", "nl",      "wc",       "seq",
         "date",     "tee",      "diff",     "cmp",     "stat",   "file",    "du",       "df",
         "jq",       "yq",       "which",    "type",    "env",    "pwd",     "basename", "dirname",
         "realpath", "readlink", "uname",    "git",     "gh",     "glab",    "mkdir",    "rmdir",
         "rm",       "cp",       "mv",       "ln",      "touch",  "chmod",   "chown",    "tar",
         "unzip",    "ps",       "pgrep",    "pkill",   "kill",   "killall", "lsof",     "ss",
         "curl",     "wget",     "ssh",      "scp",     "rsync",  "nc",      "ping",     "dig",
         "psql",     "docker",   "podman",   "kubectl", "hash",   "command"}); // `command -v`
    return std::ranges::contains(kOthers, program);
}

bool changes_no_file(std::span<const std::string> command) {
    if (command.empty()) {
        return true;
    }
    const auto program = base_of(command[0]);
    if (program == "git") {
        std::size_t at = 1;
        while (at < command.size() && command[at].starts_with('-')) {
            at += one_of(command[at], {"-C", "-c"}) ? 2U : 1U;
        }
        return at >= command.size() || std::ranges::contains(kGitKeeps, command[at]);
    }
    if (program == "gh" || program == "glab") { // they talk to the forge, but for these
        return std::ranges::none_of(command, [](std::string_view word) {
            return one_of(word, {"checkout", "clone", "fork", "download", "sync", "develop"});
        });
    }
    const auto* const writer = std::ranges::find(kWriters, program, &Writer::name);
    if (!proves_nothing(program) || (writer != kWriters.end() && writer->options.empty())) {
        return false;
    }
    const auto asks = [writer](std::string_view word) {
        const auto name = word.substr(0, word.find('='));
        const bool letters = name.starts_with('-') && !name.starts_with("--");
        return std::ranges::any_of(
            std::views::split(writer->options, ' '), [name, letters](const auto part) {
                const std::string_view option(part);
                return option.size() == 1 ? letters && name.contains(option) : option == name;
            });
    };
    return writer == kWriters.end() || std::ranges::none_of(command.subspan(1), asks);
}

Weight weigh(std::string_view command, std::span<const std::string> gate_commands) {
    auto worst = Weight::light;
    std::string questions; // the commands of the line that only answer one, a line each
    std::string works;
    for (const auto& words : guards::command_words(command)) {
        const bool asks = only_answers(words);
        for (const auto& word : words) {
            (asks ? questions : works) += word + ' ';
        }
        (asks ? questions : works) += '\n';
        worst = asks ? worst : std::max(worst, weigh_one(words));
    }
    // A gate named by questions alone (`bin/check --help | head`) does not run.
    const bool gated = std::ranges::any_of(gate_commands, [&](const std::string& gate) {
        return !gate.empty() && command.contains(gate) &&
               (works.contains(gate) || !questions.contains(gate));
    });
    return gated ? Weight::heavy : worst;
}

namespace {

// How a line stands in the external queue that puts a command of its own behind it (`heavy --mb
// 16000 make`): as it asked there, of several with the first label and the most memory. Nothing
// where it does not, and the error is what stands for a number that only the shell knows.
std::expected<std::optional<Words>, std::string> own_queue(std::string_view command) {
    bool calls = false;
    std::string label;
    unsigned memory = 0;
    for (const Words& w : guards::command_words(command)) {
        if (w.empty() || w.front() != "heavy") {
            continue;
        }
        calls = true;
        for (std::size_t i = 1; i + 1 < w.size() && (w[i] == "--label" || w[i] == "--mb"); i += 2) {
            const auto& value = w[i + 1];
            if (w[i] == "--label") {
                label = label.empty() ? value : label;
                continue;
            }
            unsigned asked = 0;
            const auto* const end = value.data() + value.size();
            const auto read = std::from_chars(value.data(), end, asked);
            if (read.ptr != end || read.ec != std::errc{}) { // the second: more than fits
                return std::unexpected(value);
            }
            memory = std::max(memory, asked);
        }
    }
    if (!calls) {
        return std::optional<Words>{};
    }
    Words queue{"heavy", "--label", label.empty() ? "lol" : label};
    if (memory > 0) {
        queue.insert(queue.end(), {"--mb", std::to_string(memory)});
    }
    return queue;
}

// What such a call does in a line that stands behind that queue as a whole: it runs the command. A
// second place in a queue of one would wait for the first. An option without its value is refused
// there, too.
constexpr std::string_view kNoSecondQueue =
    R"(heavy() { while :; do case ${1-} in --label|--mb) shift 2 || )"
    R"({ echo "heavy: $1 needs a value" >&2; return 64; };; --) shift; break;; )"
    R"(-*) shift;; *) break;; esac; done; "$@"; }; )";

constexpr std::size_t kTailLines = 20;
constexpr std::size_t kTailBytes = 3000;
constexpr std::size_t kNameBytes = 80;

// What a background command is called when the model gave it no description: how it starts.
std::string name_of(std::string_view command) {
    command.remove_prefix(std::min(command.size(), command.find_first_not_of(" \t\n")));
    const auto line = command.substr(0, command.find('\n'));
    if (line.size() <= kNameBytes) {
        return std::string(line);
    }
    // After a whole word: half a key is one no redaction knows.
    const auto gap = line.find_last_of(" \t", kNameBytes);
    return std::string(line.substr(0, gap == std::string_view::npos ? 0 : gap)) + " …";
}

// Kills the foreground job when the call ends any way but "moved to the background" (cancel,
// exception): no command outlives the tool call that owned it.
class ForegroundLease {
public:
    explicit ForegroundLease(std::shared_ptr<Job> job) : job_(std::move(job)) {}

    ForegroundLease(const ForegroundLease&) = delete;
    ForegroundLease& operator=(const ForegroundLease&) = delete;
    ForegroundLease(ForegroundLease&&) = delete;
    ForegroundLease& operator=(ForegroundLease&&) = delete;

    ~ForegroundLease() {
        if (job_ && !job_->settled()) {
            job_->kill("cancelled");
        }
    }

    void release() noexcept { job_.reset(); }

private:
    std::shared_ptr<Job> job_;
};

bool runs_a_check(const Words& command, std::span<const std::string> gate_commands) {
    std::string line;
    for (const auto& word : command) {
        line += (line.empty() ? "" : " ") + word;
    }
    return !only_answers(command) &&
           (weigh_one(command) != Weight::light ||
            std::ranges::any_of(gate_commands, [&line](const std::string& gate) {
                return !gate.empty() && line.starts_with(gate);
            }));
}

// A check, or what may be one that lol does not know: `./accept`, `zspec run`. `command`: from its
// program on.
bool may_check(const Words& command, std::span<const std::string> gate_commands) {
    const auto p = program_index(command);
    return runs_a_check(command, gate_commands) ||
           (p < command.size() && !only_answers(command) && !proves_nothing(base_of(command[p])));
}

// Several commands, and one of them may be a check: how each ended is worth a row.
bool may_hide_a_check(std::string_view line, std::span<const std::string> gate_commands) {
    const auto parsed = guards::parse_commands(line);
    const auto one_may = [gate_commands](const Words& words) {
        const auto from = static_cast<std::ptrdiff_t>(guards::command_index(words));
        return may_check({words.begin() + from, words.end()}, gate_commands);
    };
    return parsed.commands.size() > 1 &&
           (std::ranges::any_of(parsed.commands, one_may) ||
            std::ranges::any_of(parsed.inside, [&one_may](const std::string& lines) {
                return std::ranges::any_of(guards::simple_commands(lines), one_may);
            }));
}

// `pipe_codes`: a line whose last pipe had more than one command also says how each of them ended,
// as the last line of the output. Its own exit code is the last command's alone: `make test | tail`
// ends with 0 however the tests went. What may be a check and stands further ahead on the line has
// the codes of the whole line told (line_codes.hpp).
// `prelude`: what stops it before git commits or pushes (git_stop.hpp).
std::string wrap(std::string_view command,
                 bool pipe_codes,
                 std::span<const std::string> gate_commands,
                 std::string_view prelude) {
    // fd 3 carries the final cwd back without touching the model-visible output. An EXIT trap,
    // so `cd sub; exit 0` reports it too; bash keeps the command's own exit status.
    constexpr std::string_view kCodes =
        R"(__lol_p=("${PIPESTATUS[@]}"); IFS=" "; )"
        R"([ -n "${__lol+x}" ] && __lol_p=("${__lol[@]:1}"); )"
        R"([ ${#__lol_p[@]} -gt 1 ] && echo "[exit codes of the pipe: ${__lol_p[*]}]"; )";
    // The command runs in an `eval`, and once that has ended bash has forgotten the pipe: a last
    // line reads its codes and exits with the command's own. A here-document without its end, or a
    // last backslash, would take that line for its own.
    constexpr std::string_view kLast = "\n__lol=(\"$?\" \"${PIPESTATUS[@]}\"); exit \"$__lol\"";
    // Not after an `exec > run.log`: the row would be a line of the user's own file.
    pipe_codes = pipe_codes && !moves_its_output(command);
    const bool last = pipe_codes && !guards::ends_in_heredoc(command) && !command.ends_with('\\');
    const auto is_check = [gate_commands](const Words& words) {
        return may_check(words, gate_commands);
    };
    const auto noted = last ? note_codes(command, is_check) : std::string();
    return std::format("trap '{}pwd -P >&3 2>/dev/null' EXIT; {}{}\n{}{}",
                       !pipe_codes     ? std::string_view()
                       : noted.empty() ? kCodes
                                       : kSayCodes,
                       prelude,
                       noted,
                       command,
                       last ? kLast : std::string_view());
}

asio::awaitable<std::string> log_note_of(const std::shared_ptr<Job>& job) {
    co_return co_await asio::co_spawn(
        job->strand(),
        [](std::shared_ptr<Job> j) -> asio::awaitable<std::string> {
            co_return j->output().log_note();
        }(job),
        asio::use_awaitable);
}

asio::awaitable<std::string> tail_of(const std::shared_ptr<Job>& job) {
    co_return co_await asio::co_spawn(
        job->strand(),
        // parameters, not captures: the coroutine frame owns them (the lambda dies first)
        [](std::shared_ptr<Job> j) -> asio::awaitable<std::string> {
            co_return j->output().tail_text(kTailLines, kTailBytes);
        }(job),
        asio::use_awaitable);
}

asio::awaitable<std::uint64_t> bytes_of(const std::shared_ptr<Job>& job) {
    co_return co_await asio::co_spawn(
        job->strand(),
        [](std::shared_ptr<Job> j) -> asio::awaitable<std::uint64_t> {
            co_return j->output().raw_bytes();
        }(job),
        asio::use_awaitable);
}

// How the foreground wait for a command ended, beside what its job says.
struct Front {
    Job::Waited job;
    std::string serving{};   // the addresses a quiet command listens on: a server
    bool user_wrote = false; // a line of the user's waits for the agent
};

// The foreground wait: the command settled, `until` matched, the window passed, or the user wrote
// and the command did not end soon after. With `watch`, also once the command says nothing for a
// whole server_check and listens on a port. Such a command ends only when someone stops it; it was
// waited for until the silence killed it, two minutes for a server that had been ready since the
// first second.
asio::awaitable<Front> wait_in_front(std::shared_ptr<Job> job, const Ctx& ctx, bool watch) {
    const auto& svc = ctx.services;
    const auto& user = ctx.user;
    // Weak: the last such call may come when the job is long gone.
    const auto listening = user.listen ? user.listen([weak = std::weak_ptr(job)] {
        if (const auto held = weak.lock()) {
            held->look_again();
        }
    })
                                       : nullptr;
    const auto until = std::chrono::steady_clock::now() + svc.bash.foreground_window;
    std::uint64_t before = 0;
    for (;;) {
        const auto left = std::chrono::ceil<milliseconds>(until - std::chrono::steady_clock::now());
        const auto limit = watch ? std::min(left, svc.bash.server_check) : left;
        auto waited = co_await job->wait_for(limit, user.waiting);
        if (waited.called_off) {
            waited = co_await job->wait_for(svc.bash.line_grace);
            if (!waited.settled && !waited.matched && !user.waiting()) {
                continue; // they took it back
            }
            co_return Front{.job = waited, .user_wrote = true};
        }
        if (waited.settled || waited.matched || std::chrono::steady_clock::now() >= until) {
            co_return Front{.job = waited};
        }
        const auto now = co_await bytes_of(job);
        if (std::exchange(before, now) != now) {
            continue;
        }
        const auto addresses =
            co_await offload(svc.blocking, [pgid = job->pgid()](const std::stop_token&) {
                return listening_on(pgid);
            });
        std::string serving;
        for (const auto& each : addresses) {
            serving += (serving.empty() ? "" : ", ") + each;
        }
        if (!serving.empty()) {
            co_return Front{.job = waited, .serving = std::move(serving)};
        }
    }
}

using Leased = std::expected<std::unique_ptr<HeavyLease>, std::string>;

// Returns once a line of the user's waits.
asio::awaitable<void> line_of(const UserLines& user) {
    using Bell = asio::experimental::concurrent_channel<void(boost::system::error_code)>;
    // One ring is enough, and one that comes between the look and the wait is kept.
    const auto bell = std::make_shared<Bell>(co_await asio::this_coro::executor, 1);
    const auto listening =
        user.listen([bell] { (void)bell->try_send(boost::system::error_code{}); });
    while (!user.waiting()) {
        co_await bell->async_receive(asio::use_awaitable);
    }
}

// A slot of lol's queue, or nothing once the user has written: the place in the queue is given up.
asio::awaitable<std::optional<Leased>> slot_or_line(asio::awaitable<Leased> pending,
                                                    const UserLines& user) {
    if (!user.waiting || !user.listen) {
        co_return co_await std::move(pending);
    }
    const auto ex = co_await asio::this_coro::executor;
    // Whichever ends first, also by a failure: `||` would go on waiting for the line then.
    auto awaited = co_await asio::experimental::make_parallel_group(
                       asio::co_spawn(ex, std::move(pending), asio::deferred),
                       asio::co_spawn(ex, line_of(user), asio::deferred))
                       .async_wait(asio::experimental::wait_for_one(), asio::use_awaitable);
    auto& [order, no_slot, got, no_line] = awaited;
    if (!no_slot) {
        co_return std::move(got); // a slot that came with the line is not given back
    }
    if (order[0] == 1 && !no_line) {
        co_return std::nullopt;
    }
    std::rethrow_exception(no_slot); // the queue failed, or an Esc ended both
}

// A slot for `line` (slot_or_line), and the user is told while it waits for one.
asio::awaitable<std::optional<Leased>>
stand_in_line(HeavyGate& gate, Weight weight, std::string line, const Ctx& ctx) {
    const auto& tell = ctx.services.on_heavy_wait;
    const auto told = std::make_shared<bool>(false);
    OnHeavyWait waits;
    if (tell) {
        waits = [&tell, &agent = ctx.agent.name, line, told](const HeavyWait& wait) {
            *told = true;
            tell(agent, line, wait, true);
        };
    }
    auto pending = weight == Weight::small ? gate.acquire_small(line, std::move(waits))
                                           : gate.acquire(line, std::move(waits));
    std::optional<Leased> got;
    std::exception_ptr failed;
    try {
        got = co_await slot_or_line(std::move(pending), ctx.user);
    } catch (...) {
        failed = std::current_exception();
    }
    // Here, and by no destructor: one runs for a frame that lol's end throws away, too, and whoever
    // was told is gone by then.
    if (*told) {
        tell(ctx.agent.name, line, {.gave_up = !got || !*got}, false);
    }
    if (failed) {
        std::rethrow_exception(failed);
    }
    co_return got;
}

// How lol knows that a command behind an external `heavy` has begun: its shell writes to a file.
class BeginMark {
public:
    // The shell's part, in front of the line. The name comes in a variable of its environment.
    static constexpr std::string_view kWrite =
        R"({ echo >|"$__LOL_BEGIN"; } 2>/dev/null; unset __LOL_BEGIN; )";

    [[nodiscard]] static std::expected<std::shared_ptr<BeginMark>, std::string>
    make(const std::filesystem::path& dir) {
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        auto name = (dir / "begin-XXXXXX").string();
        const UniqueFd made(ec ? -1 : ::mkostemp(name.data(), O_CLOEXEC));
        if (!made) {
            return std::unexpected(std::format(
                "{}: {}", name, ec ? ec.message() : std::generic_category().message(errno)));
        }
        return std::shared_ptr<BeginMark>(new BeginMark(std::move(name)));
    }

    BeginMark(const BeginMark&) = delete;
    BeginMark& operator=(const BeginMark&) = delete;
    BeginMark(BeginMark&&) = delete;
    BeginMark& operator=(BeginMark&&) = delete;

    ~BeginMark() {
        std::error_code gone;
        std::filesystem::remove(file_, gone);
    }

    [[nodiscard]] std::string variable() const { return "__LOL_BEGIN=" + file_.string(); }

    // How long ago, or nothing so far. Just now when the file is gone: nobody could say it any
    // more, and a command that is stuck would be waited for without an end.
    [[nodiscard]] std::optional<milliseconds> written() const {
        std::error_code gone;
        if (std::filesystem::file_size(file_, gone) == 0) {
            return std::nullopt;
        }
        const auto at = std::filesystem::last_write_time(file_, gone);
        const auto ago = std::filesystem::file_time_type::clock::now() - at;
        return gone ? milliseconds(0) : std::max(floor<milliseconds>(ago), milliseconds(0));
    }

private:
    explicit BeginMark(std::filesystem::path file) : file_(std::move(file)) {}

    std::filesystem::path file_;
};

// `until` as a line matcher, or why the pattern cannot be one (a broken or runaway regex).
std::expected<std::function<bool(std::string_view)>, std::string>
until_matcher(std::string_view pattern) {
    if (pattern.empty()) {
        return std::unexpected(std::string("until is empty: give a regex for the ready line, as "
                                           "until: \"Listening on\""));
    }
    if (auto safe = search::check_regex(pattern); !safe) {
        return std::unexpected(std::format("until: {}", safe.error()));
    }
    try {
        auto re = std::make_shared<const boost::regex>(pattern.begin(), pattern.end());
        return [re](std::string_view line) {
            return boost::regex_search(line.begin(), line.end(), *re);
        };
    } catch (const boost::regex_error& e) {
        return std::unexpected(std::format("until is not a valid regex: {}", e.what()));
    }
}

// Whether `dir` (as `pwd -P` gives it) lies in the repo; outside one, everywhere is as good.
bool in_repo(const std::filesystem::path& dir, const std::filesystem::path& repo_root) {
    std::error_code ec;
    return repo_root.empty() ||
           search::within(dir.lexically_normal(), std::filesystem::weakly_canonical(repo_root, ec));
}

ToolResult finished(const Job& job, Ctx& ctx) {
    const auto& r = job.result();
    auto text = render_job(job);
    if (r.cwd && std::filesystem::is_directory(*r.cwd)) {
        if (in_repo(*r.cwd, ctx.repo_root)) {
            // `cd docs && ls`: a `make test` of the next call found no Makefile, and nothing had
            // said why.
            if (std::error_code ec; !std::filesystem::equivalent(*r.cwd, ctx.cwd, ec)) {
                text += std::format("\n[cwd is now {}, for the later calls too]", r.cwd->string());
            }
            ctx.cwd = *r.cwd;
        } else {
            // A relative path in any later call means the repo: a `write README.md` after a `cd
            // /tmp` five calls ago left the repo's README as it was, and nothing said so.
            text += std::format("\n[cwd is back at {}: a cd out of the repo lasts one command]",
                                ctx.cwd.string());
        }
    }
    return r.exit_code == 0 ? ok(std::move(text)) : fail(std::move(text));
}

// A background task's `until` match, pushed as a reminder: the agent wakes on readiness.
void remind_on_match(Job& job, const std::string& id, const Ctx& ctx) {
    job.on_matched([id, notify = ctx.agent.reminders](std::string_view line) {
        notify->push(std::format("task {} matched: {}", id, line));
    });
}

// What to do about a command that the system does not start for its length: 128 KB on Linux, a
// megabyte on macOS. Empty: it failed for another reason.
std::string too_long(std::string_view command, std::string_view error) {
    constexpr std::size_t kNearly = 100UZ * 1000; // with less, the environment is what is too long
    if (command.size() < kNearly || !error.contains(std::generic_category().message(E2BIG))) {
        return {};
    }
    return std::format(". The command has {} KB, more than the system takes in one: put the long "
                       "text in a file with `write`, then run a short command that reads it.",
                       command.size() / 1000);
}

asio::awaitable<ToolResult> run_bash(const Args& args, Ctx& ctx, std::int64_t started) {
    const std::string command(args.at("command").as_string());
    if (command.find_first_not_of(" \t\n") == std::string::npos) {
        co_return fail("command is empty");
    }
    std::function<bool(std::string_view)> until;
    if (args.contains("until")) {
        auto matcher = until_matcher(args.at("until").as_string());
        if (!matcher) {
            co_return fail(std::move(matcher.error()));
        }
        until = std::move(*matcher);
    }
    auto& svc = ctx.services;
    auto user_work = svc.user_work ? svc.user_work() : nullptr;
    const bool background = args.contains("background") && args.at("background").as_bool();
    const auto* const known = svc.known();
    // A readiness loop is allowed where it cannot block the agent: in the background, or behind
    // `until`.
    guards::Where where{.repo_root = ctx.repo_root,
                        .cwd = ctx.cwd,
                        .scratch = ctx.scratch_dir,
                        .user_work = user_work.get(),
                        .background = background || static_cast<bool>(until),
                        .known = known};
    auto env = child_environment({.strip = svc.secret_env,
                                  .set = {std::format("LOL_SESSION_ID={}", ctx.session_id),
                                          std::format("LOL_TOOL_CALL_ID={}", ctx.call_id)}});
    auto verdict = guards::inspect_command(command, where);
    // The record is as old as the request: what of it was committed since, no command can lose. Git
    // is asked only where it matters, and right before the command.
    std::string not_known; // why git did not say
    const auto* const allowed = std::get_if<guards::Allow>(&verdict);
    if (user_work && (allowed == nullptr || !allowed->keep.empty())) {
        auto left = co_await still_uncommitted(ctx, user_work, env);
        if (!left) {
            not_known =
                std::format("\n[which of the user's files are committed by now is not known: "
                            "{}]",
                            left.error());
        } else if (*left != user_work) {
            user_work = std::move(*left);
            where.user_work = user_work.get();
            verdict = guards::inspect_command(command, where);
        }
    }
    const auto stops = guards::git_stops(command, known);
    const auto* const redirect = std::get_if<guards::Redirect>(&verdict);
    if (const auto& why = redirect != nullptr ? redirect->message : stops.refusal; !why.empty()) {
        // Said last, too: after a refusal in the middle of a line an agent went to look which of
        // its steps had run.
        co_return fail(why + not_known + "\nNothing of this call ran.");
    }
    // Before anything is done for it: one past the cap ran for a second, and was ended in the
    // middle of it. Only a look here: what waits in the heavy queue takes no place from others.
    if (background) {
        if (const auto free = svc.tasks.reserve(); !free) {
            co_return fail(free.error());
        }
    }
    // A loss of the user's files that may happen: a copy first, named in the result.
    std::string kept;
    if (const auto* a = std::get_if<guards::Allow>(&verdict)) {
        auto copied = guards::keep_copies(*a, where);
        if (!copied) {
            co_return fail(std::move(copied.error()));
        }
        kept = std::move(*copied);
        if (std::ranges::any_of(a->keep, [&user_work](const std::string& file) {
                const auto* entry = user_work->find(file);
                return entry == nullptr || !entry->untracked;
            })) {
            auto index = co_await keep_index(ctx, user_work->root, env);
            if (!index) {
                co_return fail(std::move(index.error()));
            }
            if (!index->empty()) {
                kept += (kept.empty() ? "" : "; ") + *index;
            }
        }
    }
    std::shared_ptr<GitStop> stop;
    if (!stops.programs.empty()) {
        auto made = GitStop::open(svc.executor,
                                  {.dir = ctx.scratchpad.empty() ? ctx.scratch_dir : ctx.scratchpad,
                                   .env = env,
                                   .hooks = {.on_spawn = svc.on_spawn, .on_exit = svc.on_exit},
                                   .scrubber = svc.scrubber,
                                   .since = started,
                                   .longest = svc.bash.git_stop});
        if (!made) {
            co_return fail(std::format("not run: lol could not make what stops the call before git "
                                       "commits or pushes, to check for secrets ({}).",
                                       made.error()));
        }
        stop = std::move(*made);
    }

    const auto weight = weigh(command, svc.bash.gate_commands);
    const bool heavy = weight != Weight::light;
    // In front of a line that calls it by itself, too: only then lol knows when the wait is over.
    std::optional<Words> queue;
    if (svc.bash.external_heavy) {
        auto asked = own_queue(command);
        if (!asked) {
            co_return fail(std::format("not run: in `heavy --mb {}` write the number itself. The "
                                       "line as a whole waits for that much memory, before its "
                                       "shell could say what it is.",
                                       asked.error()));
        }
        queue = std::move(*asked);
    }
    const bool calls = queue.has_value();
    const bool behind = calls || (svc.bash.external_heavy && weight == Weight::heavy);
    // Not in its own argv: `pkill -f <pattern>` matched the line it stood in, and ended the call.
    env.push_back("__LOL_RUN=" + wrap(command,
                                      heavy || may_hide_a_check(command, svc.bash.gate_commands),
                                      svc.bash.gate_commands,
                                      std::string(calls ? kNoSecondQueue : "") +
                                          (stop ? stop->prelude(stops) : "")));
    std::string run = R"(eval "unset __LOL_RUN; $__LOL_RUN")";
    std::vector<std::string> argv{"bash", "-c"};
    std::unique_ptr<HeavyLease> lease;
    std::chrono::steady_clock::duration waited_in_queue{};
    std::shared_ptr<BeginMark> mark;
    if (behind) {
        auto made = BeginMark::make(ctx.scratchpad.empty() ? ctx.scratch_dir : ctx.scratchpad);
        if (!made) {
            co_return fail(std::format("not run: lol could not make the file that tells when the "
                                       "command leaves the queue of `heavy` ({}).",
                                       made.error()));
        }
        mark = std::move(*made);
        env.push_back(mark->variable());
        run.insert(0, BeginMark::kWrite);
        const auto stands = std::move(queue).value_or(Words{"heavy", "--label", "lol"});
        argv.insert(argv.begin(), stands.begin(), stands.end());
    } else if (heavy && svc.heavy != nullptr && !svc.bash.external_heavy) {
        const auto queued = std::chrono::steady_clock::now();
        // What others that wait for it are told of this one: scrubbed before it is cut.
        auto got = co_await stand_in_line(
            *svc.heavy, weight, name_of(config::scrubbed(command, known)), ctx);
        waited_in_queue = std::chrono::steady_clock::now() - queued;
        if (!got) {
            auto gave_up = fail("not started: the user wrote to you while this waited in the heavy "
                                "queue, and it gave up its place. Read their line now, then run it "
                                "again if it is still needed.");
            gave_up.waited = waited_in_queue;
            gave_up.let_go = true;
            co_return gave_up;
        }
        if (!*got) {
            co_return fail(std::format("heavy queue: {}", got->error()));
        }
        lease = std::move(**got);
    }
    argv.push_back(std::move(run));
    std::optional<TaskTable::Place> place;
    // What an external `heavy` lets go runs already: as many as it has slots can pass the cap.
    if (background && !behind) { // one behind an external `heavy` counts once it has begun
        auto reserved = svc.tasks.reserve();
        if (!reserved) {
            auto full = fail(std::move(reserved.error()));
            full.waited = waited_in_queue;
            co_return full;
        }
        place.emplace(std::move(*reserved));
    }

    // A background command is a server or a watcher: quiet is fine unless the call says otherwise.
    auto silence = background ? milliseconds(0) : svc.bash.default_silence;
    const milliseconds asked(args.contains("silence_ms") ? args.at("silence_ms").as_int64() : 0);
    // A short one was taken for a poll interval or a time limit. It is not used, and no word is
    // said of it: 61 calls of 9 runs had one, and each word of ours cost the model as many.
    const bool own_silence = asked.count() > 0 && asked >= svc.bash.min_silence;
    silence = own_silence ? asked : silence;
    const auto id = background ? svc.tasks.next_id()
                               : (ctx.call_id.empty() ? svc.tasks.next_id() : ctx.call_id);
    JobSpec spec{
        .spawn = SpawnSpec{.argv = std::move(argv),
                           .cwd = ctx.cwd,
                           .env = std::move(env),
                           .nice = heavy ? 10 : 5,
                           .report_cwd = true,
                           .hooks = {.on_spawn = svc.on_spawn, .on_exit = svc.on_exit}},
        .command = std::string(command),
        .log = ctx.scratch_dir / "bash" /
               safe_stem(ctx.session_id.empty() ? "run" : ctx.session_id) /
               std::format("{}.log", safe_stem(id)),
        .log_always = background,
        .silence_after_match = own_silence,
        .silence = silence,
        .clock = svc.bash.clock,
        .until = std::move(until),
        .grace = svc.bash.kill_grace,
        .pipe_drain = svc.bash.pipe_drain,
        .heavy = std::move(lease),
        .slot_idle = svc.bash.slot_idle,
        .scrubber = svc.scrubber,
    };
    const bool has_slot = spec.heavy != nullptr;
    if (mark) {
        spec.begun = [mark] { return mark->written(); };
        if (svc.on_heavy_wait) {
            // Copies: it may wait on in the background when this call has returned.
            spec.on_queue = [tell = svc.on_heavy_wait,
                             agent = ctx.agent.name,
                             line = name_of(config::scrubbed(command, known))](bool waits,
                                                                               bool gave_up) {
                tell(agent, line, {.gave_up = gave_up}, waits);
            };
        }
    }
    const auto job = Job::start(svc.executor, std::move(spec));
    if (!job) {
        co_return fail(job.error() + too_long(command, job.error()));
    }
    if (stop) {
        stop->serve(**job);
    }
    std::string description = args.contains("description")
                                  ? std::string(args.at("description").as_string())
                                  : std::string();
    if (description.empty()) {
        description = name_of(command);
    }

    const bool waits_for_line = args.contains("until");
    const auto with_kept = [&kept, waited_in_queue, &job](ToolResult r) {
        if (!kept.empty()) {
            r.content = kept + "\n" + r.content;
        }
        r.waited = waited_in_queue + (*job)->queued();
        return r;
    };
    const auto ended = [&stop](ToolResult r) {
        if (const auto why = stop ? stop->refusal() : std::string(); !why.empty()) {
            r.content += "\n" + why;
            r.is_error = true;
        }
        return r;
    };
    ForegroundLease owner(*job);
    if (background) {
        // The fast-fail window only: a match in it is reported by the reminder below.
        const auto start = co_await (*job)->wait_for(svc.bash.fast_fail_window);
        if (start.settled) { // died at once: bad flag, port in use
            co_return with_kept(ended(finished(**job, ctx)));
        }
        if (auto adopted =
                svc.tasks.adopt(id, *job, description, ctx.agent.reminders, std::move(place));
            !adopted) {
            co_return fail(adopted.error());
        }
        owner.release();
        if (stop) {
            stop->remind(ctx.agent.reminders, id);
        }
        if (waits_for_line) {
            remind_on_match(**job, id, ctx);
        }
        const auto log = co_await log_note_of(*job);
        // Else a server that nobody can tell from a build keeps the agent's own next build waiting.
        const std::string_view slot =
            has_slot && !waits_for_line
                ? "\n[it holds a slot of the heavy queue, which other builds wait for, until it "
                  "ends or, as a server, is idle; `until` with its ready line tells that it is one]"
                : "";
        co_return with_kept(
            ok(std::format("task {} started (pgid {}); a reminder arrives {}when it exits. "
                           "Keep working meanwhile, or end your turn if nothing else can go on: "
                           "it wakes you\n"
                           "{}\nstop it: kill -TERM -{}{}",
                           id,
                           (*job)->pgid(),
                           waits_for_line ? "when a line matches `until`, and " : "",
                           log,
                           (*job)->pgid(),
                           slot)));
    }
    const auto front = co_await wait_in_front(*job, ctx, weight == Weight::light);
    const auto& waited = front.job;
    if (waited.settled) {
        auto r = finished(**job, ctx);
        if (waits_for_line && !waited.matched) {
            r.content += "\n[until never matched]";
        }
        co_return with_kept(ended(std::move(r)));
    }
    const auto bg = svc.tasks.next_id();
    if (auto adopted = svc.tasks.adopt(bg, *job, description, ctx.agent.reminders); !adopted) {
        co_return fail(adopted.error()); // the lease kills it: nothing runs unowned
    }
    owner.release();
    if (waits_for_line && !waited.matched) {
        remind_on_match(**job, bg, ctx); // the ready line may still come
    }
    const auto tail = co_await tail_of(*job);
    if (stop) {
        stop->remind(ctx.agent.reminders, bg);
    }
    const std::string_view on_match = waits_for_line ? "when a line matches `until`, and " : "";
    if (!front.serving.empty()) {
        if (!own_silence) {
            (*job)->allow_silence();
        }
        co_return with_kept(
            ok(std::format("listening on {} and quiet: a server, left running as {} (pgid {}). A "
                           "reminder arrives {}when it exits. stop it: kill -TERM -{}\noutput so "
                           "far:\n{}",
                           front.serving,
                           bg,
                           (*job)->pgid(),
                           on_match,
                           (*job)->pgid(),
                           tail)));
    }
    if (waited.matched) {
        co_return with_kept(
            ok(std::format("matched: {}\nstill running as {} (pgid {}); a reminder arrives "
                           "when it exits. stop it: kill -TERM -{}\noutput so far:\n{}",
                           *waited.matched,
                           bg,
                           (*job)->pgid(),
                           (*job)->pgid(),
                           tail)));
    }
    if (front.user_wrote) {
        auto moved =
            ok(std::format("the user wrote to you, so this went to the background as {} (pgid {}), "
                           "not killed; a reminder arrives {}when it exits. Read their line now.\n"
                           "output so far:\n{}",
                           bg,
                           (*job)->pgid(),
                           on_match,
                           tail));
        moved.let_go = true;
        co_return with_kept(std::move(moved));
    }
    co_return with_kept(
        ok(std::format("still {} after {} s; moved to the background as {} (pgid {}), "
                       "not killed. A reminder arrives {}when it exits.\noutput so far:\n{}",
                       (*job)->begun() ? "running" : "waiting in the queue of `heavy`",
                       svc.bash.foreground_window.count() / 1000,
                       bg,
                       (*job)->pgid(),
                       on_match,
                       tail)));
}

} // namespace

Tool bash_tool() {
    // Git's clock may tick a moment behind this one.
    const auto started = std::chrono::duration_cast<std::chrono::seconds>(
                             std::chrono::system_clock::now().time_since_epoch())
                             .count() -
                         1;
    return Tool{
        .name = "bash",
        .description =
            "Run a shell command: builds, tests, git, any program. Not for files (read, grep, "
            "glob, edit, write), GitHub (pr, pr_write) or the web (web). cd persists in the repo; "
            "stdin is /dev/null. No time limit: killed only when silent and idle for silence_ms, "
            "moved to the background after 10 min. background: for servers and watchers; returns a "
            "task id, a reminder comes when it ends: never poll with sleep. until: a regex; "
            "returns at the first output line that matches, the command keeps running (a server's "
            "ready line). Long output: its start, error lines and end, whole in a log; no `| "
            "tail`.",
        .schema = schema(R"json({
            "type": "object",
            "properties": {
                "command": {"type": "string"},
                "silence_ms": {"type": "integer", "description": "a kill limit, 120000 or more; background: none"},
                "background": {"type": "boolean"},
                "until": {"type": "string"},
                "description": {"type": "string", "description": "a few words: what it does"}
            },
            "required": ["command"]
})json"),
        .run = [started](const Args& args, Ctx& ctx) { return run_bash(args, ctx, started); },
    };
}

} // namespace lol::tools
