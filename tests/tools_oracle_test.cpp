// The file tools against an oracle on random input: .gitignore rules against git itself, the two
// grep engines against each other, edit against a plain model of the file, read's pages against the
// file, captured output against a small terminal. A seed is one case: `LOL_ORACLE_SEED=<n>` runs
// just that one, and a failure prints its seed.

#include "lol/tools/builtin.hpp"
#include "lol/tools/output.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/walk.hpp"

#include "support/process_state.hpp"
#include "support/tools_fakes.hpp"
#include <sys/stat.h>

#include <boost/json/object.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <random>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using lol::test::put;
using lol::test::TempDir;
using lol::test::ToolHarness;
using namespace lol::tools;

namespace {

class Dice {
public:
    explicit Dice(std::uint64_t seed) : rng_(seed) {}

    [[nodiscard]] std::size_t below(std::size_t n) { return rng_() % n; }

    [[nodiscard]] bool one_in(std::size_t n) { return below(n) == 0; }

    template <std::size_t N>
    [[nodiscard]] std::string_view of(const std::array<std::string_view, N>& all) {
        return all.at(below(N));
    }

private:
    std::mt19937_64 rng_;
};

// Runs `one` on each seed; its answer is what is wrong with it, empty when nothing is.
void seeds(std::uint64_t first,
           std::uint64_t count,
           const std::function<std::string(std::uint64_t)>& one) {
    // NOLINTNEXTLINE(concurrency-mt-unsafe)
    if (const char* only = std::getenv("LOL_ORACLE_SEED"); only != nullptr) {
        first = std::strtoull(only, nullptr, 10);
        count = 1;
    }
    int bad = 0;
    for (auto seed = first; seed < first + count && bad < 3; ++seed) {
        if (const auto wrong = one(seed); !wrong.empty()) {
            ++bad;
            FAIL_CHECK(std::format("LOL_ORACLE_SEED={}\n{}", seed, wrong));
        }
    }
}

std::string shell(const std::filesystem::path& dir, const std::string& command) {
    const auto line = std::format("cd '{}' && {}", dir.string(), command);
    // NOLINTNEXTLINE(cert-env33-c): a fixed command over a directory this test made
    const std::unique_ptr<FILE, int (*)(FILE*)> pipe(::popen(line.c_str(), "r"), ::pclose);
    REQUIRE(pipe);
    std::string out;
    std::array<char, 4096> buf{};
    for (std::size_t n = 0; (n = std::fread(buf.data(), 1, buf.size(), pipe.get())) > 0;) {
        out.append(buf.data(), n);
    }
    return out;
}

std::vector<std::string> split(std::string_view text, char at) {
    std::vector<std::string> out;
    while (!text.empty()) {
        const auto end = text.find(at);
        out.emplace_back(text.substr(0, end));
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
    }
    return out;
}

// ---- .gitignore against git ---------------------------------------------------------------------

constexpr std::array<std::string_view, 17> kNames{"a",
                                                  "b",
                                                  "ab",
                                                  "foo",
                                                  "bar",
                                                  "foo.c",
                                                  "bar.o",
                                                  "foo.bar.c",
                                                  "a b",
                                                  "x[1]",
                                                  ".hid",
                                                  "Foo",
                                                  "caf\xC3\xA9.c",
                                                  "foo ",
                                                  "#x",
                                                  "!x",
                                                  "{a,b}"};

std::string glob_piece(Dice& d) {
    static constexpr std::array<std::string_view, 27> kPieces{
        "*",          "?",    "**",    "*.c",     "*.o",      "f*",   "*o",
        "[ab]",       "[!a]", "[^b]*", "[a-f]oo", "[",        "[]a]", "[[:alpha:]]",
        "[[:nope:]]", "[a-",  "\\a",   "\\#x",    "x\\[1\\]", "f??",  "a\\ b",
        "foo**",      "**o",  "*.*",   "{a,b}",   "*.{c,o}",  "{foo}"};
    return std::string(d.one_in(2) ? d.of(kNames) : d.of(kPieces));
}

std::string ignore_line(Dice& d) {
    if (d.one_in(20)) {
        return std::string(d.of(std::array<std::string_view, 5>{"", "# foo", "/", "!", "\\"}));
    }
    std::string line = d.one_in(4) ? "!" : "";
    line += d.one_in(4) ? "/" : "";
    const auto parts = 1 + (d.one_in(2) ? d.below(3) : 0);
    for (std::size_t i = 0; i < parts; ++i) {
        line += i == 0 ? "" : "/";
        line += glob_piece(d);
    }
    for (std::size_t at = 0;
         line.contains('/') && (at = line.find("foo**")) != std::string::npos;) {
        line.erase(at + 3, 1); // of a path: any depth to git before 2.52, `foo*` from then on
    }
    line += d.one_in(4) ? "/" : "";
    line += d.one_in(12) ? " " : "";
    line += d.one_in(12) ? "\r" : "";
    return line;
}

std::string ignore_file(Dice& d) {
    std::string out;
    for (auto n = 1 + d.below(5); n > 0; --n) {
        out += ignore_line(d);
        out += n == 1 && d.one_in(3) ? "" : "\n";
    }
    return out;
}

std::string shown(std::string_view name, std::string_view text) {
    return std::format("{}: {}\n", name, boost::json::serialize(boost::json::string(text)));
}

// All that `git init` makes and git asks for.
void make_repo(const std::filesystem::path& dir) {
    std::filesystem::create_directories(dir / ".git/objects");
    std::filesystem::create_directories(dir / ".git/refs");
    std::ofstream(dir / ".git/HEAD") << "ref: refs/heads/main\n";
}

// Random ignore files, each in a directory of its own, and one `git check-ignore` for all of them:
// no tree is made, so hundreds cost what one does.
std::string rules_as_git(std::uint64_t seed) {
    Dice d(seed);
    const TempDir t;
    make_repo(t.path());

    struct Asked {
        std::string path;
        std::string rules;
        bool hidden = false;
    };

    std::vector<Asked> asked;
    std::string ask;
    for (std::size_t n = 0; n < 300; ++n) {
        const auto dir = std::format("c{}/", n);
        const auto text = ignore_file(d);
        (void)put(t, dir + ".gitignore", text);
        const auto rules = search::IgnoreRules::parse(text);
        for (std::size_t i = 0; i < 12; ++i) {
            std::string path;
            bool hidden = false;
            for (auto parts = 1 + d.below(4); parts > 0; --parts) {
                path += d.of(kNames);
                hidden = hidden || rules.match(path, parts > 1).value_or(false);
                path += parts > 1 ? "/" : "";
            }
            ask += dir + path + '\0';
            asked.push_back({.path = dir + path, .rules = text, .hidden = hidden});
        }
    }
    (void)put(t, "asked", ask);
    const auto said =
        split(shell(t.path(),
                    "git -c core.excludesFile=/dev/null check-ignore --no-index -z -v "
                    "-n --stdin <asked"),
              '\0'); // four fields a path: file, line, rule, path
    if (said.size() != 4 * asked.size()) {
        return std::format("git answered {} fields for {} paths", said.size(), asked.size());
    }
    std::string wrong;
    for (std::size_t i = 0; i < asked.size(); ++i) {
        const auto& rule = said[(4 * i) + 2];
        const bool hidden = !rule.empty() && !rule.starts_with('!');
        if (hidden != asked[i].hidden) {
            wrong += shown(hidden ? "git hides it" : "git shows it", asked[i].path) +
                     shown("rules", asked[i].rules);
        }
    }
    return wrong;
}

// What git has in sight below `rel`; a repository in it, which it lists as a directory, by the
// rules of its own.
std::vector<std::string> seen_by_git(const std::filesystem::path& top, const std::string& rel) {
    const std::string git = "git -c core.excludesFile=/dev/null ls-files -z --exclude-standard ";
    const auto hidden = split(shell(top / rel, git + "-ci"), '\0'); // tracked all the same
    std::vector<std::string> out;
    for (const auto& path : split(shell(top / rel, git + "-co"), '\0')) {
        if (path.ends_with('/')) {
            std::ranges::move(seen_by_git(top, rel + path), std::back_inserter(out));
        } else if (!std::ranges::contains(hidden, path)) {
            out.push_back(rel + path);
        }
    }
    return out;
}

// A random tree with random ignore files: the walk keeps what git lists.
std::string ignores_as_git(std::uint64_t seed) {
    Dice d(seed);
    ToolHarness h;
    const auto& t = h.dir;
    std::string made;
    make_repo(t.path());
    std::vector<std::string> dirs{""};
    for (std::size_t i = 0; i < 12; ++i) {
        auto dir = dirs.at(d.below(dirs.size())); // one roll a statement: a seed is one tree
        dir += d.of(kNames);
        dir += '/';
        std::error_code ec;
        std::filesystem::create_directories(t / dir, ec);
        if (!ec) {
            dirs.push_back(dir);
        }
    }
    std::vector<std::string> files;
    for (std::size_t i = 0; i < 40; ++i) {
        auto file = dirs.at(d.below(dirs.size()));
        file += d.of(kNames);
        if (!std::filesystem::exists(t / file)) {
            (void)put(t, file, "x");
            files.push_back(file);
        }
    }
    const auto add = [&](const std::string& file) {
        const auto text = ignore_file(d);
        made += shown(file, text);
        (void)put(t, file, text);
    };
    add(".gitignore");
    for (std::size_t i = 0; i < 3; ++i) {
        add(dirs.at(d.below(dirs.size())) + ".gitignore");
    }
    if (d.one_in(3)) {
        add(".git/info/exclude");
    }
    std::vector<std::string> tracked;
    if (d.one_in(3)) {
        for (std::size_t i = 0; i < 3; ++i) {
            tracked.push_back(files.at(d.below(files.size())));
            made += shown("tracked", tracked.back());
            (void)shell(t.path(), std::format("git add -f -- '{}' 2>&1", tracked.back()));
        }
    }
    // To git a directory with files it tracks is no other repository, whatever it holds.
    if (const auto& nested = dirs.at(d.below(dirs.size()));
        !nested.empty() && d.one_in(2) &&
        std::ranges::none_of(tracked, [&](const auto& f) { return f.starts_with(nested); })) {
        made += shown("a repository", nested);
        make_repo(t / nested);
        if (d.one_in(2)) {
            add(nested + ".git/info/exclude");
        }
    }
    auto want = seen_by_git(t.path(), "");
    std::vector<std::string> got;
    (void)search::walk(search::WalkOptions{.root = t.path()}, [&](const search::WalkEntry& e) {
        got.emplace_back(e.rel);
        return true;
    });
    std::ranges::sort(want);
    std::ranges::sort(got);
    std::string wrong;
    for (const auto& w : want) {
        wrong += std::ranges::binary_search(got, w) ? "" : shown("hidden, git lists it", w);
    }
    for (const auto& g : got) {
        wrong += std::ranges::binary_search(want, g) ? "" : shown("listed, git ignores it", g);
    }
    return wrong.empty() ? wrong : wrong + made;
}

// ---- the two grep engines against each other ----------------------------------------------------

std::string text_line(Dice& d) {
    static constexpr std::array<std::string_view, 27> kWords{"foo",
                                                             "bar",
                                                             "foobar",
                                                             "Foo",
                                                             "a",
                                                             "b1",
                                                             "42",
                                                             "x_y",
                                                             "(int a)",
                                                             "a[i]",
                                                             "$x",
                                                             "f.o",
                                                             "end",
                                                             ";",
                                                             "{",
                                                             "}",
                                                             "\t",
                                                             "caf\u00e9",
                                                             "\"q\"",
                                                             "//",
                                                             "a-b",
                                                             "--",
                                                             "f\u00e9o",
                                                             "\u00c9t\u00e9",
                                                             "foo\u2014bar",
                                                             "\u043c\u0438\u0440",
                                                             "\U0001F600"};
    std::string out;
    for (auto n = d.below(7); n > 0; --n) {
        out += d.of(kWords);
        out += d.one_in(3) ? "" : " ";
    }
    return out;
}

std::string text_file(Dice& d, std::size_t lines) {
    const bool crlf = d.one_in(5);
    std::string out;
    for (auto n = d.below(lines + 1); n > 0; --n) {
        out += text_line(d);
        out += n == 1 && d.one_in(3) ? "" : (crlf || d.one_in(40) ? "\r\n" : "\n");
    }
    return out;
}

std::string regex_of(Dice& d) {
    static constexpr std::array<std::string_view, 42> kAtoms{"foo",        "bar",
                                                             "a",          "Foo",
                                                             "42",         "\\d+",
                                                             "\\w+",       "\\s",
                                                             "[a-f]",      "[^a-z ]+",
                                                             ".",          ".*",
                                                             "o+",         "fo?",
                                                             "\\bfoo",     "bar\\b",
                                                             "^",          "$",
                                                             "^foo",       "foo$",
                                                             ";$",         "(foo|bar)",
                                                             "f.o",        "f\\.o",
                                                             "o{2}",       "\\$x",
                                                             "a\\[i\\]",   "end|42",
                                                             "x_y",        "\\(int",
                                                             "\\W",        "[^\\W\\d]+",
                                                             "\\B.",       "f\u00e9?o",
                                                             "\u00e9",     "[\u00e8-\u00ea]",
                                                             "[^\u00e9]o", "[\u0430-\u044f]+",
                                                             "^.{3}\\b",   ".\u2014.",
                                                             "\\bt\u00e9", "[^\\x00-\\x7f]"};
    std::string out(d.of(kAtoms));
    if (d.one_in(3)) {
        out += d.of(kAtoms);
    }
    return out;
}

// The same call with rg on PATH and without it: one result.
std::string engines_agree(std::uint64_t seed) {
    static const std::string full_path = std::getenv("PATH"); // NOLINT(concurrency-mt-unsafe)
    static const TempDir only_git;                            // a PATH with git and no rg
    if (!std::filesystem::exists(only_git / "git")) {
        std::filesystem::create_symlink(find_program("git"), only_git / "git");
    }
    Dice d(seed);
    ToolHarness h;
    static constexpr std::array<std::string_view, 6> kDirs{
        "", "src/", "src/deep/", "lib/", ".cfg/", "a b/"};
    static constexpr std::array<std::string_view, 8> kFiles{
        "a.c", "b.h", "a.txt", "z", ".hid", "a-b.c", "a.C", "README.md"};
    const auto pattern = regex_of(d);
    for (std::size_t i = 0; i < 12; ++i) {
        const auto text = text_file(d, 14);
        std::string file(d.of(kDirs));
        file += d.of(kFiles);
        (void)put(h.dir, file, text);
    }
    const bool repo = d.one_in(2);
    if (repo) {
        make_repo(h.dir.path());
    }
    if (d.one_in(2)) {
        (void)put(h.dir, ".gitignore", ignore_file(d));
    }
    if (repo && d.one_in(2)) {
        (void)put(h.dir, "src/.gitignore", ignore_file(d));
    }
    if (repo && d.one_in(3)) { // what an ignore rule hides of it is named where nothing matches
        (void)shell(h.dir.path(), "git add -f . 2>&1");
    }
    if (d.one_in(3)) {
        const std::filesystem::path nested = d.one_in(2) ? "src" : "src/deep";
        if (std::filesystem::exists(h.dir / nested)) {
            make_repo(h.dir / nested);
        }
    }
    boost::json::object args{{"pattern", pattern}};
    if (d.one_in(3)) {
        args["case_insensitive"] = true;
    }
    if (d.one_in(3)) {
        args["context"] = static_cast<std::int64_t>(1 + d.below(3));
    }
    if (d.one_in(3)) {
        args["max"] = static_cast<std::int64_t>(1 + d.below(6));
    }
    if (d.one_in(3)) {
        static constexpr std::array<std::string_view, 16> kGlobs{"*.c",
                                                                 "*.{c,h}",
                                                                 "src/**/*.c",
                                                                 "!*.c",
                                                                 "**/*.h",
                                                                 "src/*",
                                                                 "!src/**",
                                                                 "/*.c",
                                                                 "{src,lib}/**",
                                                                 "**/deep/*",
                                                                 "**/*.{c}",
                                                                 "!src",
                                                                 "!src/*",
                                                                 "!.*",
                                                                 "!{lib,d*}/",
                                                                 "!/s*"};
        args["glob"] = d.of(kGlobs);
    }
    if (d.one_in(4)) {
        static constexpr std::array<std::string_view, 4> kPaths{"src", "src/deep", "src/a.c", "."};
        const auto path = d.of(kPaths);
        if (std::filesystem::exists(h.dir / path)) {
            args["path"] = path;
        }
    }
    const auto with_rg = h.call(grep_tool(), args);
    ToolResult without;
    {
        const lol::test::ScopedEnv path({{"PATH", only_git.path().c_str()}});
        without = h.call(grep_tool(), args);
    }
    if (with_rg.content == without.content && with_rg.is_error == without.is_error) {
        return {};
    }
    std::string wrong = std::format("grep {}\n--- rg:\n{}\n--- without rg:\n{}\n",
                                    boost::json::serialize(args),
                                    with_rg.content,
                                    without.content);
    for (const auto& e : std::filesystem::recursive_directory_iterator(h.dir.path())) {
        const auto rel = e.path().lexically_relative(h.dir.path()).string();
        if (e.is_regular_file() && (!rel.starts_with(".git/"))) {
            wrong += shown(rel, lol::test::slurp(h.dir, rel));
        }
    }
    return wrong;
}

// ---- edit against a plain model -----------------------------------------------------------------

// A file as its characters (LF text), each with the bytes it stands for on disk.
struct Model {
    std::string bom;
    std::vector<std::pair<std::string, std::string>> chars; // text, bytes
    bool crlf = false;

    [[nodiscard]] std::string raw() const {
        auto out = bom;
        for (const auto& c : chars) {
            out += c.second;
        }
        return out;
    }

    [[nodiscard]] std::string text(std::size_t from, std::size_t n) const {
        std::string out;
        for (std::size_t i = from; i < from + n; ++i) {
            out += chars.at(i).first;
        }
        return out;
    }
};

std::string char_of(Dice& d) {
    static constexpr std::array<std::string_view, 12> kChars{"a",
                                                             "b",
                                                             "a",
                                                             " ",
                                                             "\t",
                                                             "\n",
                                                             "\n",
                                                             "\xC3\xA9",
                                                             "\xE2\x82\xAC",
                                                             "}",
                                                             "\xF0\x9F\x8E\x89",
                                                             ";"};
    return std::string(d.of(kChars));
}

Model model_file(Dice& d) {
    Model m;
    m.bom = d.one_in(5) ? "\xEF\xBB\xBF" : "";
    const auto endings = d.below(3); // LF, CRLF, mixed
    std::size_t crlf = 0;
    std::size_t lf = 0;
    for (auto n = d.below(60) + 1; n > 0; --n) {
        auto c = char_of(d);
        auto bytes = c;
        if (c == "\n") {
            const bool cr = endings == 1 || (endings == 2 && d.one_in(2));
            bytes = cr ? "\r\n" : "\n";
            ++(cr ? crlf : lf);
        }
        m.chars.emplace_back(std::move(c), std::move(bytes));
    }
    m.crlf = crlf > lf;
    return m;
}

std::string edits_as_the_model(std::uint64_t seed) {
    Dice d(seed);
    ToolHarness h;
    auto m = model_file(d);
    (void)put(h.dir, "real.txt", m.raw());
    const mode_t mode = d.one_in(2) ? 0755 : 0640;
    (void)::chmod((h.dir / "real.txt").c_str(), mode);
    std::filesystem::create_symlink("real.txt", h.dir / "link.txt");
    const std::string name = d.one_in(4) ? "link.txt" : "real.txt";
    if (!d.one_in(6)) {
        (void)h.call(read_tool(), {{"path", name}});
    }

    struct Cut {
        std::size_t from = 0;
        std::size_t n = 0;
        std::string with;

        bool operator==(const Cut&) const = default;
    };

    // Each edit a run of the file; what it does is counted by hand, one character after another.
    std::vector<Cut> cuts;
    boost::json::array edits;
    bool refused = false;
    std::string why;
    for (auto left = 1 + d.below(3); left > 0; --left) {
        const auto from = d.below(m.chars.size());
        const auto n = 1 + d.below(std::min<std::size_t>(12, m.chars.size() - from));
        const auto old = m.text(from, n);
        std::string with;
        for (auto k = d.below(8); k > 0; --k) {
            with += char_of(d);
        }
        const bool all = d.one_in(4);
        if (old == with) {
            continue;
        }
        boost::json::object edit{{"old", old}, {"new", with}};
        if (all) {
            edit["all"] = true;
        }
        edits.push_back(edit);
        std::size_t places = 0;
        for (std::size_t i = 0; i + n <= m.chars.size(); ++i) {
            if (m.text(i, n) != old) {
                continue;
            }
            ++places;
            if (all || places == 1) {
                cuts.push_back({.from = i, .n = n, .with = with});
            }
            i += all ? n - 1 : 0;
        }
        if (places > 1 && !all) {
            refused = true;
            why = "not unique: " + old;
        }
    }
    if (edits.empty()) {
        return {};
    }
    std::ranges::sort(cuts, {}, &Cut::from);
    const auto twice = std::ranges::unique(cuts); // the same edit sent again is that edit
    cuts.erase(twice.begin(), twice.end());
    for (std::size_t i = 1; i < cuts.size(); ++i) {
        if (cuts[i].from < cuts[i - 1].from + cuts[i - 1].n) {
            refused = true;
            why = "overlap";
        }
    }
    const auto before = m.raw();
    const bool unread = h.agent.files.seen_as(h.dir / name) == std::nullopt;
    if (unread && std::ranges::any_of(edits, [](const boost::json::value& e) {
            return e.as_object().contains("all");
        })) {
        return {}; // an unread file takes unique matches only
    }
    if (!refused) {
        for (const auto& cut : cuts | std::views::reverse) {
            const auto at = m.chars.begin() + static_cast<std::ptrdiff_t>(cut.from);
            m.chars.erase(at, at + static_cast<std::ptrdiff_t>(cut.n));
            std::vector<std::pair<std::string, std::string>> put_in;
            for (const char c : cut.with) {
                const std::string one(1, c);
                put_in.emplace_back(one, c == '\n' && m.crlf ? "\r\n" : one);
            }
            m.chars.insert(m.chars.begin() + static_cast<std::ptrdiff_t>(cut.from),
                           put_in.begin(),
                           put_in.end());
        }
    }
    const boost::json::object args{{"path", name}, {"edits", edits}};
    const auto r = h.call(edit_tool(), args);
    const auto after = lol::test::slurp(h.dir, "real.txt");
    struct stat st{};
    std::string wrong;
    if (r.is_error != refused) {
        wrong += std::format("expected {} ({})\n", refused ? "a refusal" : "an edit", why);
    }
    if (after != m.raw()) {
        wrong += shown("want", m.raw());
    }
    if (::stat((h.dir / "real.txt").c_str(), &st) != 0 || (st.st_mode & 07777) != mode) {
        wrong += "the mode changed\n";
    }
    if (!std::filesystem::is_symlink(h.dir / "link.txt")) {
        wrong += "the link is gone\n";
    }
    return wrong.empty() ? wrong
                         : std::format("{}{}{}edit {}\n→ {}",
                                       wrong,
                                       shown("before", before),
                                       shown("after ", after),
                                       boost::json::serialize(args),
                                       r.content);
}

// A regex edit of a file with `\n` line ends and of its twin with `\r\n`: the same but for those.
std::string crlf_as_lf(std::uint64_t seed) {
    static constexpr std::array<std::string_view, 26> kParts{
        "\\n", "\\n+", "\\n{2,}", "\\s*\\n",   "\\s+$",  "\\s+",   "^\\s*",
        "^",   "$",    ";$",      "[^;]+",     "[^a]",   "foo",    "(foo|bar)",
        ".",   ".*",   "(.*)",    "(\\w+)",    "(\\s*)", "(?:;)?", "\\bfoo",
        "é",   "é?",   "[é-ö]",   "(?s:.*?)b", "\\W"};
    static constexpr std::array<std::string_view, 9> kNew{
        "", "x", "\n", "\n\n", "$1", "$&\n", "\n$1", "$1 é\n", ";"};
    Dice d(seed);
    std::string lf;
    for (auto n = 1 + d.below(12); n > 0; --n) {
        lf += text_line(d);
        lf += n == 1 && d.one_in(3) ? "" : "\n";
    }
    std::string old;
    for (auto n = 1 + d.below(3); n > 0; --n) {
        old += d.of(kParts);
    }
    const boost::json::array edits{
        boost::json::object{{"old", old}, {"new", d.of(kNew)}, {"regex", true}}};
    const auto with_cr = [](std::string_view text) {
        std::string out;
        for (const char c : text) {
            out += c == '\n' ? "\r\n" : std::string(1, c);
        }
        return out;
    };
    ToolHarness h;
    const auto edited = [&](const char* name, const std::string& text) {
        (void)put(h.dir, name, text);
        auto said = h.call(edit_tool(), {{"path", name}, {"edits", edits}}).content;
        for (auto at = said.find(name); at != std::string::npos; at = said.find(name)) {
            said.erase(at, std::string_view(name).size());
        }
        return std::pair{lol::test::slurp(h.dir, name), said};
    };
    const auto [want, said] = edited("lf.txt", lf);
    const auto [got, twin_said] = edited("crlf.txt", with_cr(lf));
    if (!lf.contains('\n') || (got == with_cr(want) && said == twin_said)) {
        return {}; // a file of one line has no line ends to keep
    }
    return std::format("edit {}\n{}{}{}→ {}\n→ {}",
                       boost::json::serialize(edits),
                       shown("before", lf),
                       shown("LF  ", want),
                       shown("CRLF", got),
                       said,
                       twin_said);
}

// ---- read's pages against the file --------------------------------------------------------------

std::string pages_are_the_file(std::uint64_t seed) {
    Dice d(seed);
    ToolHarness h;
    std::string text = d.one_in(5) ? "\xEF\xBB\xBF" : "";
    const bool big = d.one_in(3); // over kMapAboveBytes: paged through the mapping
    const auto lines = big ? 1200 + d.below(3000) : d.below(60);
    for (std::size_t i = 0; i < lines; ++i) {
        const auto size =
            d.one_in(4) ? 1990 + d.below(20) : (big ? 400 + d.below(900) : d.below(80));
        for (std::size_t n = 0; n < size;) {
            const std::string_view c = d.one_in(9) ? "\xE2\x82\xAC" : (d.one_in(30) ? "\r" : "x");
            text += c;
            n += c.size();
        }
        text += i + 1 == lines && d.one_in(2) ? "" : (d.one_in(3) ? "\r\n" : "\n");
    }
    (void)put(h.dir, "f.txt", text);
    std::string_view rest = text;
    rest.remove_prefix(rest.starts_with("\xEF\xBB\xBF") ? 3 : 0);
    std::vector<std::string> want;
    for (auto line : split(rest, '\n')) {
        if (line.ends_with('\r')) {
            line.pop_back();
        }
        constexpr std::size_t kMax = 2000;
        if (line.size() > kMax) {
            auto cut = kMax;
            while ((static_cast<unsigned char>(line[cut]) & 0xC0U) == 0x80U) {
                --cut;
            }
            line = std::format(
                "{} … [line cut at {} of {} chars]", line.substr(0, cut), cut, line.size());
        }
        want.push_back(std::format("{}: {}", want.size() + 1, line));
    }
    if (want.empty()) {
        return {};
    }
    // Forward in pages of random size from a random line, counted from either end.
    auto at = 1 + d.below(want.size());
    boost::json::object args{{"path", "f.txt"}};
    args["offset"] =
        d.one_in(2) ? static_cast<std::int64_t>(at)
                    : static_cast<std::int64_t>(at) - 1 - static_cast<std::int64_t>(want.size());
    for (int pages = 0; pages < 6; ++pages) {
        args["limit"] = static_cast<std::int64_t>(1 + d.below(big ? 400 : 30));
        const auto r = h.call(read_tool(), args);
        auto got = split(r.content, '\n');
        std::optional<std::size_t> next;
        constexpr std::string_view kMore = "… more lines follow; continue with offset=";
        if (!got.empty() && got.back().starts_with(kMore)) {
            next = std::stoul(got.back().substr(kMore.size()));
            got.pop_back();
        }
        for (const auto& line : got) {
            if (at > want.size() || line != want.at(at - 1)) {
                return std::format("read {} of a file of {} bytes, {} lines: line {}\n{}{}",
                                   boost::json::serialize(args),
                                   text.size(),
                                   want.size(),
                                   at,
                                   shown("want", at > want.size() ? "<none>" : want.at(at - 1)),
                                   shown("got ", line));
            }
            ++at;
        }
        if (next.value_or(want.size() + 1) != at) {
            return std::format("read {}: the next page starts at {}, not {}",
                               boost::json::serialize(args),
                               next.value_or(0),
                               at);
        }
        if (!next) {
            break;
        }
        args["offset"] = static_cast<std::int64_t>(*next);
    }
    return {};
}

// ---- captured output ----------------------------------------------------------------------------

std::string noise(Dice& d) {
    static constexpr std::array<std::string_view, 25> kPieces{"x",
                                                              "text ",
                                                              "\n",
                                                              "\n",
                                                              "\r\n",
                                                              "\r",
                                                              "\b",
                                                              "\t",
                                                              "\xC3\xA9",
                                                              "\xF0\x9F\x8E\x89",
                                                              "\x1b[31m",
                                                              "\x1b[0m",
                                                              "\x1b[2K",
                                                              "\x1b]0;title\x07",
                                                              "\x1b]8;;http://x\x1b\\",
                                                              "\x1b(B",
                                                              "\x1b%G",
                                                              "\x1bPq#0;2;0\x1b\\",
                                                              "\x1b_payload\x1b\\",
                                                              "\x1b]0;cut short",
                                                              "\x1b[3",
                                                              "\x1b",
                                                              "\x07",
                                                              "\x7f",
                                                              "\x1bM"};
    return std::string(d.of(kPieces));
}

// However the bytes arrive, the text and the log are the same; the last whole line is there.
std::string output_in_any_slices(std::uint64_t seed) {
    Dice d(seed);
    const TempDir t;
    std::string raw;
    for (auto n = d.one_in(4) ? 4000 : d.below(40); n > 0; --n) {
        raw += noise(d);
        if (d.one_in(200)) {
            raw += std::string(3000 + d.below(70'000), 'y');
        }
    }
    raw += "\nthe error is here\n";
    OutputCapture::Limits limits;
    limits.head_bytes = 256;
    limits.tail_bytes = 9000;
    limits.tail_lines = 20;
    limits.always_spill = true;
    OutputCapture whole(t / "whole.log", limits);
    (void)whole.feed(raw);
    whole.finish();
    OutputCapture cut(t / "cut.log", limits);
    for (std::string_view rest = raw; !rest.empty();) {
        const auto n = std::min(rest.size(), 1 + d.below(d.one_in(3) ? 5000 : 7));
        (void)cut.feed(rest.substr(0, n));
        rest.remove_prefix(n);
    }
    cut.finish();
    auto same = [&](std::string text) { // the log's name is the one difference
        for (auto at = text.find("cut.log"); at != std::string::npos; at = text.find("cut.log")) {
            text.replace(at, 7, "whole.log");
        }
        return text;
    };
    std::string wrong;
    if (same(cut.render()) != whole.render()) {
        wrong += "the slices change the text\n" + shown("whole", whole.render()) +
                 shown("cut  ", cut.render());
    }
    if (lol::test::slurp(t, "cut.log") != lol::test::slurp(t, "whole.log")) {
        wrong += "the slices change the log\n";
    }
    if (whole.render().find("the error is here") == std::string::npos) {
        wrong += "the last line is lost\n" + shown("whole", whole.render());
    }
    if (whole.render().find_first_of("\x1b\b\x07\x7f") != std::string::npos) {
        wrong += "a control byte is left\n" + shown("whole", whole.render());
    }
    if (whole.render().find("payload") != std::string::npos ||
        whole.render().find("#0;2;0") != std::string::npos) {
        wrong += "a device string is shown as text\n" + shown("whole", whole.render());
    }
    return wrong.empty() ? wrong : wrong + (raw.size() < 2000 ? shown("raw", raw) : std::string());
}

} // namespace

TEST_CASE("oracle: the walk hides what git ignores, and nothing else", "[tools][walk]") {
    seeds(1, 60, ignores_as_git);
}

TEST_CASE("oracle: the same over many trees", "[tools][walk][slow][nightly]") {
    seeds(10'000, 800, ignores_as_git);
}

TEST_CASE("oracle: an ignore file says of a path what git reads in it", "[tools][walk]") {
    seeds(1, 3, rules_as_git);
}

TEST_CASE("oracle: ignore files, the same over many", "[tools][walk][slow][nightly]") {
    seeds(10'000, 200, rules_as_git);
}

TEST_CASE("oracle: grep says the same with rg and without", "[tools][grep]") {
    if (find_program("rg").empty()) {
        SKIP("rg is not on PATH");
    }
    seeds(1, 40, engines_agree);
}

TEST_CASE("oracle: grep, the same over many trees", "[tools][grep][slow][nightly]") {
    if (find_program("rg").empty()) {
        SKIP("rg is not on PATH");
    }
    seeds(10'000, 1'000, engines_agree);
}

TEST_CASE("oracle: edit changes what it was asked to and no other byte", "[tools][edit]") {
    seeds(1, 150, edits_as_the_model);
}

TEST_CASE("oracle: edit, the same over many files", "[tools][edit][slow][nightly]") {
    seeds(10'000, 5'000, edits_as_the_model);
}

TEST_CASE("oracle: a regex edit takes a CRLF file as its LF twin", "[tools][edit]") {
    seeds(1, 150, crlf_as_lf);
}

TEST_CASE("oracle: regex edits, the same over many files", "[tools][edit][slow][nightly]") {
    seeds(10'000, 3'000, crlf_as_lf);
}

TEST_CASE("oracle: read's pages put together are the file", "[tools][read]") {
    seeds(1, 12, pages_are_the_file);
}

TEST_CASE("oracle: read, the same over many files", "[tools][read][slow][nightly]") {
    seeds(10'000, 150, pages_are_the_file);
}

TEST_CASE("oracle: output is the same however it is sliced", "[tools][output][slow]") {
    seeds(1, 200, output_in_any_slices);
}

// Four parts: in two each took a Mac 100 to 116 s of the 120 a test has, and one night all of them.
TEST_CASE("oracle: output, the same over many streams", "[tools][output][slow][nightly]") {
    seeds(10'000, 1'250, output_in_any_slices);
}

TEST_CASE("oracle: output, the same over many streams, 2nd part",
          "[tools][output][slow][nightly]") {
    seeds(11'250, 1'250, output_in_any_slices);
}

TEST_CASE("oracle: output, the same over many streams, 3rd part",
          "[tools][output][slow][nightly]") {
    seeds(12'500, 1'250, output_in_any_slices);
}

TEST_CASE("oracle: output, the same over many streams, 4th part",
          "[tools][output][slow][nightly]") {
    seeds(13'750, 1'250, output_in_any_slices);
}
