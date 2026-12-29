#include "lol/app/worktree_evidence.hpp"

#include "lol/app/git_blob.hpp"
#include "lol/app/worktree_git.hpp"
#include "lol/os/file.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <ranges>
#include <span>
#include <system_error>

namespace lol::app::worktrees {

namespace fs = std::filesystem;

namespace {

// CMake's and Ninja's own files at the top of a build tree: a configure or a build writes each.
constexpr std::array<std::string_view, 7> kBuildFiles{"CMakeCache.txt",
                                                      "build.ninja",
                                                      ".ninja_deps",
                                                      ".ninja_log",
                                                      "cmake_install.cmake",
                                                      "compile_commands.json",
                                                      "CTestTestfile.cmake"};

bool same_bytes_in_files(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    if (!fs::is_regular_file(fs::symlink_status(a, ec)) ||
        !fs::is_regular_file(fs::symlink_status(b, ec))) {
        return false; // a link holds nothing: it may even point at the other
    }
    const auto x = read_file(a);
    const auto y = read_file(b);
    return x && y && *x == *y;
}

std::optional<timespec> written(const fs::path& p) {
    const auto st = look(p);
    return st && S_ISREG(st->st_mode) ? std::optional{st->st_mtim} : std::nullopt;
}

std::int64_t nanoseconds(const timespec& t) {
    return (std::int64_t{t.tv_sec} * 1'000'000'000) + t.tv_nsec;
}

std::optional<std::int64_t> number(std::string_view text) {
    std::int64_t n = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), n);
    return ec == std::errc{} && end == text.data() + text.size() ? std::optional{n} : std::nullopt;
}

template <typename... Names>
bool one_of(std::string_view name, const Names&... names) {
    return ((name == names) || ...);
}

bool all_in(std::string_view text, std::string_view chars) {
    return !text.empty() && text.find_first_not_of(chars) == std::string_view::npos;
}

constexpr std::string_view kDigits = "0123456789";
constexpr std::string_view kHex = "0123456789abcdef";
constexpr std::string_view kBase36 = "0123456789abcdefghijklmnopqrstuvwxyz";

// What an installer writes at the top of the node_modules it filled.
bool is_install_record(std::string_view name) {
    return one_of(name,
                  ".package-lock.json",
                  ".modules.yaml",
                  ".pnpm-workspace-state-v1.json",
                  ".pnpm-workspace-state.json",
                  ".yarn-state.yml");
}

// The 16 hex digits Cargo names a unit by, at the end of `text` after a '-'; "" = none.
std::string_view unit_hash(std::string_view text) {
    constexpr std::size_t kSize = 16;
    if (text.size() < kSize + 2 || text[text.size() - kSize - 1] != '-') {
        return {};
    }
    const auto hash = text.substr(text.size() - kSize);
    return all_in(hash, kHex) ? hash : std::string_view{};
}

std::string joined(std::span<const std::string> parts) {
    std::string out;
    for (const auto& part : parts) {
        out += (out.empty() ? "" : "/") + part;
    }
    return out;
}

} // namespace

tools::UniqueFd open_below(int top, const fs::path& rel) {
    return tools::UniqueFd(os::open_below(top, rel));
}

namespace {

struct Entries {
    std::vector<fs::path> files;
    std::vector<fs::path> dirs;
    bool repo = false; // a `.git` is in it
};

// What is in the directory `dir` is open on; nullopt when it cannot be read to its end.
std::optional<Entries> entries_of(tools::UniqueFd dir) {
    struct Close {
        void operator()(DIR* d) const { ::closedir(d); }
    };

    const std::unique_ptr<DIR, Close> open(dir ? ::fdopendir(dir.get()) : nullptr);
    if (!open) {
        return std::nullopt;
    }
    (void)dir.release(); // closedir's now
    Entries out;
    for (;;) {
        errno = 0;
        const auto* entry = ::readdir(open.get()); // NOLINT(concurrency-mt-unsafe): its own DIR
        if (entry == nullptr) {
            return errno == 0 ? std::optional{std::move(out)} : std::nullopt;
        }
        const std::string name{&entry->d_name[0]};
        if (name == "." || name == "..") {
            continue;
        }
        if (name == ".git") {
            out.repo = true;
            continue;
        }
        struct stat st{};
        const bool is_dir =
            entry->d_type == DT_DIR ||
            (entry->d_type == DT_UNKNOWN &&
             ::fstatat(::dirfd(open.get()), name.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0 &&
             S_ISDIR(st.st_mode));
        (is_dir ? out.dirs : out.files).emplace_back(name);
    }
}

} // namespace

std::vector<fs::path> each_file(const fs::path& tree,
                                const fs::path& rel,
                                const std::function<bool(const fs::path&)>& visit) {
    const tools::UniqueFd top(
        ::open(tree.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    std::vector<fs::path> walked;
    std::vector<fs::path> todo{rel};
    while (!todo.empty()) {
        const auto dir = std::move(todo.back());
        todo.pop_back();
        // Read whole first: `visit` may remove what it is called with.
        const auto in = entries_of(open_below(top.get(), dir));
        if (!in || (in->repo && !dir.empty())) {
            if (!visit(dir / "")) {
                return walked;
            }
            continue;
        }
        if (!std::ranges::all_of(in->files,
                                 [&](const fs::path& name) { return visit(dir / name); })) {
            return walked;
        }
        for (const auto& name : in->dirs) {
            todo.push_back(dir / name);
        }
        walked.push_back(dir);
    }
    return walked;
}

std::expected<Committed, std::string>
files_of(const fs::path& tree, const std::string& commit, const RunCommand& run) {
    // `<mode> <type> <oid>\t<path>`
    const auto listed = git_ok(run, tree, {"ls-tree", "-r", "-z", "--full-tree", commit});
    if (!listed) {
        return std::unexpected(listed.error().message);
    }
    Committed files;
    for (const auto part : std::views::split(std::string_view{*listed}, '\0')) {
        const std::string_view line{part};
        const auto tab = line.find('\t');
        if (tab == std::string_view::npos || !line.contains(" blob ")) {
            continue; // a submodule's commit
        }
        const auto meta = line.substr(0, tab);
        files.emplace(line.substr(tab + 1), meta.substr(meta.rfind(' ') + 1));
    }
    return files;
}

std::string Evidence::Place::inside() const {
    return joined(in);
}

const std::array<Evidence::Rule, 9> Evidence::kRules{{
    {.dir = "node_modules", .made = &Evidence::by_installer},
    {.dir = "node_modules", .made = &Evidence::by_bun},
    {.dir = "node_modules", .made = &Evidence::by_vitest},
    {.dir = ".yarn", .made = &Evidence::by_yarn},
    {.dir = "target", .made = &Evidence::by_cargo},
    {.dir = "__pycache__", .made = &Evidence::by_python},
    {.dir = ".pytest_cache", .made = &Evidence::by_pytest},
    {.dir = ".mypy_cache", .made = &Evidence::by_mypy},
    {.dir = ".ruff_cache", .made = &Evidence::by_ruff},
}};

bool Evidence::again(const fs::path& rel) {
    const auto name = rel.generic_string();
    if (!rel.has_parent_path() && name.starts_with(".env")) {
        return same_bytes_in_files(tree_ / rel, repo_root_ / rel);
    }
    // Any component: a file under `.env.d/` is as secret as `.env` itself.
    if (name.ends_with('/') || name.starts_with("tmp/lol/kept/") ||
        std::ranges::any_of(
            rel, [](const fs::path& part) { return part.native().starts_with(".env"); })) {
        return false;
    }
    // lol's own scratch (decision 004): its logs and leftovers, made again by the next run.
    if (name.starts_with("tmp/lol/") || by_ninja(rel)) {
        return true;
    }
    fs::path dir;
    for (auto part = rel.begin(); part != rel.end(); ++part) {
        dir /= *part;
        for (const auto& rule : kRules) {
            if (*part != rule.dir) {
                continue;
            }
            Place at{.dir = dir, .in = {}};
            std::transform(std::next(part),
                           rel.end(),
                           std::back_inserter(at.in),
                           [](const auto& p) { return p.string(); });
            if (!at.in.empty() && (this->*rule.made)(at)) {
                return true;
            }
        }
    }
    return by_venv(rel);
}

int Evidence::proves(const fs::path& rel) {
    const auto name = rel.filename().string();
    if (is_install_record(name) || one_of(name, "CMakeCache.txt", "CACHEDIR.TAG", "pyvenv.cfg")) {
        return 4;
    }
    if (name == ".gitignore") { // ruff's: its tag names no tool
        return 1;
    }
    if (name == ".rustc_info.json") {
        return 3;
    }
    if (name == ".cargo-lock" || name == "RECORD") {
        return 2;
    }
    const auto dir = rel.parent_path();
    return one_of(name,
                  ".ninja_log",
                  "build.ninja",
                  "invoked.timestamp",
                  "REQUESTED",
                  "direct_url.json") ||
                   dir.filename() == "fingerprint" || dir.parent_path().filename() == ".fingerprint"
               ? 1
               : 0;
}

// ---- Ninja, and CMake with it ------------------------------------------------------------------
// The .ninja_log lists what it built. The nearest build tree above a file answers for it.

bool Evidence::is_ninja_tree(const fs::path& dir) {
    auto [it, fresh] = ninja_trees_.try_emplace(dir);
    if (fresh) {
        const auto at = tree_ / dir;
        it->second = written(at / "CMakeCache.txt") ||
                     (written(at / "build.ninja") && written(at / ".ninja_log"));
    }
    return it->second;
}

bool Evidence::by_ninja(const fs::path& rel) {
    auto dir = rel.parent_path();
    while (!is_ninja_tree(dir)) {
        if (dir.empty()) {
            return false;
        }
        dir = dir.parent_path();
    }
    const auto inside = (dir.empty() ? rel : rel.lexically_relative(dir)).generic_string();
    if (std::ranges::contains(kBuildFiles, inside)) {
        // Without CMake somebody may have written the build.ninja by hand.
        return inside.starts_with(".ninja_") || written(tree_ / dir / "CMakeCache.txt");
    }
    const auto& log = ninja_log(dir);
    const auto output = log.find(inside);
    const auto file = look(tree_ / rel);
    return output != log.end() && file && nanoseconds(file->st_mtim) <= output->second;
}

// `<start ms>\t<end ms>\t<mtime ns>\t<output>\t<command hash>`, one line for each time a command
// made the output, the last one counts. The mtime is the disk's clock as the command started, or as
// the output was written when the rule asks for that (restat). With the command's duration it is
// the latest the command can have written; without it where a rule may say restat, as the program
// could have written meanwhile. 0 = a Ninja before 1.11, which does not say. The log's own mtime
// would not do: a build of something else moves it past what a program wrote to this output
// meanwhile.
const Evidence::NinjaLog& Evidence::ninja_log(const fs::path& dir) {
    auto [it, fresh] = ninja_logs_.try_emplace(dir);
    if (!fresh) {
        return it->second;
    }
    const auto rules = read_file(tree_ / dir / "build.ninja");
    const bool restat = !rules || rules->contains("restat") || rules->contains("include ") ||
                        rules->contains("subninja ");
    std::ifstream log(tree_ / dir / ".ninja_log");
    for (std::string line; std::getline(log, line);) {
        std::array<std::string_view, 5> fields;
        std::string_view rest = line;
        std::size_t n = 0;
        for (; n < fields.size() && !rest.empty(); ++n) {
            fields.at(n) = rest.substr(0, rest.find('\t'));
            rest.remove_prefix(std::min(rest.size(), fields.at(n).size() + 1));
        }
        const auto start = number(fields[0]);
        const auto end = number(fields[1]);
        const auto mtime = number(fields[2]);
        if (n < fields.size() || !start || !end || !mtime || fields[3].empty()) {
            continue; // the header, or half a line
        }
        constexpr std::int64_t kNanosPerMilli = 1'000'000;
        it->second.insert_or_assign(
            fs::path{fields[3]}.lexically_normal().generic_string(),
            *mtime > 0 && !restat
                ? *mtime + (std::max<std::int64_t>(*end - *start, 0) * kNanosPerMilli)
                : *mtime);
    }
    return it->second;
}

// ---- node_modules ------------------------------------------------------------------------------
// An installer that ends writes its record of what it installed, and writes over that same file
// each time after. So the record was made when the first install ended, and a package nobody has
// touched since is as it was unpacked. Later installs do not count: a file patched between two of
// them is older than the second's record. That was tried with npm 7 to 11, yarn 3 and 4, and pnpm
// 10, whose last record is its workspace state. yarn 1 and other pnpm make theirs anew each time:
// what they installed stays. Bun keeps none, but the files themselves, in its cache.

namespace {

// Both its records made by one install, and so neither of them anew by a later one.
bool by_pnpm_10(const fs::path& node_modules, const timespec& state_born) {
    const auto path = node_modules / ".modules.yaml";
    const auto text = written(path) ? read_file(path) : std::unexpected(Error{});
    const auto first = os::born(path);
    return text && text->contains("\"pnpm@10.") && first && no_newer(*first, state_born) &&
           state_born.tv_sec - first->tv_sec < 2;
}

} // namespace

std::optional<Evidence::Install> Evidence::installed(const fs::path& dir) {
    struct Installer {
        std::string_view record;
        std::string_view lockfile; // beside node_modules, in the commit
    };

    static constexpr std::array<Installer, 5> kInstallers{
        {{.record = ".package-lock.json", .lockfile = "package-lock.json"},
         {.record = ".package-lock.json", .lockfile = "npm-shrinkwrap.json"},
         {.record = ".pnpm-workspace-state-v1.json", .lockfile = "pnpm-lock.yaml"},
         {.record = ".pnpm-workspace-state.json", .lockfile = "pnpm-lock.yaml"},
         {.record = ".yarn-state.yml", .lockfile = "yarn.lock"}}};
    auto [it, fresh] = installs_.try_emplace(dir);
    if (!fresh) {
        return it->second;
    }
    for (const auto& [record, lockfile] : kInstallers) {
        const auto path = tree_ / dir / "node_modules" / record;
        const auto last = written(path);
        const auto first = os::born(path);
        // Made after it was last written: a copy with its old times, which says nothing.
        if (last && first && no_newer(*first, *last) &&
            committed_.contains((dir / lockfile).generic_string()) &&
            (!record.starts_with(".pnpm") || by_pnpm_10(path.parent_path(), *first))) {
            if (const auto began = os::born(path.parent_path())) {
                return it->second = Install{.began = *began, .ended = *first};
            }
        }
    }
    // A workspace's package: the record is in the node_modules of the workspace.
    return it->second = dir.empty() ? std::nullopt : installed(dir.parent_path());
}

bool Evidence::untouched(const fs::path& package, const Install& by) {
    auto [it, fresh] = packages_.try_emplace(package, false);
    if (!fresh) {
        return it->second;
    }
    const auto old = [&](const fs::path& rel) {
        const auto st = look(tree_ / rel);
        if (!st || rel.native().ends_with('/')) {
            return false;
        }
        // A change of the link count moves the ctime, and pnpm links files out of its store that
        // other checkouts link to as well: there, when the bytes were written.
        if (S_ISREG(st->st_mode) && st->st_nlink > 1) {
            return no_newer(st->st_mtim, by.ended);
        }
        // Older than node_modules itself: the clock was set back, and says nothing.
        return no_newer(by.began, st->st_ctim) && no_newer(st->st_ctim, by.ended);
    };
    std::error_code ec;
    bool all = true;
    if (fs::is_directory(fs::symlink_status(tree_ / package, ec))) {
        each_file(tree_, package, [&](const fs::path& rel) { return all = old(rel); });
    } else {
        all = old(package);
    }
    return it->second = all;
}

bool Evidence::by_installer(const Place& at) {
    const auto by = installed(at.dir.parent_path());
    if (!by) {
        return false;
    }
    if (is_install_record(at.inside()) || at.inside() == ".pnpm/lock.yaml") {
        return true;
    }
    // The package it is in: whole and as unpacked, or it stays whole.
    auto package = at.dir;
    auto name = at.in.begin();
    for (auto part = at.in.begin(); part != at.in.end(); ++part) {
        if (*part == "node_modules" && std::next(part) != at.in.end()) {
            name = std::next(part);
        }
    }
    for (auto part = at.in.begin(); part != name; ++part) {
        package /= *part;
    }
    package /= *name;
    if (name->starts_with('@') && std::next(name) != at.in.end()) {
        package /= *std::next(name);
    }
    const auto st = look(tree_ / package);
    return st && !S_ISREG(st->st_mode) && untouched(package, *by); // a file is no package
}

// The nearest bun.lock tells, for a workspace's own node_modules the one above it.
bool Evidence::by_bun(const Place& at) {
    auto top = at.dir.parent_path();
    while (!committed_.contains((top / "bun.lock").generic_string())) {
        if (top.empty()) {
            return false;
        }
        top = top.parent_path();
    }
    auto [it, fresh] = bun_.try_emplace(top);
    if (fresh) {
        const auto cache = bun_cache(env_);
        const auto lock = committed_text((top / "bun.lock").generic_string());
        if (cache && lock) {
            it->second.emplace(tree_ / top, *lock, *cache);
        }
    }
    return it->second && it->second->made(top.empty() ? at.dir : at.dir.lexically_relative(top),
                                          at.inside(),
                                          bytes_);
}

bool Evidence::by_vitest(const Place& at) {
    constexpr std::size_t kSha1 = 40;
    const auto sha1 = [](std::string_view name) {
        return name.size() == kSha1 && all_in(name, kHex);
    };
    const auto& in = at.in;
    if (in.front() == ".vite") {
        // The tag is there since Vitest 4: the results say themselves whose they are.
        const auto text = read_file(tree_ / at.dir / at.inside());
        return in.size() > 2 && in[1] == "vitest" && text &&
               ((in.size() == 4 && sha1(in[2]) && in[3] == "results.json" &&
                 text->starts_with(R"({"version":)")) ||
                (at.inside() == ".vite/vitest/CACHEDIR.TAG" &&
                 tagged(at.dir / ".vite/vitest", "Vitest")));
    }
    return in.size() == 2 && in.front() == ".vitest-cache" &&
           tagged(at.dir / ".vitest-cache", "Vitest") &&
           (one_of(in[1], "CACHEDIR.TAG", "_metadata.json") || sha1(in[1]) ||
            (in[1].starts_with("_manifest-vt-") && in[1].ends_with(".json")));
}

bool Evidence::by_yarn(const Place& at) {
    return at.inside() == "install-state.gz" &&
           committed_.contains((at.dir.parent_path() / "yarn.lock").generic_string());
}

// ---- Cargo -------------------------------------------------------------------------------------
// Cargo names what it makes by a hash of the unit it compiled, and keeps a fingerprint of each
// unit: one directory that tells when the unit's compile began and when it ended. Two layouts:
// <profile>/{.fingerprint,deps,build}/ and, since 1.9x, <profile>/build/<package>/<hash>/.

bool Evidence::CargoUnit::wrote(const struct stat& st) const {
    // By mtime: Cargo sets it to when the unit began, and links what it made to another name later.
    return began && ended && no_newer(*began, st.st_mtim) && no_newer(st.st_mtim, *ended);
}

bool Evidence::tagged(const fs::path& dir, std::string_view tool) {
    auto [it, fresh] = tags_.try_emplace(dir);
    if (fresh) {
        const auto path = tree_ / dir / "CACHEDIR.TAG";
        auto text = written(path) ? read_file(path) : std::unexpected(Error{});
        it->second = text ? std::move(*text) : std::string{};
    }
    return it->second.starts_with("Signature: 8a477f597d28d172789f06886806bc55") &&
           (tool.empty() || it->second.contains(std::format("created by {}", tool)));
}

namespace {

bool fingerprint_name(std::string_view name) {
    if (name == "invoked.timestamp") {
        return true;
    }
    for (const auto* prefix : {"dep-", "output-"}) {
        name.remove_prefix(name.starts_with(prefix) ? std::string_view{prefix}.size() : 0);
    }
    return std::ranges::any_of(
        std::to_array<std::string_view>(
            {"lib-", "bin-", "test-", "example-", "bench-", "build-script-", "run-build-script-"}),
        [&](std::string_view kind) { return name.starts_with(kind); });
}

bool run_name(std::string_view name) {
    return one_of(name, "invoked.timestamp", "output", "root-output", "stdout", "stderr");
}

// `<crate>-<session>/s-<…>.lock` and `<crate>-<session>/s-<…>/<file>`: rustc's incremental state.
bool incremental_name(std::span<const std::string> in) {
    if (in.size() < 2 || in.size() > 3 || !in[1].starts_with("s-") ||
        !all_in(in[0].substr(in[0].rfind('-') + 1), kBase36)) {
        return false;
    }
    if (in.size() == 2) {
        return in[1].ends_with(".lock") &&
               all_in(std::string_view{in[1]}.substr(0, in[1].size() - 5),
                      "-0123456789abcdefghijklmnopqrstuvwxyz");
    }
    const std::string_view file{in[2]};
    return one_of(
               file, "dep-graph.bin", "query-cache.bin", "work-products.bin", "metadata.rmeta") ||
           (file.ends_with(".o") && all_in(file.substr(0, file.size() - 2), kBase36));
}

} // namespace

Evidence::CargoProfile& Evidence::cargo_profile(const fs::path& dir) {
    auto [it, fresh] = cargo_.try_emplace(dir);
    if (!fresh) {
        return it->second;
    }
    auto& units = it->second.units;
    // What the fingerprint in `at` tells, and the run in `run` when it is a build script's.
    const auto add = [&](std::string_view hash, const fs::path& at, const fs::path& run) {
        auto& unit = units[std::string{hash}];
        unit.began = written(at / "invoked.timestamp");
        if (!unit.began) {
            unit.began = written(run / "invoked.timestamp");
        }
        std::error_code ec;
        for (fs::directory_iterator f(at, ec), end; !ec && f != end; f.increment(ec)) {
            if (const auto when = written(f->path()); when && f->path().extension() == ".json") {
                unit.names.push_back(f->path().stem().string());
                unit.ended = unit.ended && no_newer(*when, *unit.ended) ? unit.ended : when;
            }
        }
    };
    const auto profile = tree_ / dir;
    std::error_code ec;
    for (fs::directory_iterator f(profile / ".fingerprint", ec), end; !ec && f != end;
         f.increment(ec)) {
        const auto name = f->path().filename();
        if (const auto hash = unit_hash(name.native()); !hash.empty()) {
            add(hash, f->path(), profile / "build" / name);
        }
    }
    for (fs::directory_iterator f(profile / "build", ec), end; !ec && f != end; f.increment(ec)) {
        std::error_code in_ec;
        for (fs::directory_iterator u(f->path(), in_ec); !in_ec && u != end; u.increment(in_ec)) {
            if (fs::is_directory(u->path() / "fingerprint", in_ec)) {
                add(u->path().filename().native(), u->path() / "fingerprint", u->path() / "run");
            }
        }
    }
    return it->second;
}

// Is the file `in`, below the profile's own directory, one that a unit of Cargo's made? By the
// unit's hash in its name, else by when it was written: while that unit ran.
bool Evidence::cargo_unit_made(const fs::path& profile, const std::vector<std::string>& in) {
    const auto& units = cargo_profile(profile).units;
    const auto unit = [&units](std::string_view hash) {
        const auto it = units.find(hash);
        return it != units.end() ? &it->second : nullptr;
    };
    const auto of_unit = [&](std::string_view name) {
        return unit(unit_hash(name.substr(0, name.find('.')))) != nullptr;
    };
    const auto& kind = in.front();
    const auto& name = in.back();
    const auto st = look(tree_ / profile / joined(in));
    if (!st) {
        return false;
    }
    if (kind == "incremental") {
        return incremental_name(std::span{in}.subspan(1));
    }
    if (kind == ".fingerprint") {
        return in.size() == 3 && !unit_hash(in[1]).empty() && fingerprint_name(name);
    }
    if (kind == "examples") {
        return in.size() == 2 && of_unit(name);
    }
    if (kind == "deps") {
        // A library for others than Cargo has no hash in its name (`libapp.so`, `app.d`).
        const auto stem = name.substr(0, name.find('.'));
        const auto crate = stem.substr(stem.starts_with("lib") ? 3 : 0);
        return in.size() == 2 && (of_unit(name) || std::ranges::any_of(units, [&](const auto& u) {
                                      return u.second.wrote(*st) &&
                                             std::ranges::contains(u.second.names, "lib-" + crate);
                                  }));
    }
    if (kind != "build" || in.size() < 3) {
        return false;
    }
    if (const auto* of = unit(unit_hash(in[1]))) { // build/<package>-<hash>/
        return in.size() == 3 ? run_name(name) || name.starts_with("build-script-") || of_unit(name)
                              : in[2] == "out" && of->wrote(*st);
    }
    const auto* of = in.size() > 4 ? unit(in[2]) : nullptr; // build/<package>/<hash>/
    if (of == nullptr) {
        return false;
    }
    return (in[3] == "fingerprint" && in.size() == 5 && fingerprint_name(name)) ||
           (in[3] == "run" && in.size() == 5 && run_name(name)) ||
           (in[3] == "out" && (of_unit(name) || of->wrote(*st)));
}

// Is `name` (`app`, `libapp.so`, `examples/app`) what Cargo links out of a unit's own directory for
// people to find, or the `.d` file that says what went into one?
bool Evidence::cargo_final(const fs::path& profile, const std::string& name) {
    const auto path = tree_ / profile / name;
    const auto st = look(path);
    if (!st || !S_ISREG(st->st_mode)) {
        return false;
    }
    if (name.ends_with(".d")) {
        const auto text = read_file(path);
        const auto target = text ? text->substr(0, text->find(": ")) : std::string{};
        const auto its = "/" + (profile / name).generic_string();
        return target.starts_with('/') && target.contains(its.substr(0, its.size() - 2));
    }
    auto& linked = cargo_profile(profile).linked;
    if (!linked) {
        linked.emplace();
        for (const auto* dir : {"deps", "build", "examples"}) {
            each_file(tree_, profile / dir, [&](const fs::path& rel) {
                const auto unit = look(tree_ / rel);
                std::vector<std::string> in;
                for (const auto& part : rel.lexically_relative(profile)) {
                    in.push_back(part.string());
                }
                if (unit && S_ISREG(unit->st_mode) && unit->st_nlink > 1 &&
                    cargo_unit_made(profile, in)) {
                    linked->emplace(unit->st_dev, unit->st_ino);
                }
                return true;
            });
        }
    }
    return linked->contains({st->st_dev, st->st_ino});
}

bool Evidence::by_cargo(const Place& at) {
    if (!tagged(at.dir, "cargo")) {
        return false;
    }
    if (at.in.size() == 1 && one_of(at.in[0], "CACHEDIR.TAG", ".rustc_info.json")) {
        return true;
    }
    if (!written(tree_ / at.dir / ".rustc_info.json")) {
        return false;
    }
    if (at.in.size() == 1) {
        return at.in[0] == ".rustdoc_fingerprint.json";
    }
    // <profile>/, or <triple>/<profile>/ with a tag of its own.
    auto profile = at.dir / at.in[0];
    auto rest = at.in.begin() + 1;
    if (!written(tree_ / profile / ".cargo-lock")) {
        if (at.in.size() == 2) {
            return at.in[1] == "CACHEDIR.TAG" && tagged(profile, "cargo");
        }
        profile /= *rest++;
        if (!written(tree_ / profile / ".cargo-lock")) {
            return false;
        }
    }
    const std::vector<std::string> in(rest, at.in.end());
    if (in.size() == 1 &&
        one_of(in[0], ".cargo-lock", ".cargo-build-lock", ".cargo-artifact-lock")) {
        const auto st = look(tree_ / profile / in[0]);
        return st && st->st_size == 0;
    }
    if (in.size() == 1 || (in.size() == 2 && in[0] == "examples")) {
        return cargo_final(profile, joined(in)) || (in.size() == 2 && cargo_unit_made(profile, in));
    }
    return cargo_unit_made(profile, in);
}

// ---- Python ------------------------------------------------------------------------------------

// `__pycache__/<module>.cpython-<version>[…].pyc`: compiled from the source beside the directory.
bool Evidence::by_python(const Place& at) {
    const auto source = compiled_from(at.dir / at.inside());
    if (!source) {
        return false;
    }
    const auto git_has = committed_.find(source->generic_string());
    if (git_has == committed_.end()) {
        return false;
    }
    if (!look(tree_ / *source)) {
        return true; // gone before it: git has it
    }
    const auto text = read_file(tree_ / *source);
    if (!text) {
        return false;
    }
    BlobHash hash(git_has->second.size(), text->size());
    hash.feed(*text);
    return hash.hex() == git_has->second;
}

std::optional<std::string> Evidence::committed_text(const std::string& rel) const {
    const auto file = committed_.find(rel);
    if (file == committed_.end()) {
        return std::nullopt;
    }
    auto text = git_ok(run_, tree_, {"cat-file", "blob", file->second});
    return text ? std::optional{std::move(*text)} : std::nullopt;
}

const std::unordered_set<std::string>& Evidence::named_packages() {
    if (named_) {
        return *named_;
    }
    named_.emplace();
    for (const auto& [rel, oid] : committed_) {
        const auto name = fs::path{rel}.filename().string();
        if (one_of(name,
                   "pyproject.toml",
                   "uv.lock",
                   "poetry.lock",
                   "pdm.lock",
                   "pylock.toml",
                   "Pipfile",
                   "Pipfile.lock",
                   "setup.py",
                   "setup.cfg") ||
            (rel.contains("requirements") && (name.ends_with(".txt") || name.ends_with(".in")))) {
            add_package_names(committed_text(rel).value_or(""), *named_);
        }
    }
    return *named_;
}

// In a virtual environment, whatever it is called: the nearest directory with a pyvenv.cfg.
bool Evidence::by_venv(const fs::path& rel) {
    for (auto dir = rel.parent_path(); !dir.empty(); dir = dir.parent_path()) {
        auto [it, fresh] = venvs_.try_emplace(dir);
        if (fresh && written(tree_ / dir / "pyvenv.cfg")) {
            // The trash gave the worktree another name; what is in it still has the old one.
            const auto name = tree_.filename().string();
            const auto home = tree_.parent_path();
            it->second.emplace(
                Venv::Place{.tree = tree_,
                            .was = home.filename() == kTrash
                                       ? home.parent_path() / name.substr(name.find('-') + 1)
                                       : tree_,
                            .main = repo_root_,
                            .rel = dir},
                [this](const fs::path& p) { return committed_.contains(p.generic_string()); },
                named_packages());
        }
        if (it->second) {
            return it->second->made(rel.lexically_relative(dir), bytes_);
        }
    }
    return false;
}

// Caches that carry the tool's own tag: only the names it gives its files.

bool Evidence::by_pytest(const Place& at) {
    return tagged(at.dir, "pytest") && one_of(at.inside(),
                                              "CACHEDIR.TAG",
                                              ".gitignore",
                                              "README.md",
                                              "v/cache/nodeids",
                                              "v/cache/lastfailed",
                                              "v/cache/stepwise");
}

bool Evidence::by_mypy(const Place& at) {
    if (!tagged(at.dir, "mypy")) {
        return false;
    }
    const std::string_view name{at.in.back()};
    if (at.in.size() == 1) {
        return one_of(name, "CACHEDIR.TAG", ".gitignore", "missing_stubs");
    }
    const auto shard = name.starts_with("cache.") && name.ends_with(".db") &&
                       all_in(name.substr(5, name.size() - 7), ".0123456789");
    return all_in(at.in[0], ".0123456789") &&
           ((at.in.size() == 2 && (shard || name == "@plugins_snapshot.json")) ||
            std::ranges::any_of(
                std::to_array<std::string_view>(
                    {".data.json", ".meta.json", ".data.ff", ".meta.ff", ".meta_ex.ff"}),
                [&](std::string_view end) { return name.ends_with(end); }));
}

bool Evidence::by_ruff(const Place& at) {
    // Its tag names no tool; the .gitignore beside it does.
    const auto by = read_file(tree_ / at.dir / ".gitignore");
    if (at.inside() == "CACHEDIR.TAG") {
        return tagged(at.dir, "");
    }
    return by && by->contains("created by ruff") && tagged(at.dir, "") &&
           (at.inside() == ".gitignore" ||
            (at.in.size() == 2 && all_in(at.in[0], ".0123456789") && all_in(at.in[1], kDigits)));
}

} // namespace lol::app::worktrees
