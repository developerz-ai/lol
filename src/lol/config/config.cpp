#include "lol/config/config.hpp"

#include "lol/config/fd.hpp"
#include "lol/config/host_order.hpp"
#include "lol/config/private_dir.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <toml++/toml.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <memory>
#include <sstream>
#include <system_error>
#include <utility>

namespace lol::config {

namespace {

namespace fs = std::filesystem;

constexpr std::size_t kMaxConfigBytes = std::size_t{1024} * 1024;

std::string errno_text(int err) {
    return std::generic_category().message(err);
}

Error invalid(std::string_view source,
              const toml::source_region& at,
              std::string_view what,
              std::string fix = "correct that line, or move the file away and run: lol init") {
    return Error{.code = Code::invalid,
                 .message =
                     std::format("{}:{}:{}: {}", source, at.begin.line, at.begin.column, what),
                 .fix = std::move(fix)};
}

bool is_alnum(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

bool valid_name(std::string_view name) {
    return !name.empty() &&
           std::ranges::all_of(name, [](char c) { return is_alnum(c) || c == '_' || c == '-'; });
}

bool valid_env_name(std::string_view name) {
    return !name.empty() && (name.front() < '0' || name.front() > '9') &&
           std::ranges::all_of(name, [](char c) { return is_alnum(c) || c == '_'; });
}

// A key spec: a literal, `$ENV_VAR` or `!command`.
std::optional<std::string> key_spec_problem(std::string_view key) {
    if (key.empty()) {
        return "key is empty (a keyless provider has no key line)";
    }
    if (key.front() == '$' && !valid_env_name(key.substr(1))) {
        return "key \"$…\" must name an environment variable ([A-Za-z_][A-Za-z0-9_]*)";
    }
    if (key.front() == '!' && key.find_first_not_of(" \t", 1) == std::string_view::npos) {
        return "key \"!…\" must be followed by a command";
    }
    return std::nullopt;
}

using StringField = std::expected<std::string, Error>;

StringField string_field(std::string_view source,
                         const toml::table& table,
                         const toml::source_region& table_at,
                         std::string_view table_name,
                         std::string_view field) {
    const toml::node* node = table.get(field);
    if (node == nullptr) {
        return std::unexpected(
            invalid(source, table_at, std::format("[{}] needs {} = \"…\"", table_name, field)));
    }
    const auto* value = node->as_string();
    if (value == nullptr) {
        return std::unexpected(
            invalid(source, node->source(), std::format("{} must be a string", field)));
    }
    return value->get();
}

std::expected<Provider, Error> parse_provider(std::string_view source,
                                              const toml::table& table,
                                              std::string name,
                                              std::string profile) {
    for (auto&& [key, node] : table) {
        if (key.str() != "url" && key.str() != "key" && key.str() != "sort") {
            return std::unexpected(
                invalid(source,
                        key.source(),
                        std::format("unknown key \"{}\" in [{}] — only {} are read",
                                    key.str(),
                                    name,
                                    at_openrouter(table["url"].value_or(std::string_view{}))
                                        ? "url, key and sort"
                                        : "url and key"),
                        "delete the line; lol detects everything else"));
        }
    }
    auto url = string_field(source, table, table.source(), name, "url");
    if (!url) {
        return std::unexpected(std::move(url.error()));
    }
    if (!url->starts_with("https://") && !url->starts_with("http://")) {
        return std::unexpected(invalid(source,
                                       table.get("url")->source(),
                                       // Never echo the url: it may carry user:password.
                                       "url must start with https:// or http://"));
    }
    // No `key` line: a keyless gateway (a free one, a local server), sent no auth header.
    StringField key{std::string{}};
    if (table.contains("key")) {
        key = string_field(source, table, table.source(), name, "key");
        if (!key) {
            return std::unexpected(std::move(key.error()));
        }
        if (auto problem = key_spec_problem(*key)) {
            // The message never echoes the key: it may be a literal secret.
            return std::unexpected(invalid(source, table.get("key")->source(), *problem));
        }
    }
    StringField sort{std::string{}};
    if (const auto* node = table.get("sort")) {
        sort = string_field(source, table, table.source(), name, "sort");
        if (!sort) {
            return std::unexpected(std::move(sort.error()));
        }
        if (!at_openrouter(*url)) {
            return std::unexpected(invalid(
                source,
                node->source(),
                std::format(
                    "sort in [{}] does nothing: only openrouter.ai has hosts to choose from", name),
                "delete the line"));
        }
        if (!is_sort(*sort)) {
            return std::unexpected(
                invalid(source,
                        node->source(),
                        std::format("unknown sort \"{}\" in [{}]", *sort, name),
                        R"(write "price" (the cheapest host, as without the line), "throughput" )"
                        R"((the fastest), "latency" (the first word soonest) or "balanced")"));
        }
    }
    return Provider{.name = std::move(name),
                    .profile = std::move(profile),
                    .url = std::move(*url),
                    .key = std::move(*key),
                    .sort = std::move(*sort)};
}

std::expected<Search, Error> parse_search(std::string_view source, const toml::table& table) {
    Search search;
    for (auto&& [key, node] : table) {
        const auto* value = node.as_string();
        if (key.str() != "url" && key.str() != "brave") {
            return std::unexpected(
                invalid(source,
                        key.source(),
                        std::format("unknown key \"{}\" in [search] — only url or brave is read",
                                    key.str())));
        }
        if (value == nullptr) {
            return std::unexpected(
                invalid(source, node.source(), std::format("{} must be a string", key.str())));
        }
        (key.str() == "url" ? search.url : search.brave) = value->get();
    }
    if (search.url.empty() == search.brave.empty()) {
        return std::unexpected(invalid(source,
                                       table.source(),
                                       "[search] needs exactly one of url = \"…\" (SearXNG) or "
                                       "brave = \"$BRAVE_KEY\""));
    }
    if (!search.brave.empty()) {
        if (auto problem = key_spec_problem(search.brave)) {
            return std::unexpected(invalid(source, table.get("brave")->source(), *problem));
        }
    }
    return search;
}

// A full ref as the config can hold one: nothing is listed yet, so nothing fuzzy resolves.
bool full_ref(std::string_view ref) {
    const auto slash = ref.find('/');
    return slash != std::string_view::npos && slash > 0 && slash + 1 < ref.size() &&
           ref.find_first_of(" \t,") == std::string_view::npos;
}

std::expected<std::vector<Fallback>, Error> parse_fallbacks(std::string_view source,
                                                            const toml::table& table) {
    std::vector<Fallback> out;
    const auto bad_ref = [&](const toml::source_region& at, std::string_view ref) {
        return std::unexpected(
            invalid(source,
                    at,
                    std::format("\"{}\" in [fallback] is not a full ref <provider>/<model>", ref),
                    "write the ref as `lol models` lists it"));
    };
    for (auto&& [key, node] : table) {
        if (!full_ref(key.str())) {
            return bad_ref(key.source(), key.str());
        }
        const auto* list = node.as_array();
        if (list == nullptr || list->empty()) {
            return std::unexpected(invalid(
                source,
                node.source(),
                std::format(R"([fallback] "{}" needs a list of refs: ["<provider>/<model>"])",
                            key.str())));
        }
        Fallback row{.ref = std::string{key.str()}, .then = {}};
        for (const auto& item : *list) {
            const auto* ref = item.as_string();
            if (ref == nullptr || !full_ref(ref->get())) {
                return bad_ref(item.source(), ref != nullptr ? ref->get() : "a non-string");
            }
            row.then.push_back(ref->get());
        }
        out.push_back(std::move(row));
    }
    std::ranges::sort(out, {}, [&](const Fallback& f) {
        const auto* node = table.get(f.ref);
        return std::pair{node->source().begin.line, node->source().begin.column};
    });
    return out;
}

bool has_table_values_only(const toml::table& table) {
    return std::ranges::all_of(table, [](const auto& entry) { return entry.second.is_table(); });
}

std::string lowercase(std::string_view s) {
    std::string out{s};
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return out;
}

// Returns the provider that duplicates `name` case-insensitively, if any: refs are matched
// case-insensitively, so `Mar` and `mar` would be ambiguous.
const Provider* same_name(const std::vector<Provider>& providers, std::string_view name) {
    const auto wanted = lowercase(name);
    const auto it = std::ranges::find_if(
        providers, [&](const Provider& provider) { return lowercase(provider.name) == wanted; });
    return it == providers.end() ? nullptr : &*it;
}

std::expected<void, Error> add_provider(std::string_view source,
                                        const toml::key& key,
                                        Config& config,
                                        std::expected<Provider, Error> provider) {
    if (!provider) {
        return std::unexpected(std::move(provider.error()));
    }
    if (const auto* other = same_name(config.providers, provider->name)) {
        return std::unexpected(
            invalid(source,
                    key.source(),
                    std::format(R"(provider "{}" clashes with "{}" (names ignore case))",
                                provider->name,
                                other->name)));
    }
    config.providers.push_back(std::move(*provider));
    return {};
}

// A provider table found in the file, before its fields are read.
struct ProviderTable {
    const toml::key* key;
    const toml::table* table;
    std::string name;
    std::string profile;
};

std::pair<std::uint32_t, std::uint32_t> position(const toml::node& node) {
    return {node.source().begin.line, node.source().begin.column};
}

std::expected<Config, Error> parse_root(std::string_view source, const toml::table& root) {
    Config config;
    std::vector<ProviderTable> tables;
    // toml::table iterates in key order; errors are reported in file order.
    std::vector<std::pair<const toml::key*, const toml::node*>> entries;
    for (auto&& [key, node] : root) {
        entries.emplace_back(&key, &node);
    }
    std::ranges::sort(entries, {}, [](const auto& entry) { return position(*entry.second); });

    for (const auto& [key_ptr, node_ptr] : entries) {
        const toml::key& key = *key_ptr;
        const std::string name{key.str()};
        const auto* table = node_ptr->as_table();
        if (table == nullptr) {
            return std::unexpected(invalid(
                source,
                key.source(),
                std::format("\"{}\" is not a provider table — the file holds only [name] tables "
                            "with url and key",
                            name)));
        }
        if (!valid_name(name)) {
            return std::unexpected(
                invalid(source,
                        key.source(),
                        std::format("name \"{}\" may only use letters, digits, - and _", name)));
        }
        if (name == "search") {
            auto search = parse_search(source, *table);
            if (!search) {
                return std::unexpected(std::move(search.error()));
            }
            config.search = std::move(*search);
            continue;
        }
        // `[fallback]` holds failover rules, unless it is what it could be before them: a
        // provider named fallback (it has a url) or a profile (only sub-tables).
        const bool legacy_table =
            table->contains("url") || (!table->empty() && has_table_values_only(*table));
        if (name == "fallback" && !legacy_table) {
            auto fallbacks = parse_fallbacks(source, *table);
            if (!fallbacks) {
                return std::unexpected(std::move(fallbacks.error()));
            }
            config.fallbacks = std::move(*fallbacks);
            continue;
        }
        if (table->empty() || !has_table_values_only(*table)) {
            tables.push_back(
                ProviderTable{.key = &key, .table = table, .name = name, .profile = ""});
            continue;
        }
        // Only sub-tables: a profile, `[profile.provider]`.
        if (lowercase(name) == kEnvProfile) {
            return std::unexpected(
                invalid(source,
                        key.source(),
                        "profile \"env\" is reserved for providers lol finds in the environment"));
        }
        for (auto&& [sub_key, sub_node] : *table) {
            const std::string sub_name{sub_key.str()};
            if (!valid_name(sub_name)) {
                return std::unexpected(invalid(
                    source,
                    sub_key.source(),
                    std::format("name \"{}\" may only use letters, digits, - and _", sub_name)));
            }
            const auto& sub_table = *sub_node.as_table();
            for (auto&& [deep_key, deep_node] : sub_table) {
                if (deep_node.is_table()) {
                    return std::unexpected(
                        invalid(source,
                                deep_key.source(),
                                std::format("[{}.{}.{}] nests too deep — use [profile.provider]",
                                            name,
                                            sub_name,
                                            deep_key.str())));
                }
            }
            tables.push_back(ProviderTable{.key = &sub_key,
                                           .table = &sub_table,
                                           .name = std::format("{}.{}", name, sub_name),
                                           .profile = name});
        }
    }

    // Providers keep file order across profiles: the order lol tries them when several serve the
    // same model.
    std::ranges::sort(tables, {}, [](const ProviderTable& t) { return position(*t.table); });
    for (auto& found : tables) {
        if (auto added = add_provider(
                source,
                *found.key,
                config,
                parse_provider(
                    source, *found.table, std::move(found.name), std::move(found.profile)));
            !added) {
            return std::unexpected(std::move(added.error()));
        }
    }
    return config;
}

// Owns a temp file beside the target: unlinked on scope exit unless committed by rename.
class TempFile {
public:
    static std::expected<TempFile, Error> create(const fs::path& dir) {
        std::string pattern = (dir / ".config.toml.XXXXXX").string();
        const int fd = ::mkstemp(pattern.data()); // mode 0600
        if (fd < 0) {
            const int err = errno;
            return std::unexpected(Error{
                .code = Code::io,
                .message =
                    std::format("cannot create a file in {}: {}", dir.string(), errno_text(err)),
                .fix = {}});
        }
        return TempFile{fs::path{pattern}, fd};
    }

    TempFile(TempFile&& other) noexcept
        : path_{std::move(other.path_)}
        , fd_{std::exchange(other.fd_, -1)}
        , committed_{std::exchange(other.committed_, true)} {}

    TempFile(const TempFile&) = delete;
    TempFile& operator=(const TempFile&) = delete;
    TempFile& operator=(TempFile&&) = delete;

    ~TempFile() {
        close_fd();
        if (!committed_) {
            std::error_code ignored; // best effort: the file is ours and empty of meaning now
            fs::remove(path_, ignored);
        }
    }

    std::expected<void, Error> write_all(std::string_view data) {
        while (!data.empty()) {
            const auto n = ::write(fd_, data.data(), data.size());
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return io_error("write");
            }
            data.remove_prefix(static_cast<std::size_t>(n));
        }
        if (::fsync(fd_) != 0) {
            return io_error("fsync");
        }
        if (close_fd() != 0) {
            return io_error("close");
        }
        return {};
    }

    std::expected<void, Error> commit(const fs::path& target) {
        if (::rename(path_.c_str(), target.c_str()) != 0) {
            return io_error("rename");
        }
        committed_ = true;
        return {};
    }

private:
    TempFile(fs::path path, int fd) : path_{std::move(path)}, fd_{fd} {}

    int close_fd() {
        if (fd_ < 0) {
            return 0;
        }
        return ::close(std::exchange(fd_, -1));
    }

    [[nodiscard]] std::unexpected<Error> io_error(std::string_view op) const {
        const int err = errno;
        return std::unexpected(
            Error{.code = Code::io,
                  .message = std::format("{} {}: {}", op, path_.string(), errno_text(err)),
                  .fix = {}});
    }

    fs::path path_;
    int fd_ = -1;
    bool committed_ = false;
};

// A TOML basic string, escaped by toml++.
std::string quoted(const std::string& value) {
    std::ostringstream out;
    out << toml::value<std::string>{value};
    return std::move(out).str();
}

// Provider tables in vector order (their priority), then [fallback], then [search].
std::string serialize(const Config& config) {
    std::string out = "# lol providers: url + key per [name]; key = literal, \"$ENV_VAR\" or "
                      "\"!command\" (none: keyless)\n";
    for (const auto& provider : config.providers) {
        out += std::format("\n[{}]\nurl = {}\n", provider.name, quoted(provider.url));
        if (!provider.key.empty()) { // keyless: no key line
            out += std::format("key = {}\n", quoted(provider.key));
        }
        if (!provider.sort.empty()) {
            out += std::format("sort = {}\n", quoted(provider.sort));
        }
    }
    if (!config.fallbacks.empty()) {
        out += "\n[fallback]\n";
        for (const auto& row : config.fallbacks) {
            std::string list;
            for (const auto& ref : row.then) {
                list += (list.empty() ? "" : ", ") + quoted(ref);
            }
            out += std::format("{} = [{}]\n", quoted(row.ref), list);
        }
    }
    if (config.search) {
        out += "\n[search]\n";
        if (!config.search->url.empty()) {
            out += std::format("url = {}\n", quoted(config.search->url));
        }
        if (!config.search->brave.empty()) {
            out += std::format("brave = {}\n", quoted(config.search->brave));
        }
    }
    return out;
}

// The bytes of a config file, at most kMaxConfigBytes.
std::expected<std::string, Error> load_text(const fs::path& file) {
    const auto cannot_read = [&](std::string why) {
        return std::unexpected(
            Error{.code = Code::io,
                  .message = std::format("cannot read {}: {}", file.string(), why),
                  .fix = std::format("ls -l {}: it must be a file that you own and can read",
                                     file.string())});
    };
    std::error_code ec;
    const auto status = fs::status(file, ec);
    if (ec) {
        return cannot_read(ec.message());
    }
    if (status.type() != fs::file_type::regular) {
        return cannot_read("not a regular file");
    }
    const Fd fd{::open(file.c_str(), O_RDONLY | O_CLOEXEC)};
    if (!fd) {
        return cannot_read(errno_text(errno));
    }
    std::string text;
    std::array<char, 8192> buffer{};
    while (true) {
        const auto n = ::read(fd.get(), buffer.data(), buffer.size());
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return cannot_read(errno_text(errno));
        }
        if (n == 0) {
            break;
        }
        if (text.size() + static_cast<std::size_t>(n) > kMaxConfigBytes) {
            return cannot_read("larger than 1 MiB");
        }
        text.append(buffer.data(), static_cast<std::size_t>(n));
    }
    return text;
}

} // namespace

std::expected<Config, Error> parse(std::string_view text, std::string_view source) {
    // toml++ reports errors by exception; config parsing is a startup boundary, so the exception is
    // caught right here and never crosses into lol.
    try {
        const toml::table root = toml::parse(text, source);
        return parse_root(source, root);
    } catch (const toml::parse_error& err) {
        return std::unexpected(invalid(source, err.source(), err.description()));
    }
}

std::expected<Config, Error> load(const fs::path& file) {
    std::error_code ec;
    if (fs::status(file, ec).type() == fs::file_type::not_found) {
        return Config{}; // no file at all is a valid setup
    }
    auto text = load_text(file);
    if (!text) {
        return std::unexpected(std::move(text.error()));
    }
    return parse(*text, file.string());
}

std::expected<void, Error> save(const fs::path& file, const Config& config) {
    // A config.toml that links into a dotfiles repo stays a link: the file it names is written,
    // in the directory realpath(3) gives for it: the kernel's own answer, `..` and dangling links
    // included. A directory that does not resolve refuses the save; nothing is guessed.
    std::error_code ec; // a missing file is no link: written as is
    fs::path target = file;
    const auto refuse = [&file](const fs::path& to, const std::string& why) {
        return std::unexpected(Error{
            .code = Code::io,
            .message = std::format(
                "not saved: cannot follow the link {} to {}: {}", file.string(), to.string(), why),
            .fix = {}});
    };
    for (int hops = 0; fs::is_symlink(target, ec); ++hops) {
        auto to = fs::read_symlink(target, ec);
        if (ec || hops == 40) { // 40: the kernel's own limit, a loop
            return refuse(target, ec ? ec.message() : std::string("too many links"));
        }
        if (!to.is_absolute()) {
            to = target.parent_path() / to;
        }
        const auto parent = to.has_parent_path() ? to.parent_path() : fs::path{"."};
        const std::unique_ptr<char, decltype(&std::free)> real(::realpath(parent.c_str(), nullptr),
                                                               &std::free);
        if (real == nullptr) {
            return refuse(to, errno_text(errno));
        }
        target = fs::path(real.get()) / to.filename();
    }
    const auto dir = target.has_parent_path() ? target.parent_path() : fs::path{"."};
    if (const auto made = create_private_dir(dir)) {
        return std::unexpected(
            Error{.code = Code::io,
                  .message = std::format("cannot create {}: {}", dir.string(), made.message()),
                  .fix = {}});
    }
    // What is written must load back as exactly this config (a provider named like a profile, or
    // a bad name, would not): check before replacing the file.
    const auto text = serialize(config);
    if (text.size() > kMaxConfigBytes) {
        return std::unexpected(Error{.code = Code::invalid,
                                     .message = "not saved: the config would be larger than 1 MiB, "
                                                "which load refuses",
                                     .fix = {}});
    }
    auto reloaded = parse(text, target.string());
    if (!reloaded) {
        return std::unexpected(Error{
            .code = Code::invalid, .message = "not saved: " + reloaded.error().message, .fix = {}});
    }
    if (reloaded->providers != config.providers || reloaded->search != config.search ||
        reloaded->fallbacks != config.fallbacks) {
        return std::unexpected(Error{.code = Code::invalid,
                                     .message = "not saved: the providers would not load back as "
                                                "written (a provider and a profile share a name?)",
                                     .fix = {}});
    }
    auto temp = TempFile::create(dir);
    if (!temp) {
        return std::unexpected(std::move(temp.error()));
    }
    if (auto written = temp->write_all(text); !written) {
        return written;
    }
    // The file is rewritten from what lol read: comments and layout go. The old one stays beside
    // it as <name>.bak (0600: it may hold a key) until the next save.
    if (fs::is_regular_file(target, ec)) {
        auto backup = TempFile::create(dir);
        if (!backup) {
            return std::unexpected(std::move(backup.error()));
        }
        auto old = load_text(target);
        if (!old) {
            return std::unexpected(std::move(old.error()));
        }
        if (auto copied = backup->write_all(*old); !copied) {
            return copied;
        }
        if (auto kept = backup->commit(fs::path{target.string() + ".bak"}); !kept) {
            return kept;
        }
    }
    return temp->commit(target);
}

std::expected<fs::path, Error> lol_home(const EnvLookup& env) {
    const auto home = env("HOME");
    if (!home) {
        return std::unexpected(Error{.code = Code::missing_key,
                                     .message = "HOME is not set, so ~/.lol has no place",
                                     .fix = "export HOME=/path/to/your/home"});
    }
    return fs::path{*home} / ".lol";
}

std::expected<fs::path, Error> default_path(const EnvLookup& env) {
    return lol_home(env).transform([](const fs::path& home) { return home / "config.toml"; });
}

} // namespace lol::config
