#include "lol/app/worktree_installs.hpp"

#include "lol/app/worktree_git.hpp"
#include "lol/net/digest.hpp"
#include "lol/os/file.hpp"
#include "lol/tools/fs.hpp"
#include "lol/update/release.hpp"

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
#include <cstddef>
#include <format>
#include <fstream>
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

std::string text_of(const json::object& in, std::string_view key) {
    const auto* v = in.if_contains(key);
    return v != nullptr && v->is_string() ? std::string{v->get_string()} : std::string{};
}

const json::object* object_in(const json::object& in, std::string_view key) {
    const auto* v = in.if_contains(key);
    return v != nullptr ? v->if_object() : nullptr;
}

// The names in a key of bun.lock: `@w/a/@x/b` is `@x/b` below `@w/a`.
std::vector<std::string> names_in(std::string_view key) {
    std::vector<std::string> names;
    for (const auto part : std::views::split(key, '/')) {
        const std::string_view name{part};
        if (!names.empty() && names.back().starts_with('@') && !names.back().contains('/')) {
            names.back() += std::format("/{}", name);
        } else {
            names.emplace_back(name);
        }
    }
    return names;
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
    const auto* root = ec ? nullptr : parsed.if_object();
    const auto* packages = root != nullptr ? object_in(*root, "packages") : nullptr;
    // With a patch in it no node_modules is what the cache has.
    if (packages == nullptr || root->contains("patchedDependencies")) {
        return;
    }
    // What the package at `dir`, `<…>/node_modules/<name>`, puts beside it into `.bin/`.
    const auto add_commands =
        [this](const fs::path& dir, const std::string& name, const json::object& info) {
            const auto modules =
                name.contains('/') ? dir.parent_path().parent_path() : dir.parent_path();
            const auto add = [&](std::string_view command, const json::string& file) {
                const auto target = fs::path{std::string_view{file}}.lexically_normal();
                const auto [it, fresh] =
                    links_.try_emplace((modules / ".bin" / command).generic_string(),
                                       std::format("../{}/{}", name, target.generic_string()));
                if (!fresh) {
                    it->second.clear(); // which one Bun takes, the lock does not say
                }
            };
            const auto* bin = info.if_contains("bin");
            if (bin != nullptr && bin->is_string()) { // the command has the package's own name
                add(std::string_view{name}.substr(name.find('/') + 1), bin->get_string());
            } else if (bin != nullptr && bin->is_object()) {
                for (const auto& [command, file] : bin->get_object()) {
                    if (file.is_string()) {
                        add(command, file.get_string());
                    }
                }
            }
        };
    // `"@w/b": ["@w/b@workspace:packages/b"]`: a link, and `@w/b/<…>` is below that directory.
    constexpr std::string_view kWorkspace = "@workspace:";
    const auto* infos = object_in(*root, "workspaces");
    std::map<std::string, std::string, std::less<>> workspaces;
    for (const auto& [name, entry] : *packages) {
        const auto* of = entry.if_array();
        if (of == nullptr || of->size() != 1 || !(*of)[0].is_string()) {
            continue;
        }
        const std::string_view what{(*of)[0].get_string()};
        if (const auto at = what.find(kWorkspace); at != std::string_view::npos) {
            const std::string dir{what.substr(at + kWorkspace.size())};
            const auto link = fs::path{"node_modules"} / std::string_view{name};
            workspaces.emplace(name, dir);
            links_[link.generic_string()] =
                fs::path{dir}.lexically_relative(link.parent_path()).generic_string();
            if (const auto* info = infos != nullptr ? object_in(*infos, dir) : nullptr) {
                add_commands(link, std::string{name}, *info);
            }
        }
    }
    // `"<where>": ["<name>@<version>", "", {…}, "<integrity>"]` for one of npm's registry.
    for (const auto& [where, entry] : *packages) {
        const auto* of = entry.if_array();
        if (of == nullptr || of->size() != 4 || !(*of)[0].is_string() ||
            (*of)[1] != json::value("") || !(*of)[2].is_object() || !(*of)[3].is_string() ||
            (*of)[2].get_object().contains("bundled")) { // then it is in the other's own files
            continue;
        }
        const std::string_view what{(*of)[0].get_string()};
        const auto version = what.find('@', 1);
        const auto names = names_in(where);
        fs::path dir;
        for (const auto& name : names) {
            const auto in =
                dir.empty() && names.size() > 1 ? workspaces.find(name) : workspaces.end();
            dir = in != workspaces.end() ? fs::path{in->second} : dir / "node_modules" / name;
        }
        if (version == std::string_view::npos) {
            continue;
        }
        add_commands(dir, names.back(), (*of)[2].get_object());
        packages_.emplace(dir.generic_string(),
                          Package{.name = std::string{what.substr(0, version)},
                                  .version = std::string{what.substr(version + 1)}});
    }
    // esbuild's command Bun links straight to the program for this machine, a package of its own.
    constexpr std::string_view kProgram = update::kTarget == "linux-x86_64" ? "@esbuild/linux-x64"
                                          : update::kTarget == "linux-aarch64"
                                              ? "@esbuild/linux-arm64"
                                              : "@esbuild/darwin-arm64";
    for (auto& [link, to] : links_) {
        const auto modules = fs::path{link}.parent_path().parent_path();
        if (to == "../esbuild/bin/esbuild" &&
            packages_.contains((modules / kProgram).generic_string())) {
            to = std::format("../{}/bin/esbuild", kProgram);
        }
    }
}

std::optional<struct stat> BunInstall::Unpacked::file(const fs::path& inside) const {
    const auto st = look(dir / inside);
    return st && S_ISREG(st->st_mode) && no_newer(began, st->st_mtim) &&
                   no_newer(st->st_mtim, ended)
               ? st
               : std::nullopt;
}

// `<cache>/left-pad/1.3.0@@@1` is the index's link to `<cache>/left-pad@1.3.0@@@1/`.
const std::optional<BunInstall::Unpacked>& BunInstall::unpacked(Package& package) const {
    if (package.from) {
        return *package.from;
    }
    auto& from = package.from.emplace();
    constexpr std::string_view kOfNpm = "@@@1";
    const auto find = [&](const std::string& link) -> std::optional<Unpacked> {
        auto dir = cache_ / std::format("{}@{}", package.name, link);
        const auto began = os::born(dir);
        const auto ended = os::born(cache_ / package.name / link);
        return began && ended ? std::optional{Unpacked{
                                    .dir = std::move(dir), .began = *began, .ended = *ended}}
                              : std::nullopt;
    };
    const auto tag = package.version.find_first_of("-+");
    if (tag == std::string::npos) {
        return from = find(package.version + std::string{kOfNpm});
    }
    // `1.0.0-beta.2` is `1.0.0-<hash>` there: its own package.json says which one it is.
    std::error_code ec;
    for (fs::directory_iterator link(cache_ / package.name, ec), end; !ec && link != end;
         link.increment(ec)) {
        const auto name = link->path().filename().string();
        if (!name.starts_with(package.version.substr(0, tag + 1)) || !name.ends_with(kOfNpm)) {
            continue;
        }
        auto found = find(name);
        const auto text = found && found->file("package.json")
                              ? read_file(found->dir / "package.json")
                              : std::unexpected(Error{});
        boost::system::error_code json_ec;
        const auto own = text ? json::parse(*text, json_ec) : json::value{};
        if (!json_ec && own.is_object() &&
            text_of(own.get_object(), "version") == package.version) {
            return from = std::move(found);
        }
    }
    return from;
}

bool BunInstall::made(const fs::path& rel, Bytes& bytes) {
    const auto file = top_ / rel;
    const auto ours = look(file);
    if (ours && S_ISLNK(ours->st_mode)) {
        const auto link = links_.find(rel.generic_string());
        std::error_code ec;
        return link != links_.end() && !link->second.empty() &&
               fs::read_symlink(file, ec).native() == link->second;
    }
    if (!ours || !S_ISREG(ours->st_mode)) {
        return false;
    }
    // The package it is in: the nearest directory the lock puts one into.
    for (auto dir = rel.parent_path(); !dir.empty(); dir = dir.parent_path()) {
        const auto package = packages_.find(dir.generic_string());
        if (package == packages_.end()) {
            continue;
        }
        const auto inside = rel.lexically_relative(dir);
        const auto& from = unpacked(package->second);
        const auto cached = from ? from->file(inside) : std::nullopt;
        return cached &&
               ((cached->st_dev == ours->st_dev && cached->st_ino == ours->st_ino) ||
                (cached->st_size == ours->st_size && bytes.same(file, from->dir / inside)));
    }
    return false;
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

void pin(Pins& pins, std::string_view name, std::string_view version) {
    const auto [it, fresh] = pins.try_emplace(normal_name(name), version);
    if (!fresh && it->second != version) {
        it->second.clear();
    }
}

std::vector<std::string_view> lines_of(std::string_view text) {
    std::vector<std::string_view> out;
    for (const auto line : std::views::split(text, '\n')) {
        out.emplace_back(line);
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
    std::string path{line.substr(0, hash)};
    if (path.size() > 1 && path.front() == '"' && path.back() == '"') {
        path = path.substr(1, path.size() - 2);
        for (auto at = path.find("\"\""); at != std::string::npos; at = path.find("\"\"", at + 1)) {
            path.erase(at, 1);
        }
    }
    return RecordLine{.path = std::move(path),
                      .hash = line.substr(hash + 1, size - hash - 1),
                      .size = line.substr(size + 1)};
}

// The same line as pip and uv write it, for a file that has `size` bytes.
std::string written_line(const RecordLine& line, std::string_view size) {
    if (!line.path.contains(',') && !line.path.contains('"')) {
        return std::format("{},{},{}", line.path, line.hash, size);
    }
    std::string quoted;
    for (const char c : line.path) {
        quoted += c == '"' ? "\"\"" : std::string(1, c);
    }
    return std::format("\"{}\",{},{}", quoted, line.hash, size);
}

} // namespace

Pins pins_of_uv_lock(std::string_view text) {
    // uv writes one key a line, a package's own at its start.
    const auto value = [](std::string_view line, std::string_view key) -> std::string_view {
        return line.starts_with(key) && line.size() > key.size() && line.ends_with('"')
                   ? line.substr(key.size(), line.size() - key.size() - 1)
                   : std::string_view{};
    };
    Pins pins;
    std::string_view name;
    for (const auto line : lines_of(text)) {
        if (line.starts_with('[')) {
            name = {};
        } else if (const auto its = value(line, "name = \""); !its.empty()) {
            name = its;
        } else if (const auto version = value(line, "version = \"");
                   !version.empty() && !name.empty()) {
            pin(pins, name, version);
        }
    }
    return pins;
}

Pins pins_of_requirements(std::string_view text) {
    constexpr std::string_view kName =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-";
    Pins pins;
    for (auto line : lines_of(text)) {
        line = trim(line.substr(0, line.find(" #")));
        const auto equals = line.find("==");
        const auto name = line.substr(0, equals);
        const auto version =
            equals == std::string_view::npos ? std::string_view{} : line.substr(equals + 2);
        // A marker, an extra, a range, a wildcard, a line that goes on: what it brings is not
        // known.
        if (!name.empty() && !version.empty() &&
            name.find_first_not_of(kName) == std::string_view::npos &&
            version.find_first_not_of(kName) == std::string_view::npos) {
            pin(pins, name, version);
        }
    }
    return pins;
}

std::optional<CompiledFrom> compiled_header(const fs::path& p) {
    // The version's own number and `\r\n`, 0 for "by time and size", then these two.
    std::array<unsigned char, 16> bytes{};
    std::ifstream in(p, std::ios::binary);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): istream reads into char
    if (!in.read(reinterpret_cast<char*>(bytes.data()), bytes.size())) {
        return std::nullopt;
    }
    const auto number = [&bytes](std::size_t at) {
        std::uint32_t n = 0;
        for (const std::size_t i : {3U, 2U, 1U, 0U}) {
            n = (n << 8U) | bytes.at(at + i);
        }
        return n;
    };
    return bytes[2] == '\r' && bytes[3] == '\n' && number(4) == 0
               ? std::optional{CompiledFrom{.written = number(8), .size = number(12)}}
               : std::nullopt;
}

Venv::Venv(Place at, const Pins& pins) : at_(std::move(at)) {
    const auto top = at_.tree / at_.rel;
    fs::path home; // where the Python is that it was made with
    const auto config = read_file(top / "pyvenv.cfg").value_or("");
    for (const auto line : lines_of(config)) {
        constexpr std::string_view kHome = "home = ";
        if (line.starts_with(kHome)) {
            home = line.substr(kHome.size());
        }
    }
    // `lib64` is a link to `lib`, or has packages of its own.
    for (const auto* lib : {"lib", "lib64"}) {
        std::error_code ec;
        if (!fs::is_directory(fs::symlink_status(top / lib, ec))) {
            continue;
        }
        for (fs::directory_iterator python(top / lib, ec), end; !ec && python != end;
             python.increment(ec)) {
            // The pip that `python -m venv` puts there.
            const auto brought =
                home.parent_path() / "lib" / python->path().filename() / "ensurepip" / "_bundled";
            std::error_code in_ec;
            for (fs::directory_iterator info(python->path() / "site-packages", in_ec);
                 !in_ec && info != end;
                 info.increment(in_ec)) {
                if (info->path().extension() != ".dist-info") {
                    continue;
                }
                const auto what = info->path().stem().string(); // `flask_login-0.6.0`
                const auto version = what.find('-');
                const auto pinned = pins.find(normal_name(what.substr(0, version)));
                const bool known =
                    version != std::string::npos &&
                    ((pinned != pins.end() && pinned->second == what.substr(version + 1)) ||
                     (home.is_absolute() && look(brought / (what + "-py3-none-any.whl"))));
                // Of a folder, a file or a repository, as it was that day: the second is uv's note.
                const bool local =
                    look(info->path() / "direct_url.json") || look(info->path() / "uv_cache.json");
                add(info->path().lexically_relative(top), known && !local);
            }
        }
    }
}

// The files in a RECORD prove nothing unless all of it is what an installer writes of the files
// that lie there: a line that is not, in whatever place, is somebody's.
void Venv::add(const fs::path& info, bool again) {
    const auto text = read_file(at_.tree / at_.rel / info / "RECORD");
    if (!text) {
        return;
    }
    constexpr std::string_view kSha256 = "sha256=";
    const std::string_view end = text->contains("\r\n") ? "\r\n" : "\n";
    std::string whole;
    std::string last; // the path before: they are sorted
    std::vector<std::pair<std::string, Recorded>> files;
    for (const auto part : std::views::split(std::string_view{*text}, end)) {
        const auto line = record_line(std::string_view{part});
        if (!line) {
            continue; // the end, or it is missing in `whole`
        }
        const auto inside = (info.parent_path() / line->path).lexically_normal();
        const auto st = look(at_.tree / at_.rel / inside);
        const bool itself = inside == info / "RECORD";
        // Without a hash: itself, and what was compiled as it was installed.
        const bool bare = line->hash.empty() && (itself || compiled_from(inside));
        again = again && (st ? S_ISREG(st->st_mode) : in_trash()) &&
                (bare || line->hash.starts_with(kSha256)) && line->path > last &&
                !inside.native().starts_with("..");
        whole += written_line(*line,
                              bare  ? std::string{}
                              : !st ? std::string{line->size}
                                    : std::to_string(st->st_size));
        whole += end;
        last = line->path;
        if (!bare) {
            Recorded file;
            file.sha256 = line->hash.substr(std::min(kSha256.size(), line->hash.size()));
            file.size = st ? static_cast<std::uintmax_t>(st->st_size) : 0;
            files.emplace_back(inside.generic_string(), std::move(file));
        }
    }
    again = again && whole == *text;
    for (auto& [inside, file] : files) {
        recorded_.insert_or_assign(inside, again ? std::move(file) : Recorded{});
    }
    if (again) {
        records_.insert(info / "RECORD");
    }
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
        return !ec && fs::read_symlink(here, ec).native() == to.native();
    }
    if (!S_ISREG(ours->st_mode) || ours->st_size > kReadAtOnce || theirs->st_size > kReadAtOnce) {
        return false;
    }
    const auto text = read_file(here);
    const auto same = read_file(there);
    if (!text || !same) {
        return false;
    }
    const bool config = inside == "pyvenv.cfg";
    const bool script = inside.filename().native().starts_with("activate");
    const auto its_own = (at_.was / at_.rel).string();
    const auto of_main = (at_.main / at_.rel).string();
    // The one path in a line, where the tool writes that of the environment.
    const auto moved = [&](std::string_view a, std::string_view b) {
        const auto at = b.find(of_main);
        if (at == std::string_view::npos ||
            !(config ? b.starts_with("command = ")
                     : script && (b.contains("VIRTUAL_ENV") || b.contains("virtual_env")))) {
            return false;
        }
        const auto after = b.substr(at + of_main.size());
        return (after.empty() || std::string_view{"'\")"}.contains(after.front())) &&
               a == std::format("{}{}{}", b.substr(0, at), its_own, after);
    };
    // Of the tools themselves: only digits, so it holds nothing else.
    const auto version = [&](std::string_view a, std::string_view b) {
        const auto key = a.substr(0, a.find(" = "));
        constexpr std::array<std::string_view, 4> kVersions{
            "uv", "version", "version_info", "python-version"};
        const auto number = a.substr(std::min(a.size(), key.size() + 3));
        return config && std::ranges::contains(kVersions, key) &&
               key == b.substr(0, b.find(" = ")) && !number.empty() &&
               number.find_first_not_of("0123456789.") == std::string_view::npos;
    };
    return std::ranges::equal(
        lines_of(*text), lines_of(*same), [&](std::string_view a, std::string_view b) {
            return a == b || moved(a, b) || version(a, b);
        });
}

bool Venv::made(const fs::path& inside, Bytes& bytes) const {
    if (records_.contains(inside)) {
        return true;
    }
    const auto listed = [this](const fs::path& p) {
        const auto it = recorded_.find(p.generic_string());
        return it != recorded_.end() && !it->second.sha256.empty() ? &it->second : nullptr;
    };
    const auto file = at_.tree / at_.rel / inside;
    const auto st = look(file);
    if (const auto source = compiled_from(inside)) {
        const auto of = look(at_.tree / at_.rel / *source);
        const auto says = compiled_header(file);
        return listed(*source) != nullptr && says &&
               (of ? says->written == static_cast<std::uint32_t>(of->st_mtim.tv_sec) &&
                         says->size == static_cast<std::uint32_t>(of->st_size)
                   : in_trash());
    }
    if (const auto* of = listed(inside)) {
        return st && S_ISREG(st->st_mode) && static_cast<std::uintmax_t>(st->st_size) == of->size &&
               bytes.hashed(file, of->sha256);
    }
    if (inside == ".lock") { // uv's, empty: it holds nothing
        return st && S_ISREG(st->st_mode) && st->st_size == 0;
    }
    // What no RECORD lists, by the names that uv and `python -m venv` give it.
    constexpr std::array<std::string_view, 4> kTop{
        "pyvenv.cfg", ".gitignore", "CACHEDIR.TAG", "lib64"};
    constexpr std::array<std::string_view, 5> kBin{
        "python", "activate", "Activate.ps1", "deactivate.bat", "pydoc.bat"};
    const auto name = inside.filename().string();
    return (inside.parent_path().empty()
                ? std::ranges::contains(kTop, name)
                : inside.parent_path() == "bin" &&
                      std::ranges::any_of(
                          kBin, [&](std::string_view its) { return name.starts_with(its); })) &&
           as_in_main(inside);
}

} // namespace lol::app::worktrees
