#include "lol/app/worktree_installs.hpp"

#include "lol/app/worktree_git.hpp"
#include "lol/net/digest.hpp"
#include "lol/os/file.hpp"
#include "lol/tools/fs.hpp"

#include <fcntl.h>
#include <openssl/evp.h>
#include <unistd.h>

#include <boost/json/monotonic_resource.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/parse_options.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstddef>
#include <format>
#include <functional>
#include <iterator>
#include <memory>
#include <ranges>
#include <system_error>
#include <utility>

namespace lol::app::worktrees {

namespace fs = std::filesystem;
namespace json = boost::json;

namespace {

// The SHA-256 of the file `p`, as a wheel's RECORD writes it: base64 for URLs, without its `=`.
// "" = it cannot be read to its end, or `stop` came first.
std::string sha256(const fs::path& p, const std::stop_token& stop) {
    struct Free {
        void operator()(EVP_MD_CTX* c) const { EVP_MD_CTX_free(c); }
    };

    const tools::UniqueFd file(::open(p.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    const std::unique_ptr<EVP_MD_CTX, Free> ctx(EVP_MD_CTX_new());
    if (!file || !ctx || EVP_DigestInit_ex(ctx.get(), net::sha256(), nullptr) != 1) {
        return {};
    }
    std::vector<char> piece(256UZ * 1024);
    for (;;) {
        const auto n = stop.stop_requested() ? -1 : ::read(file.get(), piece.data(), piece.size());
        if (n == 0) {
            break;
        }
        if (n < 0 && !stop.stop_requested() && errno == EINTR) {
            continue;
        }
        if (n < 0 || EVP_DigestUpdate(ctx.get(), piece.data(), static_cast<std::size_t>(n)) != 1) {
            return {};
        }
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> sum{};
    unsigned int size = 0;
    if (EVP_DigestFinal_ex(ctx.get(), sum.data(), &size) != 1) {
        return {};
    }
    std::array<unsigned char, (4UZ * ((EVP_MAX_MD_SIZE + 2) / 3)) + 1> text{};
    const auto length = EVP_EncodeBlock(text.data(), sum.data(), static_cast<int>(size));
    std::string out(text.begin(), text.begin() + length);
    out.erase(std::min(out.find('='), out.size()));
    std::ranges::replace(out, '+', '-');
    std::ranges::replace(out, '/', '_');
    return out;
}

} // namespace

bool Bytes::hashed(const fs::path& file, std::string_view sha) {
    if (later) {
        owed = true;
        return true;
    }
    return !sha.empty() && sha256(file, stop) == sha;
}

bool Bytes::same(const fs::path& a, const fs::path& b) {
    return hashed(a, later ? std::string{} : sha256(b, stop));
}

std::optional<fs::path> compiled_from(const fs::path& compiled) {
    const auto name = compiled.filename().string();
    const auto dot = name.find('.');
    if (compiled.parent_path().filename() != "__pycache__" || !name.ends_with(".pyc") ||
        !name.substr(dot).starts_with(".cpython-")) {
        return std::nullopt;
    }
    return compiled.parent_path().parent_path() / (name.substr(0, dot) + ".py");
}

// ---- Bun ---------------------------------------------------------------------------------------

namespace {

// `@scope/name` or `name`, and what is below it: `in` starts in a node_modules.
struct InPackage {
    std::string package{};
    fs::path inside{};
};

InPackage in_package(const fs::path& in) {
    InPackage out;
    for (const auto& part : in) {
        if (out.package.empty()) {
            out.package = part.string();
        } else if (out.package.starts_with('@') && !out.package.contains('/')) {
            out.package += "/" + part.string();
        } else {
            out.inside /= part;
        }
    }
    return out;
}

// The part of `rel` below the innermost node_modules it goes through; empty = through none.
fs::path below_modules(const fs::path& rel) {
    fs::path out;
    bool through = false;
    for (const auto& part : rel) {
        if (part == "node_modules") {
            through = true;
            out.clear();
        } else if (through) {
            out /= part;
        }
    }
    return out;
}

// Of a key of bun.lock, the packages it is installed below and its own name: `@w/a/@x/b` is `@x/b`.
std::string_view own_name(std::string_view key) {
    const auto slash = key.rfind('/');
    if (slash == std::string_view::npos) {
        return key;
    }
    const auto before = key.substr(0, slash).rfind('/');
    const auto from = before == std::string_view::npos ? 0 : before + 1;
    return key[from] == '@' ? key.substr(from) : key.substr(slash + 1);
}

std::string text_of(const json::object& in, std::string_view key) {
    const auto* v = in.if_contains(key);
    return v != nullptr && v->is_string() ? std::string{v->get_string()} : std::string{};
}

std::string plain(std::string_view path) {
    return fs::path{path}.lexically_normal().generic_string();
}

} // namespace

std::optional<fs::path> bun_cache(const config::EnvLookup& env) {
    if (const auto dir = env("BUN_INSTALL_CACHE_DIR")) {
        return fs::path{*dir};
    }
    if (const auto dir = env("BUN_INSTALL")) {
        return fs::path{*dir} / "install/cache";
    }
    for (const auto* home : {"XDG_CACHE_HOME", "HOME"}) {
        if (const auto dir = env(home)) {
            return fs::path{*dir} / ".bun/install/cache";
        }
    }
    return std::nullopt;
}

BunInstall::BunInstall(fs::path top, std::string_view lock, fs::path cache)
    : top_(std::move(top)), cache_(std::move(cache)) {
    json::monotonic_resource memory;
    boost::system::error_code ec;
    json::parse_options options;
    options.allow_trailing_commas = true;
    const auto parsed = json::parse(lock, ec, &memory, options);
    if (ec || !parsed.is_object()) {
        return; // it names nothing, so nothing is made by it
    }
    // `"bin": "./cli.js"` is a command of the package's own name.
    const auto add_commands = [this](std::string_view package, const json::object& info) {
        const auto* bin = info.if_contains("bin");
        if (bin != nullptr && bin->is_string()) {
            commands_[std::string{package.substr(package.find('/') + 1)}].insert(
                plain(bin->get_string()));
        } else if (bin != nullptr && bin->is_object()) {
            for (const auto& [name, file] : bin->get_object()) {
                if (file.is_string()) {
                    commands_[std::string{name}].insert(plain(file.get_string()));
                }
            }
        }
    };
    if (const auto* all = parsed.get_object().if_contains("workspaces");
        all != nullptr && all->is_object()) {
        for (const auto& [dir, info] : all->get_object()) {
            if (info.is_object() && !dir.empty()) {
                auto name = text_of(info.get_object(), "name");
                add_commands(name, info.get_object());
                workspaces_.emplace(plain(dir), std::move(name));
            }
        }
    }
    // `"<where>": ["<name>@<version>", "<registry>", {…}, "<integrity>"]` for one of a registry.
    if (const auto* all = parsed.get_object().if_contains("packages");
        all != nullptr && all->is_object()) {
        for (const auto& [where, entry] : all->get_object()) {
            const auto* of = entry.if_array();
            if (of == nullptr || of->size() != 4 || !(*of)[0].is_string() ||
                !(*of)[2].is_object() || !(*of)[3].is_string() ||
                !std::string_view{(*of)[3].get_string()}.starts_with("sha")) {
                continue;
            }
            const std::string_view what{(*of)[0].get_string()};
            const auto package = what.substr(0, what.find('@', 1));
            add_commands(package, (*of)[2].get_object());
            packages_[std::string{own_name(where)}].emplace(package);
            packages_[std::string{package}].emplace(package); // in the store, also of an alias
        }
    }
}

// `<cache>/left-pad/1.3.0@@@1` is the index's link to `<cache>/left-pad@1.3.0@@@1/`.
std::vector<BunInstall::Unpacked>& BunInstall::unpacked(const std::string& package) {
    auto [it, fresh] = unpacked_.try_emplace(package);
    std::error_code ec;
    for (fs::directory_iterator link(cache_ / package, ec), end; fresh && !ec && link != end;
         link.increment(ec)) {
        std::error_code link_ec;
        auto dir = cache_ / std::format("{}@{}", package, link->path().filename().string());
        const auto began = os::born(dir);
        const auto ended = os::born(link->path());
        if (link->is_symlink(link_ec) && began && ended) {
            it->second.push_back({.dir = std::move(dir), .began = *began, .ended = *ended});
        }
    }
    return it->second;
}

bool BunInstall::made_link(const fs::path& rel,
                           const std::string& package,
                           const fs::path& inside) const {
    std::error_code ec;
    const auto to = fs::read_symlink(top_ / rel, ec);
    const auto target = (rel.parent_path() / to).lexically_normal();
    if (ec || to.is_absolute() || target.native().starts_with("..")) {
        return false;
    }
    if (package == ".bin") {
        const auto command = commands_.find(inside.string());
        return command != commands_.end() &&
               command->second.contains(in_package(below_modules(target)).inside.generic_string());
    }
    if (!inside.empty()) {
        return false; // no package of a registry holds a link
    }
    const auto workspace = workspaces_.find(target.generic_string());
    return workspace != workspaces_.end()
               ? workspace->second == package
               : packages_.contains(package) &&
                     target.generic_string().contains("node_modules/.bun/");
}

bool BunInstall::made(const fs::path& modules, const fs::path& in, Bytes& bytes) {
    const auto rel = modules / in;
    const auto file = top_ / rel;
    const auto [package, inside] = in_package(in);
    const auto ours = look(file);
    if (ours && S_ISLNK(ours->st_mode)) {
        return made_link(rel, package, inside);
    }
    const auto named = packages_.find(package);
    if (!ours || !S_ISREG(ours->st_mode) || named == packages_.end() || inside.empty()) {
        return false;
    }
    const auto as_unpacked = [&](const Unpacked& version) {
        const auto path = version.dir / inside;
        const auto cached = look(path);
        if (!cached || !S_ISREG(cached->st_mode) || !no_newer(version.began, cached->st_mtim) ||
            !no_newer(cached->st_mtim, version.ended)) {
            return false;
        }
        const bool same_file = cached->st_dev == ours->st_dev && cached->st_ino == ours->st_ino;
        return same_file || (cached->st_size == ours->st_size && bytes.same(file, path));
    };
    return std::ranges::any_of(named->second, [&](const std::string& name) {
        auto& versions = unpacked(name);
        const auto it = std::ranges::find_if(versions, as_unpacked);
        if (it == versions.end()) {
            return false;
        }
        std::iter_swap(versions.begin(), it); // where the package's next file is, too
        return true;
    });
}

// ---- Python ------------------------------------------------------------------------------------

namespace {

// As PEP 503 compares them: `My.Proj`, `my_proj` and `my-proj` are one.
std::string normal_name(std::string_view name) {
    std::string out;
    for (const char c : name) {
        if (c != '-' && c != '_' && c != '.') {
            out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        } else if (!out.empty() && out.back() != '-') {
            out += '-';
        }
    }
    return out;
}

// One line of a RECORD: `<path>,sha256=<hash>,<size>`, the path in quotes when it has a comma.
struct RecordLine {
    std::string path{};
    std::string_view hash{};
    std::string_view size{};
};

std::optional<RecordLine> record_line(std::string_view line) {
    const auto size = line.rfind(',');
    const auto hash = size == std::string_view::npos || size == 0 ? std::string_view::npos
                                                                  : line.rfind(',', size - 1);
    if (hash == std::string_view::npos) {
        return std::nullopt;
    }
    RecordLine out{.path = std::string{line.substr(0, hash)},
                   .hash = line.substr(hash + 1, size - hash - 1),
                   .size = line.substr(size + 1)};
    if (out.path.size() > 1 && out.path.front() == '"' && out.path.back() == '"') {
        out.path = out.path.substr(1, out.path.size() - 2);
        for (auto at = out.path.find("\"\""); at != std::string::npos;
             at = out.path.find("\"\"", at + 1)) {
            out.path.erase(at, 1);
        }
    }
    const bool fits = (out.hash.empty() || out.hash.contains('=')) &&
                      out.size.find_first_not_of("0123456789") == std::string_view::npos;
    return fits ? std::optional{std::move(out)} : std::nullopt;
}

std::string replaced(std::string text, const std::string& what, const std::string& by) {
    for (auto at = text.find(what); !what.empty() && at != std::string::npos;
         at = text.find(what, at + by.size())) {
        text.replace(at, what.size(), by);
    }
    return text;
}

// Will the next install bring the package whose `.dist-info` is at `info`?
bool comes_again(const fs::path& info,
                 const fs::path& was,
                 const std::function<bool(const fs::path&)>& committed,
                 const std::unordered_set<std::string>& named) {
    const auto dir = info.filename().string(); // `my_proj-0.1.0.dist-info`
    const auto name = normal_name(dir.substr(0, dir.find('-')));
    if (look(info / "REQUESTED") && !named.contains(name) && name != "pip" &&
        name != "setuptools" && name != "wheel") {
        return false; // somebody asked for it by hand
    }
    if (!look(info / "direct_url.json")) {
        return true; // of an index
    }
    const auto text = read_file(info / "direct_url.json");
    boost::system::error_code ec;
    const auto from = text ? json::parse(*text, ec) : json::value{};
    if (ec || !from.is_object()) {
        return false;
    }
    const auto* how = from.get_object().if_contains("dir_info");
    const auto* editable =
        how != nullptr && how->is_object() ? how->get_object().if_contains("editable") : nullptr;
    const auto url = text_of(from.get_object(), "url");
    const auto tree = "file://" + was.string();
    if (editable == nullptr || *editable != json::value(true) || !url.starts_with(tree) ||
        (url.size() > tree.size() && url[tree.size()] != '/')) {
        return false;
    }
    const auto project = fs::path{url.substr(std::min(url.size(), tree.size() + 1))};
    return committed(project / "pyproject.toml") || committed(project / "setup.py");
}

} // namespace

void add_package_names(std::string_view text, std::unordered_set<std::string>& names) {
    const auto in_name = [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '_' || c == '.';
    };
    for (auto at = text.begin(); at != text.end();) {
        const auto from = std::find_if(at, text.end(), in_name);
        at = std::find_if_not(from, text.end(), in_name);
        if (from != at) {
            names.insert(normal_name({from, at}));
        }
    }
}

Venv::Venv(Place at,
           const std::function<bool(const fs::path&)>& committed,
           const std::unordered_set<std::string>& named)
    : at_(std::move(at)) {
    const auto top = at_.tree / at_.rel;
    // `lib64` is a link to `lib`, or has packages of its own.
    for (const auto* lib : {"lib", "lib64"}) {
        std::error_code ec;
        if (!fs::is_directory(fs::symlink_status(top / lib, ec))) {
            continue;
        }
        for (fs::directory_iterator python(top / lib, ec), end; !ec && python != end;
             python.increment(ec)) {
            const auto site = python->path() / "site-packages";
            std::error_code in_ec;
            for (fs::directory_iterator info(site, in_ec); !in_ec && info != end;
                 info.increment(in_ec)) {
                if (info->path().extension() == ".dist-info") {
                    add(info->path().lexically_relative(top),
                        comes_again(info->path(), at_.was, committed, named));
                }
            }
        }
    }
}

void Venv::add(const fs::path& info, bool again) {
    const auto text = read_file(at_.tree / at_.rel / info / "RECORD");
    if (!text) {
        return;
    }
    std::vector<RecordLine> lines;
    for (const auto part : std::views::split(std::string_view{*text}, '\n')) {
        std::string_view line{part};
        line.remove_suffix(line.ends_with('\r') ? 1 : 0);
        if (line.empty()) {
            continue;
        }
        if (auto parsed = record_line(line)) {
            lines.push_back(std::move(*parsed));
        } else {
            again = false; // somebody's own line
        }
    }
    constexpr std::string_view kSha256 = "sha256=";
    for (const auto& line : lines) {
        const auto inside = (info.parent_path() / line.path).lexically_normal().generic_string();
        Recorded file;
        if (again && line.hash.starts_with(kSha256)) {
            file.sha256 = line.hash.substr(kSha256.size());
            std::from_chars(line.size.data(), line.size.data() + line.size.size(), file.size);
        }
        // Without a hash: the RECORD itself, or what was compiled as it was installed.
        if (!again || !file.sha256.empty()) {
            recorded_.insert_or_assign(inside, std::move(file));
        }
    }
    if (again) {
        records_.insert(info / "RECORD");
    }
}

std::vector<std::string> Venv::in_main(std::string text) const {
    auto moved = replaced(std::move(text), at_.was.string(), at_.main.string());
    // The prompt is the name of the directory, when the project has none.
    auto renamed = replaced(moved, at_.was.filename().string(), at_.main.filename().string());
    return {std::move(moved), std::move(renamed)};
}

bool Venv::as_in_main(const fs::path& inside) const {
    constexpr off_t kReadAtOnce = off_t{1024} * 1024; // a script, a tag: no program
    const auto here = at_.tree / at_.rel / inside;
    const auto there = at_.main / at_.rel / inside;
    const auto ours = look(here);
    const auto theirs = look(there);
    if (!ours || !theirs || (ours->st_mode & S_IFMT) != (theirs->st_mode & S_IFMT) ||
        (ours->st_dev == theirs->st_dev && ours->st_ino == theirs->st_ino)) {
        return false; // the same file by another way is no second one
    }
    if (S_ISLNK(ours->st_mode)) {
        std::error_code ec;
        const auto to = fs::read_symlink(there, ec);
        const auto from = ec ? fs::path{} : fs::read_symlink(here, ec);
        return !ec && std::ranges::contains(in_main(from.string()), to.string());
    }
    if (!S_ISREG(ours->st_mode) || ours->st_size > kReadAtOnce || theirs->st_size > kReadAtOnce) {
        return false;
    }
    auto text = read_file(here);
    const auto same = read_file(there);
    return text && same && std::ranges::contains(in_main(std::move(*text)), *same);
}

// Versions and paths are the tools' own; any other line is one people set.
bool Venv::config_made() const {
    constexpr std::array<std::string_view, 12> kFound{"home",
                                                      "implementation",
                                                      "version",
                                                      "version_info",
                                                      "python-version",
                                                      "executable",
                                                      "command",
                                                      "base-prefix",
                                                      "base-exec-prefix",
                                                      "base-executable",
                                                      "uv",
                                                      "virtualenv"};
    const auto ours = read_file(at_.tree / at_.rel / "pyvenv.cfg");
    const auto theirs = read_file(at_.main / at_.rel / "pyvenv.cfg");
    if (!ours) {
        return false;
    }
    std::set<std::string, std::less<>> known{"", "include-system-site-packages = false"};
    if (theirs) {
        for (const auto line : std::views::split(std::string_view{*theirs}, '\n')) {
            known.emplace(std::string_view{line});
        }
    }
    return std::ranges::all_of(
        std::views::split(std::string_view{*ours}, '\n'), [&](const auto part) {
            const std::string_view line{part};
            return std::ranges::contains(kFound, line.substr(0, line.find(" = "))) ||
                   std::ranges::any_of(in_main(std::string{line}),
                                       [&](const std::string& as) { return known.contains(as); });
        });
}

bool Venv::made(const fs::path& inside, Bytes& bytes) const {
    if (inside == "pyvenv.cfg") {
        return config_made();
    }
    if (records_.contains(inside)) {
        return true;
    }
    const auto listed = [this](const fs::path& p) {
        const auto it = recorded_.find(p.generic_string());
        return it != recorded_.end() ? &it->second : nullptr;
    };
    if (const auto source = compiled_from(inside)) {
        const auto* of = listed(*source);
        return of != nullptr ? !of->sha256.empty()
               : look(at_.tree / at_.rel / *source)
                   ? as_in_main(*source)
                   : look(at_.main / at_.rel / *source).has_value();
    }
    const auto file = at_.tree / at_.rel / inside;
    const auto st = look(file);
    if (const auto* of = listed(inside)) {
        return st && S_ISREG(st->st_mode) && !of->sha256.empty() &&
               static_cast<std::uintmax_t>(st->st_size) == of->size &&
               bytes.hashed(file, of->sha256);
    }
    // `bin/python3.15`: where the interpreter is depends on its version.
    if (st && S_ISLNK(st->st_mode) && inside.parent_path() == "bin" &&
        inside.filename().native().starts_with("python")) {
        std::error_code ec;
        return fs::read_symlink(file, ec).filename().native().starts_with("python");
    }
    // An empty lock holds nothing.
    return (inside == ".lock" && st && S_ISREG(st->st_mode) && st->st_size == 0) ||
           as_in_main(inside);
}

} // namespace lol::app::worktrees
