#include "lol/agent/imports.hpp"

#include "lol/agent/commands.hpp"
#include "lol/agent/files.hpp"
#include "lol/agent/frontmatter.hpp"
#include "lol/agent/glob.hpp"
#include "lol/tools/skill.hpp"

#include <boost/json.hpp>
#include <toml++/toml.hpp>

#include <algorithm>
#include <array>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <system_error>
#include <unordered_set>

namespace lol::agent::imports {

namespace fs = std::filesystem;

namespace {

// ---- the tables (docs/idea/08 § Auto-detect) ------------------------------------------------

enum class Shape {
    file,         // exactly this file
    dir_files,    // every `*<suffix>` file directly in this dir, sorted
    file_or_dir,  // a file, or a dir of `*.md` (Cline)
    aider_conf,   // `.aider.conf.yml`: the files under `read:`
    opencode_json // `opencode.json(c)`: the paths/globs under `"instructions"`
};

enum class Rules {
    plain,      // always on
    cursor_mdc, // frontmatter alwaysApply / globs / description
    copilot     // frontmatter applyTo
};

struct InstructionSource {
    std::string_view ecosystem;
    std::string_view path;
    Shape shape = Shape::file;
    std::string_view suffix;
    Rules rules = Rules::plain;
};

// Per directory, in this order; within one dir the earlier row wins a conflict.
constexpr std::array kInstructionSources = {
    InstructionSource{"agents", "AGENTS.override.md", Shape::file, {}, Rules::plain},
    InstructionSource{"agents", "AGENTS.md", Shape::file, {}, Rules::plain},
    InstructionSource{"agents", "AGENTS.MD", Shape::file, {}, Rules::plain},
    InstructionSource{"claude", "CLAUDE.md", Shape::file, {}, Rules::plain},
    InstructionSource{"claude", "CLAUDE.local.md", Shape::file, {}, Rules::plain},
    InstructionSource{"claude", ".claude/CLAUDE.md", Shape::file, {}, Rules::plain},
    InstructionSource{"gemini", "GEMINI.md", Shape::file, {}, Rules::plain},
    InstructionSource{"qwen", "QWEN.md", Shape::file, {}, Rules::plain},
    InstructionSource{"crush", "CRUSH.md", Shape::file, {}, Rules::plain},
    InstructionSource{"crush", "crush.md", Shape::file, {}, Rules::plain},
    InstructionSource{"crush", "CRUSH.local.md", Shape::file, {}, Rules::plain},
    InstructionSource{"cursor", ".cursorrules", Shape::file, {}, Rules::plain},
    InstructionSource{"cursor", ".cursor/rules", Shape::dir_files, ".mdc", Rules::cursor_mdc},
    InstructionSource{"copilot", ".github/copilot-instructions.md", Shape::file, {}, Rules::plain},
    InstructionSource{
        "copilot", ".github/instructions", Shape::dir_files, ".instructions.md", Rules::copilot},
    InstructionSource{"windsurf", ".windsurfrules", Shape::file, {}, Rules::plain},
    InstructionSource{"windsurf", ".windsurf/rules", Shape::dir_files, ".md", Rules::plain},
    InstructionSource{"cline", ".clinerules", Shape::file_or_dir, ".md", Rules::plain},
    InstructionSource{"roo", ".roo/rules", Shape::dir_files, ".md", Rules::plain},
    InstructionSource{"aider", "CONVENTIONS.md", Shape::file, {}, Rules::plain},
    InstructionSource{"aider", ".aider.conf.yml", Shape::aider_conf, {}, Rules::plain},
    InstructionSource{"kiro", ".kiro/steering", Shape::dir_files, ".md", Rules::plain},
    InstructionSource{"junie", ".junie/guidelines.md", Shape::file, {}, Rules::plain},
    InstructionSource{"opencode", "opencode.json", Shape::opencode_json, {}, Rules::plain},
    InstructionSource{"opencode", "opencode.jsonc", Shape::opencode_json, {}, Rules::plain},
};

// User level, loaded before the repo (least specific first).
constexpr std::array kUserInstructions = {
    InstructionSource{"lol", ".lol/AGENTS.md", Shape::file, {}, Rules::plain},
    InstructionSource{"claude", ".claude/CLAUDE.md", Shape::file, {}, Rules::plain},
    InstructionSource{"codex", ".codex/AGENTS.md", Shape::file, {}, Rules::plain},
    InstructionSource{"opencode", ".config/opencode/AGENTS.md", Shape::file, {}, Rules::plain},
    InstructionSource{"gemini", ".gemini/GEMINI.md", Shape::file, {}, Rules::plain},
};

struct CommandSource {
    std::string_view dir;
    CommandDef::Syntax syntax = CommandDef::Syntax::markdown;
    bool recursive = true;    // subdirs → `dir:name`
    std::string_view strip{}; // a suffix this dir's names drop: Copilot's `x.prompt.md` is `/x`
};

// Within a level: lol's own first, then `.claude`, then `.opencode`, then the rest.
constexpr std::array kProjectCommands = {
    CommandSource{".claude/commands", CommandDef::Syntax::markdown, true},
    CommandSource{".opencode/command", CommandDef::Syntax::markdown, true},
    CommandSource{".opencode/commands", CommandDef::Syntax::markdown, true},
    CommandSource{".gemini/commands", CommandDef::Syntax::gemini_toml, true},
    CommandSource{".qwen/commands", CommandDef::Syntax::gemini_toml, true},
    CommandSource{".cursor/commands", CommandDef::Syntax::markdown, false},
    CommandSource{".github/prompts", CommandDef::Syntax::markdown, false, ".prompt"},
};

constexpr std::array kUserCommands = {
    CommandSource{".lol/commands", CommandDef::Syntax::markdown, true},
    CommandSource{".claude/commands", CommandDef::Syntax::markdown, true},
    CommandSource{".config/opencode/command", CommandDef::Syntax::markdown, true},
    CommandSource{".config/opencode/commands", CommandDef::Syntax::markdown, true},
    CommandSource{".gemini/commands", CommandDef::Syntax::gemini_toml, true},
    CommandSource{".qwen/commands", CommandDef::Syntax::gemini_toml, true},
    CommandSource{".codex/prompts", CommandDef::Syntax::markdown, false},
    CommandSource{".cursor/commands", CommandDef::Syntax::markdown, false},
};

struct RoleSource {
    std::string_view dir;
    std::string_view strip{}; // a suffix this dir's names drop: Copilot's `x.agent.md` is `x`
};

constexpr std::array kRoleDirs = {
    RoleSource{".claude/agents"},
    RoleSource{".opencode/agent"},
    RoleSource{".opencode/agents"},
    RoleSource{".qwen/agents"},
    RoleSource{".gemini/agents"},
    RoleSource{".cursor/agents"},
    RoleSource{".github/agents", ".agent"},
};

constexpr std::array kUserRoleDirs = {
    RoleSource{".lol/agents"},
    RoleSource{".claude/agents"},
    RoleSource{".config/opencode/agent"},
    RoleSource{".config/opencode/agents"},
    RoleSource{".qwen/agents"},
    RoleSource{".gemini/agents"},
    RoleSource{".cursor/agents"},
    RoleSource{".copilot/agents", ".agent"},
};

constexpr std::array kSkillDirs = {
    std::string_view{".claude/skills"},
    std::string_view{".agents/skills"},
    std::string_view{".opencode/skills"},
    std::string_view{".codex/skills"},
    std::string_view{".gemini/skills"},
    std::string_view{".qwen/skills"},
    std::string_view{".kimi/skills"},
    std::string_view{".cursor/skills"},
    std::string_view{".github/skills"},
    std::string_view{".lol/skills"},
};

constexpr std::array kUserSkillDirs = {
    std::string_view{".claude/skills"},
    std::string_view{".agents/skills"},
    std::string_view{".codex/skills"},
    std::string_view{".config/opencode/skills"},
    std::string_view{".cursor/skills"},
    std::string_view{".copilot/skills"},
    std::string_view{".lol/skills"},
};

enum class McpFormat {
    mcp_servers, // `{"mcpServers": {name: {command, args, env} | {type: "http", url, headers}}}`
    opencode,   // `{"mcp": {name: {type: "local", command: [..], environment} | {type: "remote"}}}`
    codex_toml, // `[mcp_servers.name] command args env`
    gemini_settings // `.gemini/settings.json` `mcpServers` (httpUrl for http)
};

// A config file (aider, opencode, MCP) is a few KB; anything this big is not one.
constexpr std::size_t kMaxConfigFile = std::size_t{1024} * 1024;
// ~/.claude.json is Claude Code's state too (every project's history): megabytes, its
// `mcpServers` among them.
constexpr std::size_t kMaxClaudeState = std::size_t{64} * 1024 * 1024;

struct McpSource {
    std::string_view path;
    McpFormat format;
    std::size_t limit = kMaxConfigFile;
};

constexpr std::array kProjectMcp = {
    McpSource{".mcp.json", McpFormat::mcp_servers},
    McpSource{"opencode.json", McpFormat::opencode},
    McpSource{"opencode.jsonc", McpFormat::opencode},
    McpSource{".cursor/mcp.json", McpFormat::mcp_servers},
    McpSource{".gemini/settings.json", McpFormat::gemini_settings},
};

constexpr std::array kGlobalMcp = {
    McpSource{".lol/mcp.json", McpFormat::mcp_servers},
    McpSource{".claude.json", McpFormat::mcp_servers, kMaxClaudeState},
    McpSource{".codex/config.toml", McpFormat::codex_toml},
    McpSource{".cursor/mcp.json", McpFormat::mcp_servers},
    McpSource{".gemini/settings.json", McpFormat::gemini_settings},
};

// Never descended into when expanding globs.
constexpr std::array kSkipDirs = {
    std::string_view{".git"},
    std::string_view{"node_modules"},
    std::string_view{"tmp"},
    std::string_view{"build"},
    std::string_view{"target"},
    std::string_view{".venv"},
};

// ---- helpers ---------------------------------------------------------------------------------

// A dir a glob's walk never enters.
bool skipped_dir(std::string_view name) {
    return std::ranges::find(kSkipDirs, name) != kSkipDirs.end();
}

bool is_file(const fs::path& p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

bool is_dir(const fs::path& p) {
    std::error_code ec;
    return fs::is_directory(p, ec);
}

std::uintmax_t size_of(const fs::path& p) {
    std::error_code ec;
    auto n = fs::file_size(p, ec);
    return ec ? 0 : n;
}

fs::path canonical_or_self(const fs::path& p) {
    std::error_code ec;
    auto c = fs::canonical(p, ec);
    return ec ? p.lexically_normal() : c;
}

// Why a file was not loaded: it resolves (through a symlink or `..`) outside `root`, the tree it
// was found for; it is over the limit; or the OS failed. `too_large` lets a caller list a big
// instruction file instead of reporting it as a problem.
struct Unloaded {
    std::string why;
    bool too_large = false;
};

// `file`'s text, read through read_head_inside: containment is checked on the open descriptor
// and the text read from that same one, so a link to a private file (or one swapped in after the
// check) never reaches the model's context, and at most `limit` bytes are ever read.
std::expected<std::string, Unloaded>
load_inside(const fs::path& file, const fs::path& root, std::size_t limit) {
    auto head = read_head_inside(root, file, limit);
    if (!head) {
        if (head.error().kind == ContainedError::Kind::outside) {
            return std::unexpected(
                Unloaded{std::format("resolves outside {}; not loaded", root.string())});
        }
        return std::unexpected(Unloaded{std::move(head.error().message)});
    }
    if (head->size > limit) {
        return std::unexpected(Unloaded{
            std::format("too large: {} bytes, limit {}; not loaded", head->size, limit), true});
    }
    return std::move(head->text);
}

// Sorted so discovery order never depends on the filesystem's.
std::vector<fs::path> files_in(const fs::path& dir, std::string_view suffix, bool recursive) {
    std::vector<fs::path> out;
    std::error_code ec;
    if (!is_dir(dir)) {
        return out;
    }
    auto add = [&](const fs::directory_entry& e) {
        std::error_code fec;
        if (e.is_regular_file(fec) && e.path().filename().string().ends_with(suffix)) {
            out.push_back(e.path());
        }
    };
    if (recursive) {
        for (auto it = fs::recursive_directory_iterator(dir, ec);
             !ec && it != fs::recursive_directory_iterator();
             it.increment(ec)) {
            add(*it);
        }
    } else {
        for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator();
             it.increment(ec)) {
            add(*it);
        }
    }
    std::ranges::sort(out);
    return out;
}

// Files under `base` whose relative path matches `pattern` (or the one file it names).
std::vector<fs::path> expand_glob(const fs::path& base, std::string_view pattern) {
    if (pattern.find_first_of("*?[{") == std::string_view::npos) {
        auto p = base / pattern;
        return is_file(p) ? std::vector<fs::path>{p} : std::vector<fs::path>{};
    }
    std::vector<fs::path> out;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(base, ec);
         !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        std::error_code fec;
        // Another branch's checkout (lol -w, a worktree worker): its files are not this one's.
        if (it->is_directory(fec) && (skipped_dir(it->path().filename().string()) ||
                                      (it->path().filename() == "worktrees" &&
                                       it->path().parent_path().filename() == ".claude"))) {
            it.disable_recursion_pending();
            continue;
        }
        if (it->is_regular_file(fec) &&
            glob_match(pattern, it->path().lexically_relative(base).generic_string())) {
            out.push_back(it->path());
        }
    }
    std::ranges::sort(out);
    return out;
}

// Where a glob searches: the dir before its first wildcard, to as many levels as the pattern has
// after it (every level with `**`).
tools::Watched glob_root(const fs::path& base, std::string_view pattern, std::size_t wildcard) {
    const auto slash = pattern.rfind('/', wildcard);
    const auto prefix =
        slash == std::string_view::npos ? std::string_view{} : pattern.substr(0, slash);
    const auto rest = slash == std::string_view::npos ? pattern : pattern.substr(slash + 1);
    const auto levels = static_cast<int>(std::ranges::count(rest, '/')) + 1;
    return tools::Watched{.path = prefix.empty() ? base : base / prefix,
                          .depth = levels,
                          .recursive = rest.contains("**"),
                          .skip = &skipped_dir}; // what the glob's walk skips, the watch too
}

// Directories from `root` down to `leaf` inclusive; just `leaf` when it is not under `root`.
std::vector<fs::path> chain(const fs::path& root, const fs::path& leaf) {
    auto rel = leaf.lexically_relative(root);
    if (rel.empty() || *rel.begin() == "..") {
        return {leaf};
    }
    std::vector<fs::path> dirs{root};
    auto cur = root;
    for (const auto& part : rel) {
        if (part == ".") {
            continue;
        }
        cur /= part;
        dirs.push_back(cur);
    }
    return dirs;
}

std::string normalise_ws(std::string_view text) {
    std::string out;
    bool space = false;
    for (auto c : text) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            space = !out.empty();
            continue;
        }
        if (space) {
            out += ' ';
            space = false;
        }
        out += c;
    }
    return out;
}

std::string_view trim(std::string_view s) {
    auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string_view::npos) {
        return {};
    }
    return s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1);
}

// Paths in YAML `read:` (scalar or list); frontmatter's flat-YAML parser reads the file when
// it is wrapped in fences. An optional `---` document marker on the first line is dropped first,
// so it is not taken for the closing fence.
std::vector<std::string> aider_read_list(std::string_view yml) {
    auto first = yml.find_first_not_of(" \t\r\n");
    if (first != std::string_view::npos && yml.substr(first).starts_with("---")) {
        auto nl = yml.find('\n', first);
        auto marker = yml.substr(first, nl == std::string_view::npos ? nl : nl - first);
        if (trim(marker) == "---") {
            yml = nl == std::string_view::npos ? std::string_view{} : yml.substr(nl + 1);
        }
    }
    auto wrapped = std::format("---\n{}\n---\n", yml);
    return parse_frontmatter(wrapped).list("read");
}

std::expected<boost::json::value, std::string> parse_jsonc(std::string_view text) {
    boost::json::parse_options opts;
    opts.allow_comments = true;
    opts.allow_trailing_commas = true;
    boost::system::error_code ec;
    auto v = boost::json::parse(text, ec, {}, opts);
    if (ec) {
        return std::unexpected(ec.message());
    }
    return v;
}

std::string json_string(const boost::json::value* v) {
    if (v == nullptr || !v->is_string()) {
        return {};
    }
    return std::string(v->get_string());
}

} // namespace

// ---- roots -----------------------------------------------------------------------------------

Roots find_roots(const fs::path& cwd, const fs::path& home) {
    auto abs = canonical_or_self(cwd);
    std::error_code ec;
    for (auto dir = abs; !dir.empty(); dir = dir.parent_path()) {
        if (fs::exists(dir / ".git", ec)) {
            return Roots{dir, abs, home};
        }
        if (dir == dir.root_path()) {
            break;
        }
    }
    return Roots{abs, abs, home};
}

// ---- instructions ----------------------------------------------------------------------------

struct InstructionSet::Loaded {
    std::string path;
    std::string ecosystem;
    std::string body;
    fs::path dir;
    bool too_large = false;
    fs::path root{}; // the tree it was accepted under
};

std::string InstructionSet::dedup_paragraphs(std::string_view body, std::set<std::uint64_t>& seen) {
    std::string out;
    std::size_t pos = 0;
    while (pos < body.size()) {
        auto end = body.find("\n\n", pos);
        auto para =
            body.substr(pos, end == std::string_view::npos ? std::string_view::npos : end - pos);
        pos = end == std::string_view::npos ? body.size() : end + 2;
        auto norm = normalise_ws(para);
        if (norm.empty()) {
            continue;
        }
        if (!seen.insert(fnv1a(norm)).second) {
            continue;
        }
        if (!out.empty()) {
            out += "\n\n";
        }
        out += trim(para);
    }
    return out;
}

void InstructionSet::load_file(const fs::path& file,
                               std::string_view ecosystem,
                               const fs::path& root,
                               const fs::path& scope,
                               std::vector<Loaded>& out) {
    // Containment first: a rejected alias (a home file linking into a checkout) must not mark
    // its target seen, or the target is skipped when its own discovery reaches it.
    auto text = load_inside(file, root, kMaxInlineFile);
    if (!text && !text.error().too_large) {
        listed_.push_back(Listed{file.string(), std::move(text.error().why)});
        return;
    }
    if (!seen_paths_.insert(canonical_or_self(file)).second) {
        return;
    }
    if (!text) {
        out.push_back(Loaded{file.string(), std::string(ecosystem), {}, scope, true, root});
        return;
    }
    // Identical copies (a home AGENTS.md mirrored in the repo) are all kept here: which one is
    // inlined is decided against the budget, and the paragraph dedup drops the later copies.
    out.push_back(
        Loaded{file.string(), std::string(ecosystem), std::move(*text), scope, false, root});
}

void InstructionSet::load_dir(const fs::path& dir, std::vector<Loaded>& out) {
    if (!scanned_dirs_.insert(dir).second) {
        return;
    }
    for (const auto& src : kInstructionSources) {
        auto p = dir / src.path;
        switch (src.shape) {
        case Shape::file:
            if (is_file(p)) {
                load_file(p, src.ecosystem, roots_.git_root, dir, out);
            }
            break;
        case Shape::file_or_dir:
            if (is_file(p)) {
                load_file(p, src.ecosystem, roots_.git_root, dir, out);
            } else {
                for (const auto& f : files_in(p, src.suffix, false)) {
                    load_file(f, src.ecosystem, roots_.git_root, dir, out);
                }
            }
            break;
        case Shape::dir_files:
            for (const auto& f : files_in(p, src.suffix, false)) {
                if (src.rules == Rules::plain) {
                    load_file(f, src.ecosystem, roots_.git_root, dir, out);
                    continue;
                }
                auto text = load_inside(f, roots_.git_root, kMaxInlineFile);
                if (!text && !text.error().too_large) {
                    listed_.push_back(Listed{f.string(), std::move(text.error().why)});
                    continue;
                }
                if (!seen_paths_.insert(canonical_or_self(f)).second) {
                    continue;
                }
                if (!text) {
                    listed_.push_back(Listed{
                        f.string(), std::format("{} KB, too large to inline", size_of(f) / 1024)});
                    continue;
                }
                auto fm = parse_frontmatter(*text);
                auto body = std::string(trim(fm.body));
                // A glob past the brace alternatives that are expanded would make every file
                // lookup exponential: dropped, and said.
                const auto matchable = [&](std::vector<std::string> globs) {
                    std::erase_if(globs, [&](const std::string& g) {
                        if (glob_expands(g)) {
                            return false;
                        }
                        listed_.push_back(Listed{
                            f.string(),
                            std::format("glob {} has more than {} {{a,b}} alternatives: split it; "
                                        "ignored",
                                        g.substr(0, 80),
                                        kOverlapAlternatives)});
                        return true;
                    });
                    return globs;
                };
                if (src.rules == Rules::cursor_mdc) {
                    // alwaysApply → always; globs → lazy; description only (or nothing) → listed.
                    if (fm.get("alwaysApply") == "true") {
                        out.push_back(
                            Loaded{f.string(), "cursor", body, dir, false, roots_.git_root});
                    } else if (auto globs = matchable(fm.list("globs")); !globs.empty()) {
                        scoped_.push_back(ScopedRule{f.string(), "cursor", dir, globs, body});
                        scoped_shown_.push_back(false);
                    } else {
                        listed_.push_back(
                            Listed{f.string(), fm.get("description").value_or("cursor rule")});
                    }
                } else {
                    const auto asked = fm.list("applyTo");
                    auto globs = matchable(asked);
                    if (globs.empty() && !asked.empty()) {
                        continue; // every glob of it refused: it applies nowhere
                    }
                    const bool everywhere = globs.empty() ||
                                            std::ranges::find(globs, "**") != globs.end() ||
                                            std::ranges::find(globs, "**/*") != globs.end();
                    if (everywhere) {
                        out.push_back(
                            Loaded{f.string(), "copilot", body, dir, false, roots_.git_root});
                    } else {
                        scoped_.push_back(ScopedRule{f.string(), "copilot", dir, globs, body});
                        scoped_shown_.push_back(false);
                    }
                }
            }
            break;
        case Shape::aider_conf:
            if (is_file(p)) {
                auto text = load_inside(p, roots_.git_root, kMaxConfigFile);
                if (!text) {
                    listed_.push_back(Listed{p.string(), std::move(text.error().why)});
                    break;
                }
                for (const auto& rel : aider_read_list(*text)) {
                    declared_.push_back(dir / rel); // watched also while it is not there
                    if (is_file(dir / rel)) {
                        load_file(dir / rel, src.ecosystem, roots_.git_root, dir, out);
                    }
                }
            }
            break;
        case Shape::opencode_json:
            if (is_file(p)) {
                auto text = load_inside(p, roots_.git_root, kMaxConfigFile);
                if (!text) {
                    listed_.push_back(Listed{p.string(), std::move(text.error().why)});
                    break;
                }
                auto json = parse_jsonc(*text);
                if (!json) {
                    listed_.push_back(Listed{p.string(), "unparseable: " + json.error()});
                    break;
                }
                const auto* obj = json->if_object();
                const auto* list = obj ? obj->if_contains("instructions") : nullptr;
                if (list == nullptr || !list->is_array()) {
                    break;
                }
                for (const auto& item : list->get_array()) {
                    if (!item.is_string()) {
                        continue;
                    }
                    const std::string_view named{item.get_string()};
                    if (const auto glob = named.find_first_of("*?[{");
                        glob == std::string_view::npos) {
                        declared_.push_back(dir / named);
                    } else {
                        glob_roots_.push_back(glob_root(dir, named, glob));
                    }
                    for (const auto& f : expand_glob(dir, std::string_view(item.get_string()))) {
                        load_file(f, src.ecosystem, roots_.git_root, dir, out);
                    }
                }
            }
            break;
        }
    }
}

InstructionSet InstructionSet::discover(const Roots& roots) {
    InstructionSet set;
    set.roots_ = roots;
    std::vector<Loaded> loaded;
    if (!roots.home.empty()) {
        for (const auto& src : kUserInstructions) {
            auto p = roots.home / src.path;
            if (is_file(p)) {
                set.load_file(p, src.ecosystem, roots.home, roots.home, loaded);
            }
        }
    }
    const auto user_count = loaded.size();
    for (const auto& dir : chain(roots.git_root, roots.cwd)) {
        set.load_dir(dir, loaded);
    }

    // The budget is measured on a trial dedup (a scratch copy of the seen set), and which files
    // are inlined is decided before the real dedup: a file that ends up only listed never
    // strips a paragraph from one that is inlined.
    std::size_t total = 0;
    {
        auto trial = set.seen_paragraphs_;
        for (const auto& l : loaded) {
            if (!l.too_large) {
                total += dedup_paragraphs(l.body, trial).size();
            }
        }
    }
    // Over budget: the root and the nearest dir's files stay whole, the rest are listed by path.
    const bool over = total > kInstructionBudget;
    for (std::size_t i = 0; i < loaded.size(); ++i) {
        auto& l = loaded[i];
        if (l.too_large) {
            set.listed_.push_back(
                Listed{l.path, std::format("{} KB, too large to inline", size_of(l.path) / 1024)});
            continue;
        }
        const bool keep =
            !over || (i >= user_count && (l.dir == roots.git_root || l.dir == roots.cwd));
        if (!keep) {
            set.listed_.push_back(Listed{l.path, "over the 32 KB instruction budget; read it"});
            continue;
        }
        auto body = dedup_paragraphs(l.body, set.seen_paragraphs_);
        if (!body.empty()) { // empty: every paragraph already shown by an earlier file
            set.always_.push_back(Instruction{l.path, l.ecosystem, std::move(body), l.root});
        }
    }
    return set;
}

std::string InstructionSet::render() const {
    std::string out;
    for (const auto& i : always_) {
        out += std::format("<instructions path=\"{}\">\n{}\n</instructions>\n", i.path, i.body);
    }
    if (!listed_.empty()) {
        out += "Not inlined (read when relevant):\n";
        for (const auto& l : listed_) {
            out += std::format("- {}: {}\n", l.path, l.why);
        }
    }
    return out;
}

std::vector<std::string> InstructionSet::on_touch(const fs::path& path) {
    std::vector<std::string> blocks;
    auto abs =
        path.is_absolute() ? path.lexically_normal() : (roots_.cwd / path).lexically_normal();
    auto rel = abs.lexically_relative(roots_.git_root);
    if (rel.empty() || *rel.begin() == "..") {
        return blocks; // outside the repo: no project rules apply
    }
    auto dir = is_dir(abs) ? abs : abs.parent_path();
    std::vector<Loaded> loaded;
    for (const auto& d : chain(roots_.git_root, dir)) {
        load_dir(d, loaded); // already-scanned dirs are skipped inside
    }
    for (auto& l : loaded) {
        if (l.too_large) {
            blocks.push_back(std::format(
                "{} applies here but is {} KB; read it if needed", l.path, size_of(l.path) / 1024));
            continue;
        }
        auto body = dedup_paragraphs(l.body, seen_paragraphs_);
        if (!body.empty()) {
            blocks.push_back(
                std::format("<instructions path=\"{}\">\n{}\n</instructions>", l.path, body));
        }
    }
    for (std::size_t i = 0; i < scoped_.size(); ++i) {
        if (scoped_shown_[i]) {
            continue;
        }
        const auto& rule = scoped_[i];
        auto under_base = abs.lexically_relative(rule.base);
        if (under_base.empty() || *under_base.begin() == "..") {
            continue; // a rule found in pkg/a governs pkg/a only
        }
        auto rel_to_base = under_base.generic_string();
        const bool hit = std::ranges::any_of(
            rule.globs, [&](const std::string& g) { return glob_match(g, rel_to_base); });
        if (hit) {
            scoped_shown_[i] = true;
            blocks.push_back(std::format(
                "<instructions path=\"{}\">\n{}\n</instructions>", rule.path, rule.body));
        }
    }
    return blocks;
}

// ---- commands --------------------------------------------------------------------------------

const CommandDef* CommandCatalog::find(std::string_view name) const {
    auto it = std::ranges::find(commands, name, &CommandDef::name);
    return it == commands.end() ? nullptr : &*it;
}

namespace {

// `name` without `suffix` (none: unchanged).
std::string without(std::string name, std::string_view suffix) {
    if (!suffix.empty() && name.ends_with(suffix)) {
        name.resize(name.size() - suffix.size());
    }
    return name;
}

std::string command_name(const fs::path& base, const fs::path& file, std::string_view strip) {
    auto rel = file.lexically_relative(base);
    rel.replace_extension();
    auto name = without(rel.generic_string(), strip);
    std::ranges::replace(name, '/', ':');
    return name;
}

std::expected<CommandDef, std::string> load_command(const fs::path& base,
                                                    const fs::path& file,
                                                    const fs::path& trust,
                                                    const CommandSource& src,
                                                    bool project) {
    auto text = load_inside(file, trust, kMaxInlineFile);
    if (!text) {
        return std::unexpected(std::move(text.error().why));
    }
    CommandDef def;
    def.name = command_name(base, file, src.strip);
    def.path = file.string();
    def.syntax = src.syntax;
    def.project = project;
    if (src.syntax == CommandDef::Syntax::markdown) {
        auto fm = parse_frontmatter(*text);
        def.description = fm.get("description").value_or("");
        def.argument_hint = fm.get("argument-hint").value_or("");
        def.model = fm.get("model").value_or("");
        def.agent = fm.get("agent").value_or("");
        def.body = std::string(fm.body);
        return def;
    }
#if TOML_EXCEPTIONS
    toml::table tbl;
    try {
        tbl = toml::parse(*text, file.string());
    } catch (const toml::parse_error& e) {
        return std::unexpected(std::string(e.description()));
    }
#else
    auto parsed = toml::parse(*text, file.string());
    if (!parsed) {
        return std::unexpected(std::string(parsed.error().description()));
    }
    auto tbl = std::move(parsed).table();
#endif
    auto prompt = tbl["prompt"].value<std::string>();
    if (!prompt) {
        return std::unexpected("no `prompt` string");
    }
    def.body = std::move(*prompt);
    def.description = tbl["description"].value_or(std::string{});
    return def;
}

// `trust`: the tree the files must resolve inside (the repo for project files, home for user
// ones); a command file linked from outside it is a problem, never a prompt body.
template <typename Sources>
void collect_commands(const fs::path& root,
                      const fs::path& trust,
                      const Sources& sources,
                      bool project,
                      CommandCatalog& cat) {
    for (const auto& src : sources) {
        auto base = root / src.dir;
        auto suffix = src.syntax == CommandDef::Syntax::gemini_toml ? ".toml" : ".md";
        for (const auto& f : files_in(base, suffix, src.recursive)) {
            auto def = load_command(base, f, trust, src, project);
            if (!def) {
                cat.problems.push_back(Listed{f.string(), def.error()});
                continue;
            }
            if (cat.find(def->name) != nullptr) {
                cat.shadowed.push_back(std::move(*def));
            } else {
                cat.commands.push_back(std::move(*def));
            }
        }
    }
}

// Project dirs nearest first: cwd up to the git root.
std::vector<fs::path> project_dirs(const Roots& roots) {
    auto dirs = chain(roots.git_root, roots.cwd);
    std::ranges::reverse(dirs);
    return dirs;
}

} // namespace

CommandCatalog discover_commands(const Roots& roots) {
    CommandCatalog cat;
    for (const auto& dir : project_dirs(roots)) {
        collect_commands(dir, roots.git_root, kProjectCommands, true, cat);
    }
    if (!roots.home.empty()) {
        collect_commands(roots.home, roots.home, kUserCommands, false, cat);
    }
    // lol's own commands are never overridden: the repo's `feature.md` is `/lfeature`, unless a
    // file of that name is there: a real name beats a renamed one, which is then shadowed.
    std::vector<std::string> real;
    for (const auto& c : cat.commands) {
        real.push_back(c.name);
    }
    std::vector<CommandDef> kept;
    for (auto& c : cat.commands) {
        if (std::ranges::contains(kRunCommands, c.name) ||
            std::ranges::contains(kHousekeeping, c.name)) {
            if (std::ranges::contains(real, "l" + c.name)) {
                cat.shadowed.push_back(std::move(c));
                continue;
            }
            c.name.insert(0, "l");
        }
        kept.push_back(std::move(c));
    }
    cat.commands = std::move(kept);
    return cat;
}

// ---- what discovery reads, watched ----------------------------------------------------------

namespace {

// Paths in the order added, each once: a set, so 20,000 a config names cost no pairwise compare.
class WatchList {
public:
    void add(fs::path path, int depth, const fs::path& root, bool recursive = false) {
        add(tools::Watched{
            .path = std::move(path), .depth = depth, .recursive = recursive, .root = root});
    }

    void add(tools::Watched w) {
        if (seen_.insert(std::format("{}\n{}\n{}", w.path.string(), w.depth, w.recursive)).second) {
            out_.push_back(std::move(w));
        }
    }

    [[nodiscard]] std::vector<tools::Watched> take() { return std::move(out_); }

private:
    std::vector<tools::Watched> out_;
    std::unordered_set<std::string> seen_;
};

void add_instruction_rows(WatchList& out, const Roots& roots) {
    if (!roots.home.empty()) {
        for (const auto& src : kUserInstructions) {
            out.add(roots.home / src.path, 0, roots.home);
        }
    }
    for (const auto& dir : chain(roots.git_root, roots.cwd)) {
        for (const auto& src : kInstructionSources) {
            if (src.shape == Shape::aider_conf || src.shape == Shape::opencode_json) {
                continue; // a config, not instructions: it may hold keys
            }
            const bool many = src.shape == Shape::dir_files || src.shape == Shape::file_or_dir;
            out.add(dir / src.path, many ? 1 : 0, roots.git_root);
        }
    }
}

// What a config imports (aider's `read:`, opencode's `"instructions"`), there or not yet, and
// what discovery loaded: instruction text, never the config itself. Each under the root
// discovery read it under: a project config's import under the repo, whatever its path says.
void add_imported(WatchList& out, const Roots& roots, const InstructionSet& set) {
    for (const auto& d : set.declared()) {
        out.add(d, 0, roots.git_root);
    }
    for (auto g : set.glob_roots()) {
        g.root = roots.git_root;
        out.add(std::move(g));
    }
    for (const auto& i : set.always()) {
        out.add(i.path, 0, i.root);
    }
}

} // namespace

std::vector<tools::Watched> instruction_files(const Roots& roots, const InstructionSet& set) {
    WatchList out;
    add_instruction_rows(out, roots);
    add_imported(out, roots, set);
    return out.take();
}

std::vector<tools::Watched> instruction_paths(const Roots& roots, const InstructionSet& set) {
    WatchList out;
    add_instruction_rows(out, roots);
    for (const auto& dir : chain(roots.git_root, roots.cwd)) {
        for (const auto& src : kInstructionSources) {
            if (src.shape == Shape::aider_conf || src.shape == Shape::opencode_json) {
                out.add(dir / src.path, 0, roots.git_root); // read again next run, never quoted
            }
        }
    }
    add_imported(out, roots, set);
    for (const auto& l : set.listed()) {
        out.add(l.path, 0, roots.git_root);
    }
    return out.take();
}

std::vector<tools::Watched> command_paths(const Roots& roots) {
    WatchList out;
    for (const auto& dir : project_dirs(roots)) {
        for (const auto& src : kProjectCommands) {
            out.add(dir / src.dir, 1, roots.git_root, src.recursive); // as deep as discovery reads
        }
    }
    if (!roots.home.empty()) {
        for (const auto& src : kUserCommands) {
            out.add(roots.home / src.dir, 1, roots.home, src.recursive);
        }
    }
    return out.take();
}

std::vector<tools::Watched> role_paths(const Roots& roots) {
    WatchList out;
    for (const auto& dir : project_dirs(roots)) {
        for (const auto& src : kRoleDirs) {
            out.add(dir / src.dir, 1, roots.git_root);
        }
    }
    if (!roots.home.empty()) {
        for (const auto& src : kUserRoleDirs) {
            out.add(roots.home / src.dir, 1, roots.home);
        }
    }
    return out.take();
}

std::vector<tools::Watched> skill_paths(const Roots& roots) {
    WatchList out;
    for (const auto& dir : project_dirs(roots)) {
        for (const auto d : kSkillDirs) {
            out.add(dir / d, 2, roots.git_root); // each skill's dir, and its SKILL.md
        }
    }
    if (!roots.home.empty()) {
        for (const auto d : kUserSkillDirs) {
            out.add(roots.home / d, 2, roots.home);
        }
    }
    return out.take();
}

std::vector<std::string> InstructionEdits::reminders() {
    std::vector<std::string> out;
    for (const auto& path : watch_.changed()) {
        const auto shown = path.string();
        if (is_dir(path)) {
            out.push_back(std::format(
                "the instruction files in {} changed since this run began; read them: they apply "
                "now (the system prompt has the old ones until the next run)",
                shown));
            continue;
        }
        if (!is_file(path)) {
            out.push_back(std::format(
                "{} was removed since this run began: its rules no longer apply", shown));
            continue;
        }
        // Read as discovery read it: under the root it accepted the file under, never one its
        // path suggests (a project config's import under the repo, a home file's under home).
        const auto* entry = watch_.find(path);
        if (entry == nullptr || entry->root.empty()) {
            out.push_back(std::format("{} changed since this run began; read it", shown));
            continue;
        }
        auto text = load_inside(path, entry->root, kInstructionBudget);
        if (!text && text.error().too_large) {
            out.push_back(
                std::format("{} changed since this run began ({} KB): read it, its rules apply now",
                            shown,
                            size_of(path) / 1024));
            continue;
        }
        if (!text) {
            out.push_back(std::format(
                "{} changed since this run began and was not read: {}", shown, text.error().why));
            continue;
        }
        out.push_back(std::format(
            "{} changed since this run began. It says now (this replaces what the system prompt "
            "shows of it, until the next run):\n<instructions path=\"{}\">\n{}\n</instructions>",
            shown,
            shown,
            trim(*text)));
    }
    return out;
}

// ---- roles -----------------------------------------------------------------------------------

const RoleDef* RoleCatalog::find(std::string_view name) const {
    auto it = std::ranges::find(roles, name, &RoleDef::name);
    return it == roles.end() ? nullptr : &*it;
}

RoleCatalog discover_roles(const Roots& roots) {
    RoleCatalog cat;
    auto& roles = cat.roles;
    auto collect = [&](const fs::path& base, const fs::path& trust, std::string_view strip) {
        for (const auto& f : files_in(base, ".md", false)) {
            auto text = load_inside(f, trust, kMaxInlineFile);
            if (!text) {
                cat.problems.push_back(Listed{f.string(), std::move(text.error().why)});
                continue;
            }
            auto fm = parse_frontmatter(*text);
            RoleDef role;
            role.name = fm.get("name").value_or(without(f.stem().string(), strip));
            if (std::ranges::find(roles, role.name, &RoleDef::name) != roles.end()) {
                continue; // first wins: project before user, .claude before .opencode
            }
            role.description = fm.get("description").value_or("");
            role.model = fm.get("model").value_or("");
            role.tools = fm.list("tools");
            role.body = std::string(trim(fm.body));
            role.path = f.string();
            roles.push_back(std::move(role));
        }
    };
    for (const auto& dir : project_dirs(roots)) {
        for (const auto& src : kRoleDirs) {
            collect(dir / src.dir, roots.git_root, src.strip);
        }
    }
    if (!roots.home.empty()) {
        for (const auto& src : kUserRoleDirs) {
            collect(roots.home / src.dir, roots.home, src.strip);
        }
    }
    return cat;
}

// ---- skills ----------------------------------------------------------------------------------

const SkillDef* SkillCatalog::find(std::string_view name) const {
    auto it = std::ranges::find(skills, name, &SkillDef::name);
    return it == skills.end() ? nullptr : &*it;
}

SkillCatalog discover_skills(const Roots& roots, const prompt::Library& builtins) {
    SkillCatalog cat;
    auto& skills = cat.skills;
    auto add = [&](SkillDef s) {
        if (std::ranges::find(skills, s.name, &SkillDef::name) == skills.end()) {
            skills.push_back(std::move(s));
        }
    };
    auto from_dir = [&](const fs::path& base, const fs::path& trust) {
        if (!is_dir(base)) {
            return;
        }
        std::vector<fs::path> dirs;
        std::error_code ec;
        for (auto it = fs::directory_iterator(base, ec); !ec && it != fs::directory_iterator();
             it.increment(ec)) {
            dirs.push_back(it->path());
        }
        std::ranges::sort(dirs);
        for (const auto& d : dirs) {
            auto file = d / "SKILL.md";
            if (!is_file(file)) {
                continue;
            }
            auto text = load_inside(file, trust, kMaxInlineFile);
            if (!text) {
                cat.problems.push_back(Listed{file.string(), std::move(text.error().why)});
                continue;
            }
            auto fm = parse_frontmatter(*text);
            add(SkillDef{fm.get("name").value_or(d.filename().string()),
                         fm.get("description").value_or(""),
                         file.string(),
                         false});
        }
    };
    for (const auto& dir : project_dirs(roots)) {
        for (auto d : kSkillDirs) {
            from_dir(dir / d, roots.git_root);
        }
    }
    if (!roots.home.empty()) {
        for (auto d : kUserSkillDirs) {
            from_dir(roots.home / d, roots.home);
        }
    }
    for (const auto& e : builtins.under("skills/")) {
        if (!e.path.ends_with("/SKILL.md")) {
            continue;
        }
        auto fm = parse_frontmatter(e.content);
        auto dir = e.path.substr(7, e.path.size() - 7 - 9); // skills/<name>/SKILL.md
        add(SkillDef{fm.get("name").value_or(std::string(dir)),
                     fm.get("description").value_or(""),
                     std::string(e.path),
                     true});
    }
    return cat;
}

std::string render_skill_index(std::span<const SkillDef> skills) {
    std::string out;
    for (const auto& s : skills) {
        out += std::format("- {}: {}\n", s.name, s.description);
    }
    // The built-in commands load by name too (`skill {name: "planx"}`); a skill of that name
    // wins, as the tool tries skills first.
    for (const auto& c : tools::command_skills()) {
        if (std::ranges::none_of(skills, [&](const SkillDef& s) { return s.name == c.name; })) {
            out += std::format("- {}: {}\n", c.name, c.line);
        }
    }
    return out;
}

// ---- MCP -------------------------------------------------------------------------------------

namespace {

std::vector<std::pair<std::string, std::string>> string_pairs(const boost::json::value* v) {
    std::vector<std::pair<std::string, std::string>> out;
    if (v == nullptr || !v->is_object()) {
        return out;
    }
    for (const auto& [k, val] : v->get_object()) {
        if (val.is_string()) {
            out.emplace_back(std::string(k), std::string(val.get_string()));
        }
    }
    return out;
}

std::vector<std::string> strings(const boost::json::value* v) {
    std::vector<std::string> out;
    if (v == nullptr || !v->is_array()) {
        return out;
    }
    for (const auto& item : v->get_array()) {
        if (item.is_string()) {
            out.emplace_back(item.get_string());
        }
    }
    return out;
}

std::expected<std::vector<McpServer>, std::string> parse_mcp(std::string_view text,
                                                             McpFormat format) {
    std::vector<McpServer> out;
    if (format == McpFormat::codex_toml) {
#if TOML_EXCEPTIONS
        toml::table tbl;
        try {
            tbl = toml::parse(text);
        } catch (const toml::parse_error& e) {
            return std::unexpected(std::string(e.description()));
        }
#else
        auto parsed = toml::parse(text);
        if (!parsed) {
            return std::unexpected(std::string(parsed.error().description()));
        }
        auto tbl = std::move(parsed).table();
#endif
        const auto* servers = tbl["mcp_servers"].as_table();
        if (servers == nullptr) {
            return out;
        }
        for (const auto& [name, node] : *servers) {
            const auto* t = node.as_table();
            if (t == nullptr) {
                continue;
            }
            McpServer s;
            s.name = std::string(name.str());
            s.type = (*t)["url"] ? "http" : "stdio";
            s.command = (*t)["command"].value_or(std::string{});
            s.url = (*t)["url"].value_or(std::string{});
            if (const auto* args = (*t)["args"].as_array()) {
                for (const auto& a : *args) {
                    if (auto str = a.value<std::string>()) {
                        s.args.push_back(*str);
                    }
                }
            }
            auto pairs = [](const toml::table* table) {
                std::vector<std::pair<std::string, std::string>> kv;
                if (table != nullptr) {
                    for (const auto& [k, v] : *table) {
                        if (auto str = v.value<std::string>()) {
                            kv.emplace_back(std::string(k.str()), *str);
                        }
                    }
                }
                return kv;
            };
            s.env = pairs((*t)["env"].as_table());
            s.headers = pairs((*t)["http_headers"].as_table());
            out.push_back(std::move(s));
        }
        return out;
    }
    auto json = parse_jsonc(text);
    if (!json) {
        return std::unexpected(json.error());
    }
    const auto* root = json->if_object();
    if (root == nullptr) {
        return std::unexpected("not a JSON object");
    }
    const auto* servers = root->if_contains(format == McpFormat::opencode ? "mcp" : "mcpServers");
    if (servers == nullptr || !servers->is_object()) {
        return out;
    }
    for (const auto& [name, val] : servers->get_object()) {
        const auto* o = val.if_object();
        if (o == nullptr) {
            continue;
        }
        McpServer s;
        s.name = std::string(name);
        if (format == McpFormat::opencode) {
            // `enabled: false` is how OpenCode turns a server off without deleting it.
            if (const auto* on = o->if_contains("enabled");
                on != nullptr && on->is_bool() && !on->get_bool()) {
                continue;
            }
            auto type = json_string(o->if_contains("type"));
            if (type == "remote") {
                s.type = "http";
                s.url = json_string(o->if_contains("url"));
                s.headers = string_pairs(o->if_contains("headers"));
            } else {
                s.type = "stdio";
                auto cmd = strings(o->if_contains("command"));
                if (!cmd.empty()) {
                    s.command = cmd.front();
                    s.args.assign(cmd.begin() + 1, cmd.end());
                }
                s.env = string_pairs(o->if_contains("environment"));
            }
        } else {
            auto url = json_string(o->if_contains("url"));
            if (url.empty()) {
                url = json_string(o->if_contains("httpUrl"));
            }
            s.type = url.empty() ? "stdio" : "http";
            s.url = url;
            s.command = json_string(o->if_contains("command"));
            s.args = strings(o->if_contains("args"));
            s.env = string_pairs(o->if_contains("env"));
            s.headers = string_pairs(o->if_contains("headers"));
        }
        out.push_back(std::move(s));
    }
    return out;
}

template <typename Sources>
void collect_mcp(const fs::path& root,
                 const Sources& sources,
                 std::string_view scope,
                 McpConfig& cfg) {
    for (const auto& src : sources) {
        auto p = root / src.path;
        if (!is_file(p)) {
            continue;
        }
        // A config linked in from outside its root is not this project's (or user's) config.
        auto text = load_inside(p, root, src.limit);
        if (!text) {
            cfg.problems.push_back(Listed{p.string(), std::move(text.error().why)});
            continue;
        }
        cfg.sources.push_back(p.string());
        auto servers = parse_mcp(*text, src.format);
        if (!servers) {
            cfg.problems.push_back(Listed{p.string(), "unparseable: " + servers.error()});
            continue;
        }
        for (auto& s : *servers) {
            if (std::ranges::find(cfg.servers, s.name, &McpServer::name) != cfg.servers.end()) {
                continue;
            }
            s.scope = std::string(scope);
            s.source = p.string();
            cfg.servers.push_back(std::move(s));
        }
    }
}

} // namespace

McpConfig discover_mcp(const Roots& roots) {
    McpConfig cfg;
    collect_mcp(roots.git_root, kProjectMcp, "project", cfg);
    if (!roots.home.empty()) {
        collect_mcp(roots.home, kGlobalMcp, "global", cfg);
    }
    return cfg;
}

} // namespace lol::agent::imports
