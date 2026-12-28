#include "lol/agent/imports.hpp"

#include "lol/agent/commands.hpp"
#include "lol/agent/files.hpp"
#include "lol/agent/frontmatter.hpp"
#include "lol/agent/glob.hpp"
#include "lol/agent/history.hpp"
#include "lol/tools/mcp/config.hpp"
#include "lol/tools/skill.hpp"

#include <sys/stat.h>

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

// A config file (aider, opencode) is a few KB; anything this big is not one.
constexpr std::size_t kMaxConfigFile = std::size_t{1024} * 1024;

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

// A link to a file or folder that was moved or deleted, or that nobody lets us look at.
bool is_broken_link(const fs::path& p) {
    std::error_code ec;
    return fs::is_symlink(fs::symlink_status(p, ec)) && !fs::exists(p, ec);
}

// There for whoever put it there: a broken link is found, so that what is wrong with it is said.
bool is_given(const fs::path& p) {
    return is_file(p) || is_broken_link(p);
}

// The same for an entry of a walk, which mostly knows what it is without a look at the disk.
bool is_given(const fs::directory_entry& e) {
    std::error_code ec;
    return e.is_regular_file(ec) || (e.is_symlink(ec) && !e.exists(ec));
}

bool is_dir(const fs::path& p) {
    std::error_code ec;
    return fs::is_directory(p, ec);
}

// `base / rel`, or the link to nothing on the way there (`.claude` for all that is in it): what
// reads that finds out and says so.
fs::path led_to(const fs::path& base, const fs::path& rel) {
    auto at = base;
    for (const auto& part : rel) {
        at /= part;
        if (is_broken_link(at)) {
            break;
        }
    }
    return at;
}

// One entry of one folder, a link not followed: on a Mac `AGENTS.MD` is `AGENTS.md` once more.
bool is_same_entry(const fs::path& a, const fs::path& b) {
    struct stat one{};
    struct stat other{};
    return a == b || (::lstat(a.c_str(), &one) == 0 && ::lstat(b.c_str(), &other) == 0 &&
                      one.st_dev == other.st_dev && one.st_ino == other.st_ino);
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

// Where `p` really is, from `root`; nothing when that is outside.
std::optional<fs::path> place_in(const fs::path& root, const fs::path& p) {
    auto rel = canonical_or_self(p).lexically_relative(canonical_or_self(root));
    if (rel.empty() || *rel.begin() == "..") {
        return std::nullopt;
    }
    return rel;
}

// Why a file was not loaded: it resolves (through a symlink or `..`) outside `root`, the tree it
// was found for; it links to nothing; it is over the limit; or the OS failed. `too_large` lets a
// caller list a big instruction file instead of reporting it as a problem.
struct Unloaded {
    std::string why;
    std::string fix; // for the user
    bool too_large = false;
};

// Once, also where several rows of a table lead to it.
void name_unread(std::vector<Listed>& named, const fs::path& file, Unloaded reason) {
    if (std::ranges::none_of(named,
                             [&file](const Listed& l) { return is_same_entry(l.path, file); })) {
        named.push_back({file.string(), std::move(reason.why), std::move(reason.fix)});
    }
}

// `file`'s text, read through read_head_inside: containment is checked on the open descriptor
// and the text read from that same one, so a link to a private file (or one swapped in after the
// check) never reaches the model's context, and at most `limit` bytes are ever read.
std::expected<std::string, Unloaded>
load_inside(const fs::path& file, const fs::path& root, std::size_t limit) {
    auto head = read_head_inside(root, file, limit);
    if (!head) {
        if (head.error().kind == ContainedError::Kind::outside ||
            (is_dir(file) && !place_in(root, file))) {
            return std::unexpected(
                Unloaded{std::format("resolves outside {}; not loaded", root.string()),
                         "put the file itself there"});
        }
        if (head.error().kind == ContainedError::Kind::missing && is_broken_link(file)) {
            return std::unexpected(
                Unloaded{"links to a path that is not there; not loaded", "correct the link"});
        }
        return std::unexpected(
            Unloaded{std::move(head.error().message), "see to it that lol can read it"});
    }
    if (head->size > limit) {
        return std::unexpected(
            Unloaded{std::format("too large: {} bytes, limit {}; not loaded", head->size, limit),
                     "make it smaller",
                     true});
    }
    return std::move(head->text);
}

// Sorted so discovery order never depends on the filesystem's. A `dir` that links to nothing is its
// own one entry: what reads it finds out and says so.
std::vector<fs::path> files_in(const fs::path& dir, std::string_view suffix, bool recursive) {
    std::vector<fs::path> out;
    std::error_code ec;
    if (is_broken_link(dir)) {
        return {dir};
    }
    if (!is_dir(dir)) {
        return out;
    }
    auto add = [&](const fs::directory_entry& e) {
        if (e.path().filename().string().ends_with(suffix) && is_given(e)) {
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

// The dir that `pattern` names before its first wildcard, which is at `wildcard`: there the walk
// begins. Empty: at the base.
std::string_view glob_dir(std::string_view pattern, std::size_t wildcard) {
    const auto slash = pattern.rfind('/', wildcard);
    return slash == std::string_view::npos ? std::string_view{} : pattern.substr(0, slash);
}

// A dir that a walk goes past: what a build wrote, or another branch's checkout (lol -w, a worktree
// worker), whose files are not this one's.
bool is_passed_over(const fs::path& dir) {
    return skipped_dir(dir.filename().string()) ||
           (dir.filename() == "worktrees" && dir.parent_path().filename() == ".claude");
}

// In one of them that does not hold `from` too: who works in such a dir means what is in it. Both
// from the root.
bool is_in_passed_over(fs::path dir, const fs::path& from) {
    const auto holds_from = [&from](const fs::path& d) {
        const auto rel = from.lexically_relative(d);
        return !rel.empty() && *rel.begin() != "..";
    };
    for (; dir.has_relative_path(); dir = dir.parent_path()) {
        if (is_passed_over(dir) && !holds_from(dir)) {
            return true;
        }
    }
    return false;
}

// Files under `base` whose relative path matches `pattern` (or the one file it names). The dir a
// pattern begins with may be a link; one to nothing or out of `root` is the one entry, not walked.
std::vector<fs::path>
expand_glob(const fs::path& base, std::string_view pattern, const fs::path& root) {
    const auto wildcard = pattern.find_first_of("*?[{");
    if (wildcard == std::string_view::npos) {
        auto p = led_to(base, pattern);
        return is_given(p) ? std::vector<fs::path>{p} : std::vector<fs::path>{};
    }
    const auto named = glob_dir(pattern, wildcard);
    const auto dir = led_to(base, named);
    const auto place = place_in(root, dir);
    if (is_broken_link(dir) || (is_dir(dir) && !place)) {
        return {dir};
    }
    // By the name that was given, and by where it leads.
    const auto from = place_in(root, base).value_or(".");
    if (is_in_passed_over((from / named).lexically_normal(), from) ||
        (place && is_in_passed_over(*place, from))) {
        return {};
    }
    std::vector<fs::path> out;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(dir, ec);
         !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        std::error_code fec;
        if (it->is_directory(fec) && is_passed_over(it->path())) {
            it.disable_recursion_pending();
            continue;
        }
        if (is_given(*it) &&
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
    const auto dir = glob_dir(pattern, wildcard);
    const auto rest = pattern.substr(dir.empty() ? 0 : dir.size() + 1);
    const auto levels = static_cast<int>(std::ranges::count(rest, '/')) + 1;
    return tools::Watched{.path = dir.empty() ? base : base / dir,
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

// `body` without the paragraphs in `seen`, which gets the rest.
std::string dedup_paragraphs(std::string_view body, std::set<std::uint64_t>& seen) {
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

void InstructionSet::load_file(const fs::path& file,
                               std::string_view ecosystem,
                               const fs::path& root,
                               const fs::path& scope,
                               std::vector<Loaded>& out) {
    // Containment first: a rejected alias (a home file linking into a checkout) must not mark
    // its target seen, or the target is skipped when its own discovery reaches it.
    auto text = load_inside(file, root, kMaxInlineFile);
    if (!text && !text.error().too_large) {
        name_unread(listed_, file, std::move(text.error()));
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
        const auto p = led_to(dir, src.path);
        switch (src.shape) {
        case Shape::file:
            if (is_given(p)) {
                load_file(p, src.ecosystem, roots_.git_root, dir, out);
            }
            break;
        case Shape::file_or_dir:
            if (is_given(p)) {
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
                    name_unread(listed_, f, std::move(text.error()));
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
            if (is_given(p)) {
                auto text = load_inside(p, roots_.git_root, kMaxConfigFile);
                if (!text) {
                    name_unread(listed_, p, std::move(text.error()));
                    break;
                }
                for (const auto& rel : aider_read_list(*text)) {
                    declared_.push_back(dir / rel); // watched also while it is not there
                    if (const auto file = led_to(dir, rel); is_given(file)) {
                        load_file(file, src.ecosystem, roots_.git_root, dir, out);
                    }
                }
            }
            break;
        case Shape::opencode_json:
            if (is_given(p)) {
                auto text = load_inside(p, roots_.git_root, kMaxConfigFile);
                if (!text) {
                    name_unread(listed_, p, std::move(text.error()));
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
                    for (const auto& f : expand_glob(dir, named, roots_.git_root)) {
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
            const auto p = led_to(roots.home, src.path);
            if (is_given(p)) {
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
        auto key = w.path.native();
        key += w.recursive ? "\nall" : "\n" + std::to_string(w.depth);
        if (seen_.insert(std::move(key)).second) {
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
    for (auto& found : found_instructions(roots, set)) {
        out.add(std::move(found));
    }
    return out.take();
}

std::vector<tools::Watched> found_instructions(const Roots& roots, const InstructionSet& set) {
    WatchList out;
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

InstructionEdits::InstructionEdits(const Roots& roots, const InstructionSet& set)
    : roots_(roots), watch_(instruction_files(roots, set)) {
    shows(set);
}

void InstructionEdits::use(const InstructionSet& set) {
    watch_.set(instruction_files(roots_, set));
    shows(set);
}

void InstructionEdits::shows(const InstructionSet& set) {
    shown_.clear();
    for (const auto& one : set.always()) {
        shown_.push_back({.path = one.path, .text = fnv1a(one.body)});
    }
}

std::vector<InstructionEdits::Edit> InstructionEdits::reminders() {
    std::vector<Edit> out;
    for (const auto& path : watch_.changed()) {
        const auto shown = path.string();
        auto known = std::ranges::find(shown_, shown, &Shown::path);
        if (known == shown_.end()) {
            known = shown_.insert(known, {.path = shown});
        }
        const auto had = std::exchange(known->text, 0); // set again once it is told
        const auto tell = [&](std::string reminder) {
            out.push_back({.path = shown, .reminder = std::move(reminder)});
        };
        if (is_dir(path)) {
            tell(std::format("the instruction files in {} changed since this run began; read them: "
                             "they apply now, in place of what the system prompt shows of them",
                             shown));
            continue;
        }
        if (!is_file(path)) {
            tell(std::format("{} was removed since this run began: its rules no longer apply",
                             shown));
            continue;
        }
        // Read as discovery read it: under the root it accepted the file under, never one its
        // path suggests (a project config's import under the repo, a home file's under home).
        const auto* entry = watch_.find(path);
        if (entry == nullptr || entry->root.empty()) {
            tell(std::format("{} changed since this run began; read it", shown));
            continue;
        }
        auto text = load_inside(path, entry->root, kInstructionBudget);
        if (!text && text.error().too_large) {
            tell(
                std::format("{} changed since this run began ({} KB): read it, its rules apply now",
                            shown,
                            size_of(path) / 1024));
            continue;
        }
        if (!text) {
            tell(std::format(
                "{} changed since this run began and was not read: {}", shown, text.error().why));
            continue;
        }
        std::set<std::uint64_t> alone; // as discovery took it, but for what another file said first
        known->text = fnv1a(dedup_paragraphs(*text, alone));
        if (known->text == had) {
            continue;
        }
        tell(std::format("{} changed since this run began. It says now (this replaces what the "
                         "system prompt shows of it):\n<instructions path=\"{}\">\n{}\n"
                         "</instructions>",
                         shown,
                         shown,
                         trim(*text)));
        out.back().text = std::string(trim(*text));
    }
    return out;
}

// ---- roles -----------------------------------------------------------------------------------

const RoleDef* RoleCatalog::find(std::string_view name) const {
    auto it = std::ranges::find(roles, name, &RoleDef::name);
    return it == roles.end() ? nullptr : &*it;
}

namespace {

// What a role file calls itself, as a list and `task {role}` can hold it: a quoted name may have
// line breaks in it, and be of any length.
std::string role_name(std::string_view said) {
    std::string out;
    for (const char c : said) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte > ' ' && byte != 0x7F) {
            out += c;
        } else if (!out.empty() && out.back() != ' ') {
            out += ' ';
        }
    }
    return std::string(trim(utf8_prefix(out, kRoleName)));
}

} // namespace

RoleCatalog discover_roles(const Roots& roots) {
    RoleCatalog cat;
    auto& roles = cat.roles;
    auto collect = [&](const fs::path& base, const fs::path& trust, std::string_view strip) {
        for (const auto& f : files_in(base, ".md", false)) {
            auto text = load_inside(f, trust, kMaxInlineFile);
            if (!text) {
                name_unread(cat.problems, f, std::move(text.error()));
                continue;
            }
            auto fm = parse_frontmatter(*text);
            RoleDef role;
            role.name = role_name(fm.get("name").value_or(""));
            if (role.name.empty()) {
                role.name = role_name(without(f.stem().string(), strip));
            }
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
            collect(led_to(dir, src.dir), roots.git_root, src.strip);
        }
    }
    if (!roots.home.empty()) {
        for (const auto& src : kUserRoleDirs) {
            collect(led_to(roots.home, src.dir), roots.home, src.strip);
        }
    }
    return cat;
}

namespace {

// Descriptions are written to be matched, with examples and lists of words: main's prompt takes
// what the role is, which stands first.
std::string first_sentence(std::string_view text) {
    constexpr std::size_t kMost = 160;
    text = trim(text);
    text = text.substr(0, text.find('\n'));
    if (const auto dot = text.find(". "); dot != std::string_view::npos) {
        text = text.substr(0, dot + 1);
    }
    return text.size() <= kMost ? std::string(text) : std::string(utf8_prefix(text, kMost)) + "…";
}

} // namespace

std::string render_role_index(std::span<const RoleDef> roles) {
    std::string out;
    std::size_t left = 0;
    std::string where; // the first that did not fit
    for (const auto& role : roles) {
        const auto what = first_sentence(role.description);
        const auto line = std::format("- {}{}{}\n", role.name, what.empty() ? "" : ": ", what);
        if (out.size() + line.size() <= kRoleIndexBytes) {
            out += line;
        } else if (left++ == 0) {
            where = fs::path(role.path).parent_path().string();
        }
    }
    return left == 0 ? out : out + std::format("- +{} more, in {}\n", left, where);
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
        std::vector<fs::path> dirs;
        if (is_broken_link(base)) {
            dirs.push_back(base);
        }
        std::error_code ec;
        for (auto it = fs::directory_iterator(base, ec); !ec && it != fs::directory_iterator();
             it.increment(ec)) {
            dirs.push_back(it->path());
        }
        std::ranges::sort(dirs);
        for (const auto& d : dirs) {
            const auto file = is_broken_link(d) ? d : d / "SKILL.md";
            if (!is_given(file)) {
                continue;
            }
            auto text = load_inside(file, trust, kMaxInlineFile);
            if (!text) {
                name_unread(cat.problems, file, std::move(text.error()));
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
            from_dir(led_to(dir, d), roots.git_root);
        }
    }
    if (!roots.home.empty()) {
        for (auto d : kUserSkillDirs) {
            from_dir(led_to(roots.home, d), roots.home);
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

McpConfig discover_mcp(const Roots& roots) {
    McpConfig out;
    for (const auto& file : {roots.git_root / ".mcp.json", roots.home / ".lol/mcp.json"}) {
        if (!is_file(file) || !file.is_absolute()) {
            continue;
        }
        out.sources.push_back(file.string());
        const auto read = tools::mcp::load(std::span(&file, 1), tools::mcp::process_env());
        for (const std::string_view problem : read.errors) {
            // "<file>: server x: why", "<file>:3:31: not JSON: why"
            const auto why = problem.find_first_not_of(": ", file.string().size());
            out.problems.push_back(
                Listed{file.string(), std::string(problem.substr(std::min(why, problem.size())))});
        }
    }
    return out;
}

} // namespace lol::agent::imports
