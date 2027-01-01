#include "lol/guards/user_work.hpp"

#include "lol/guards/expand.hpp"

#include <fnmatch.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <memory>
#include <system_error>
#include <utility>

namespace lol::guards {

namespace fs = std::filesystem;

namespace {

bool has_glob(std::string_view text) {
    return text.find_first_of("*?[") != std::string_view::npos;
}

// Is `path` `dir` or in it?
bool in(const fs::path& path, const fs::path& dir) {
    return std::ranges::mismatch(dir, path).in1 == dir.end();
}

// A path split where its first glob is. Links in the directories of `literal` are followed as the
// kernel would.
struct Target {
    fs::path literal;
    fs::path pattern; // relative to literal; empty without a glob
};

Target resolve(const fs::path& dir, const fs::path& word, bool globs) {
    Target out{.literal = word.is_absolute() ? word.root_path() : dir, .pattern = {}};
    bool last_is_name = false;
    for (const auto& part : word.relative_path()) {
        if (part.empty() || part == ".") {
            last_is_name = false; // `link/` and `link/.` are what it leads to
            continue;
        }
        if (!out.pattern.empty() || (globs && has_glob(part.string()))) {
            out.pattern /= part;
        } else {
            out.literal /= part;
            last_is_name = part != "..";
        }
    }
    std::error_code ec;
    // The last component is not followed: `rm link` removes the link.
    const bool own = out.pattern.empty() && last_is_name;
    if (auto real = fs::weakly_canonical(own ? out.literal.parent_path() : out.literal, ec); !ec) {
        out.literal = own ? real / out.literal.filename() : real;
    }
    return out;
}

bool is_there(const fs::path& path) {
    std::error_code ec;
    return fs::symlink_status(path, ec).type() != fs::file_type::not_found;
}

bool matches(const Target& target, const fs::path& file, int flags) {
    if (in(target.literal, file)) {
        return true; // in a directory that is the user's as a whole
    }
    if (!in(file, target.literal)) {
        return false;
    }
    if (target.pattern.empty() || std::ranges::contains(target.pattern, fs::path(".."))) {
        return true;
    }
    for (auto rest = file.lexically_relative(target.literal); !rest.empty();
         rest = rest.parent_path()) {
        if (::fnmatch(target.pattern.c_str(), rest.c_str(), flags) == 0) {
            return true;
        }
    }
    return false;
}

// May a pathspec's glob, whose `*` crosses directories, name something in the untracked directory
// `dir`? Its files are not listed. In one too big to look through: yes.
bool reaches_into(const Target& target, const fs::path& dir) {
    constexpr int kWalked = 20'000;
    if (target.pattern.empty() || !in(dir, target.literal)) {
        return false;
    }
    std::error_code ec;
    int walked = 0;
    const auto from = target.literal.native().size() + (target.literal.has_filename() ? 1 : 0);
    for (fs::recursive_directory_iterator
             at(dir, fs::directory_options::skip_permission_denied, ec),
         end;
         !ec && at != end;
         at.increment(ec)) {
        const auto name = at->path().native().substr(from);
        if (++walked > kWalked || ::fnmatch(target.pattern.c_str(), name.c_str(), 0) == 0) {
            return true;
        }
    }
    return false;
}

fs::path bare(const UserFile& file) {
    auto path = std::string_view(file.path);
    if (path.ends_with('/')) {
        path.remove_suffix(1);
    }
    return path;
}

// Also `Ä` to `Þ`, but for the `×` among them: German writes its nouns with a capital.
std::string lower(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    unsigned char before = 0;
    for (const char at : text) {
        const auto c = static_cast<unsigned char>(at);
        const bool latin = before == 0xC3 && c >= 0x80 && c <= 0x9E && c != 0x97;
        out += static_cast<char>(latin ? c + 0x20 : std::tolower(c));
        before = c;
    }
    return out;
}

// A list of words, looked up by first letter: a pasted log of megabytes is asked once per word in
// it, not once per word of every list.
template <std::size_t N>
class WordList {
    static_assert(N <= 64); // a bit each

public:
    template <class... Word>
    consteval explicit WordList(Word... words) : words_{std::string_view(words)...} {
        for (std::size_t i = 0; i < N; ++i) {
            by_first_.at(slot(words_.at(i).front())) |= std::uint64_t{1} << i;
        }
    }

    // Does `accept(word)` say yes to one of the words that `text` starts with?
    template <class Accept>
    [[nodiscard]] bool starts(std::string_view text, Accept accept) const {
        if (text.empty()) {
            return false;
        }
        for (auto left = by_first_.at(slot(text.front())); left != 0; left &= left - 1) {
            const auto word = words_.at(static_cast<std::size_t>(std::countr_zero(left)));
            if (text.starts_with(word) && accept(word)) {
                return true;
            }
        }
        return false;
    }

private:
    // a to z apart; what shares a slot with them fails starts_with.
    static constexpr std::size_t slot(char c) { return static_cast<unsigned char>(c) & 0x1FU; }

    std::array<std::string_view, N> words_;
    std::array<std::uint64_t, 32> by_first_{};
};

template <class... Word>
WordList(Word...) -> WordList<sizeof...(Word)>;

bool ascii_letter(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

// A letter, also one of a word in another alphabet (any byte past ASCII).
bool letter(char c) {
    return ascii_letter(c) || static_cast<unsigned char>(c) >= 0x80;
}

// What a name may hold: `delete_user`, `clean.ts`, `src/reset`.
bool part_of_name(char c) {
    return ascii_letter(c) || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '/' ||
           c == '-';
}

// May a word that asks start at text[at]? Not inside a name; "/cleanup" is one.
bool may_start(std::string_view text, std::size_t at) {
    return at == 0 || !part_of_name(text[at - 1]) || (at == 1 && text[0] == '/');
}

// Is `stem`, at text[at] where a word may start, a word that asks? Not `delete_user`, `clean.ts`:
// those are names.
bool a_word_at(std::string_view text, std::size_t at, std::string_view stem) {
    auto end = at + stem.size();
    while (end < text.size() && letter(text[end])) {
        ++end;
    }
    if ((stem == "rm" || stem == "undo" || stem == "drop") && end != at + stem.size()) {
        return false; // not "rmdir", "undocumented" or "dropdown"
    }
    const auto rest = text.substr(end);
    return rest.empty() || !(rest[0] == '_' || rest[0] == '(' ||
                             (rest[0] == '.' && rest.size() > 1 && part_of_name(rest[1])));
}

// The part of a request up to where the next one may start. One pass: a request can hold a pasted
// log of megabytes, with a part in every line.
std::string_view next_part(std::string_view& text) {
    static constexpr std::array<std::string_view, 14> kEnds{". ",
                                                            "? ",
                                                            "! ",
                                                            "; ",
                                                            ", ",
                                                            ": ",
                                                            "\n",
                                                            " - ",
                                                            "–",
                                                            "—",
                                                            " and ",
                                                            " then ",
                                                            " und ",
                                                            " but "};
    static constexpr auto kMayEnd = [] {
        std::array<bool, 256> out{};
        for (const auto end : kEnds) {
            out.at(static_cast<unsigned char>(end.front())) = true;
        }
        return out;
    }();
    for (std::size_t end = 0; end < text.size(); ++end) {
        if (!kMayEnd.at(static_cast<unsigned char>(text[end]))) {
            continue;
        }
        const auto rest = text.substr(end);
        const auto* const stop =
            std::ranges::find_if(kEnds, [rest](std::string_view s) { return rest.starts_with(s); });
        if (stop != kEnds.end()) {
            const auto part = text.substr(0, end);
            text.remove_prefix(end + stop->size());
            return part;
        }
    }
    return std::exchange(text, {});
}

// The two words before text[at]: "do not ever delete" is close enough, "the files that are not
// needed are to be deleted" is not.
std::string_view words_before(std::string_view text, std::size_t at) {
    auto from = at;
    for (int words = 0; from > 0 && words < 3; --from) {
        words += text[from - 1] == ' ' ? 1 : 0;
    }
    return text.substr(from, at - from);
}

// Does `part` start with one of `words`, whole?
template <std::size_t N>
bool opens_with(std::string_view part, const WordList<N>& words) {
    return words.starts(part, [part](std::string_view word) {
        return word.size() == part.size() || !letter(part[word.size()]);
    });
}

// Does `part` hold one of `words`, whole?
template <std::size_t N>
bool holds(std::string_view part, const WordList<N>& words) {
    for (std::size_t at = 0; at < part.size(); ++at) {
        if ((at == 0 || !letter(part[at - 1])) && opens_with(part.substr(at), words)) {
            return true;
        }
    }
    return false;
}

enum class Part : std::uint8_t {
    asks,    // for a removal
    forbids, // one: "don't delete notes.txt"
    other,
};

// Calls `visit(part, kind)` for each part of `words` (lower case), until it returns true.
template <class Visit>
bool each_part(std::string_view words, Visit visit) {
    static constexpr WordList kStems{
        "delet",   "remov",   "rm",      "clean",      "clear", "reset",   "revert", "restor",
        "discard", "undo",    "wipe",    "drop",       "purge", "erase",   "trash",  "prune",
        "get rid", "throw",   "nuke",    "start over", "lösch", "entfern", "räum",   "aufräum",
        "verwirf", "zurücks", "wegwerf", "rückgängig", "borra", "elimin",  "limpi",  "descart",
        "supprim", "efface",  "nettoi",  "annul",      "réinit"};
    // "What does reset do?" asks for an answer, "don't delete anything" for care.
    static constexpr WordList kAsking{"explain",
                                      "describe",
                                      "what does",
                                      "what is",
                                      "what do",
                                      "how do",
                                      "how does",
                                      "why",
                                      "who",
                                      "does"};
    static constexpr WordList kNot{"don't",
                                   "dont",
                                   "don’t",
                                   "do not",
                                   "never",
                                   "without",
                                   "not",
                                   "nicht",
                                   "ohne",
                                   "no",
                                   "sans",
                                   "sin"};
    // "Don't move, rename or delete them" forbids all three.
    static constexpr WordList kForbid{"don't",
                                      "dont",
                                      "don’t",
                                      "do not",
                                      "never",
                                      "please don't",
                                      "please do not",
                                      "please never"};
    static constexpr WordList kOr{"or", "oder"};
    // "Don't forget to delete it" asks for it.
    static constexpr WordList kGoAhead{
        "forget", "hesitate", "stop", "ask", "wait", "worry", "mind"};
    const auto text = lower(words);
    bool forbidding = false; // the part before was, and its list goes on
    for (std::string_view rest = text; !rest.empty();) {
        const auto from_here = rest;
        auto part = next_part(rest);
        const bool goes_on = from_here.substr(part.size()).starts_with(", ");
        part.remove_prefix(std::min(part.size(), part.find_first_not_of(" \t")));
        const bool forbidden = (opens_with(part, kForbid) && !holds(part, kGoAhead)) ||
                               (forbidding && holds(part, kOr));
        forbidding = (forbidden || forbidding) && goes_on;
        if (forbidden) {
            if (visit(part, Part::forbids)) {
                return true;
            }
            continue;
        }
        if (opens_with(part, kAsking)) {
            if (visit(part, Part::other)) {
                return true;
            }
            continue;
        }
        bool asks = false;
        for (std::size_t at = 0; at < part.size() && !asks; ++at) {
            asks = may_start(part, at) &&
                   kStems.starts(part.substr(at), [part, at](std::string_view stem) {
                       return a_word_at(part, at, stem) && !holds(words_before(part, at), kNot);
                   });
        }
        if (visit(part, asks ? Part::asks : Part::other)) {
            return true;
        }
    }
    return false;
}

// Calls `asked(part)` for each part of `words` that asks for a removal, until it returns true.
template <class Asked>
bool removal_parts(std::string_view words, Asked asked) {
    return each_part(words, [&asked](std::string_view part, Part kind) {
        return kind == Part::asks && asked(part);
    });
}

// Where a part that asks names what stays: "delete everything except notes.txt".
std::size_t exception_at(std::string_view part) {
    static constexpr WordList kExcept{
        " except ", " excluding ", " apart from ", " außer ", " ausser ", " sauf ", " excepto "};
    for (auto at = part.find(' '); at != part.npos; at = part.find(' ', at + 1)) {
        if (kExcept.starts(part.substr(at), [](std::string_view) { return true; })) {
            return at;
        }
    }
    return part.size();
}

// A part that asks for nothing but to keep something: "but keep notes.txt", "not calc.py".
bool spares(std::string_view part) {
    static constexpr WordList kKeep{"keep",
                                    "leave",
                                    "preserve",
                                    "spare",
                                    "not",
                                    "except",
                                    "excluding",
                                    "behalte",
                                    "behalt",
                                    "lass",
                                    "außer",
                                    "garde",
                                    "gardez",
                                    "sauf",
                                    "conserva",
                                    "excepto"};
    return holds(part, kKeep);
}

// A path or file name in the text: `calc.py`, `src/`, `out/old`.
bool names_a_path(std::string_view part) {
    for (std::size_t at = part.find_first_of("./"); at != part.npos;
         at = part.find_first_of("./", at + 1)) {
        const bool before = at > 0 && std::isalnum(static_cast<unsigned char>(part[at - 1])) != 0;
        const bool after =
            at + 1 < part.size() && std::isalnum(static_cast<unsigned char>(part[at + 1])) != 0;
        if (before && (after || part[at] == '/')) {
            return true;
        }
    }
    return false;
}

// What names the untracked files as a whole: "remove untracked files".
constexpr WordList kUntracked{"untracked", "unversioned", "nicht versioniert"};

// Does a part that asks name the uncommitted work, or the tree it is in, as a whole? One that
// names the untracked files asks for those alone, whatever else it says ("untracked files in this
// repo").
bool names_the_whole(std::string_view part) {
    static constexpr WordList kWhole{"changes",
                                     "uncommitted",
                                     "working tree",
                                     "work tree",
                                     "worktree",
                                     "the tree",
                                     "repo",
                                     "repository",
                                     "checkout",
                                     "everything",
                                     "all files",
                                     "edits",
                                     "modifications",
                                     "start over",
                                     "änderungen",
                                     "alles",
                                     "cambios",
                                     "local work",
                                     "my work"};
    // "Throw away my changes to calc.py" names what goes: calc.py, not the tree.
    part = part.substr(0, exception_at(part));
    return holds(part, kWhole) && !holds(part, kUntracked) && !names_a_path(part);
}

bool names_the_untracked(std::string_view part) {
    part = part.substr(0, exception_at(part));
    return holds(part, kUntracked) && !names_a_path(part);
}

} // namespace

bool asks_to_remove(std::string_view words) {
    return removal_parts(words, [](std::string_view) { return true; });
}

bool asks_to_remove_all(std::string_view words) {
    return removal_parts(words, names_the_whole);
}

bool asks_to_remove_untracked(std::string_view words) {
    return removal_parts(words, names_the_untracked);
}

bool names(std::string_view words, std::string_view file) {
    if (file.ends_with('/')) {
        file.remove_suffix(1);
    }
    const auto text = lower(words);
    const auto wanted = lower(file);
    const auto at_word = [&text](std::string_view name) {
        // A short bare name ("a", "src") is a word of any sentence: only a name with a dot or a
        // slash, or of four letters or more, is taken as named.
        if (name.size() < 4 && !name.contains('.')) {
            return false;
        }
        for (auto at = text.find(name); at != text.npos; at = text.find(name, at + 1)) {
            const auto end = at + name.size();
            const bool open =
                at == 0 || !(std::isalnum(static_cast<unsigned char>(text[at - 1])) != 0 ||
                             std::string_view("_.-").contains(text[at - 1]));
            const bool closed =
                end == text.size() || !(std::isalnum(static_cast<unsigned char>(text[end])) != 0 ||
                                        text[end] == '_' || text[end] == '-');
            if (open && closed) {
                return true;
            }
        }
        return false;
    };
    if (at_word(wanted)) {
        return true;
    }
    // Its name, or a directory it is in.
    for (std::string_view rest = wanted; !rest.empty();) {
        const auto slash = rest.find('/');
        if (at_word(rest.substr(0, slash))) {
            return true;
        }
        rest = slash == std::string_view::npos ? std::string_view() : rest.substr(slash + 1);
    }
    return false;
}

RemovalAsked::Asked RemovalAsked::read(std::string_view words) {
    // Kept for the names in it, copied into every bash call's view: a pasted log of megabytes is
    // cut. A name past the cut is not seen, and its file is refused, never lost.
    constexpr std::size_t kKept = std::size_t{16} * 1024;
    const bool asks = asks_to_remove(words);
    Asked out{.merge = merge_words(words)};
    const auto add = [](std::string& to, std::string_view part) {
        if (!part.empty() && to.size() < kKept) {
            to.append(part.substr(0, kKept - to.size())).push_back('\n');
        }
    };
    // Only the parts that may ask name what goes: "Remove temp.txt, but keep notes.txt" lets
    // temp.txt go, and keeps notes.txt even when all of it is asked for. A line that only keeps
    // ("keep notes.txt", "don't delete calc.py") keeps, whatever other lines ask.
    each_part(words, [&](std::string_view part, Part kind) {
        if (kind == Part::forbids || (kind == Part::other && spares(part))) {
            add(out.spared, part);
        } else if (asks) {
            const auto except = exception_at(part);
            add(out.words, part.substr(0, except));
            add(out.spared, part.substr(std::min(except, part.size())));
            out.all = out.all || (kind == Part::asks && names_the_whole(part));
            out.untracked = out.untracked || (kind == Part::asks && names_the_untracked(part));
        }
        return false;
    });
    return out;
}

void RemovalAsked::begin(std::string_view goal, std::size_t unread) {
    goal_ = read(goal);
    const auto done = lines_.size() - std::min(lines_.size(), unread);
    lines_.erase(lines_.begin(), lines_.begin() + static_cast<std::ptrdiff_t>(done));
}

void RemovalAsked::typed(std::string_view line) {
    lines_.push_back(read(line));
}

void RemovalAsked::recalled() {
    if (!lines_.empty()) {
        lines_.pop_back();
    }
}

bool RemovalAsked::any() const {
    return !goal_.words.empty() ||
           std::ranges::any_of(lines_, [](const Asked& a) { return !a.words.empty(); });
}

std::shared_ptr<const UserWork>
RemovalAsked::applied_to(std::shared_ptr<const UserWork> work) const {
    if (work == nullptr || !any()) {
        return work;
    }
    auto waived = std::make_shared<UserWork>(*work);
    const auto add = [&waived](const Asked& a) {
        if (!a.words.empty()) {
            waived->asked.push_back(a.words);
            waived->asked_all = waived->asked_all || a.all;
            waived->asked_untracked = waived->asked_untracked || a.untracked;
        }
        if (!a.spared.empty()) {
            waived->spared.push_back(a.spared);
        }
    };
    add(goal_);
    std::ranges::for_each(lines_, add);
    return waived;
}

std::optional<MergeAsked> RemovalAsked::merge_past(std::int64_t pr) const {
    std::optional<MergeAsked> out;
    const auto hear = [&out, pr](const Asked& line) {
        if (line.merge.forbids) {
            out.reset();
        }
        for (const auto& asked : line.merge.asked) {
            if (!asked.prs.empty() && !std::ranges::contains(asked.prs, pr)) {
                continue;
            }
            const bool checks = asked.checks || (out && out->checks);
            const bool reviews = asked.reviews || (out && out->reviews);
            out = asked;
            out->checks = checks;
            out->reviews = reviews;
        }
    };
    hear(goal_);
    std::ranges::for_each(lines_, hear);
    return out;
}

const UserFile* UserWork::find(std::string_view path) const {
    const auto at = [this](std::string_view wanted) -> const UserFile* {
        const auto it = std::ranges::lower_bound(files, wanted, {}, &UserFile::path);
        return it != files.end() && it->path == wanted ? &*it : nullptr;
    };
    if (const auto* file = at(path)) {
        return file;
    }
    for (auto slash = path.find('/'); slash != std::string_view::npos;
         slash = path.find('/', slash + 1)) {
        if (const auto* dir = at(path.substr(0, slash + 1))) {
            return dir;
        }
    }
    return nullptr;
}

std::vector<std::string> lost_with(const UserWork& work,
                                   const fs::path& dir,
                                   const fs::path& word,
                                   Glob glob,
                                   bool untracked_only,
                                   std::size_t most) {
    std::vector<std::string> out;
    const int flags = glob == Glob::shell ? FNM_PATHNAME | FNM_PERIOD : 0;
    // A name may hold a glob's characters and be meant as it is.
    for (const bool globs : {true, false}) {
        const auto target = resolve(dir, word, globs);
        if (!work.incomplete.empty()) {
            const bool here = in(target.literal, work.root) || in(work.root, target.literal);
            if (here && (!target.pattern.empty() || is_there(target.literal))) {
                return {word.empty() ? work.root.string() : word.string()};
            }
            continue;
        }
        const bool none =
            target.pattern.empty()
                ? !is_there(target.literal)
                : glob == Glob::shell && globbed(target.pattern, target.literal).size() == 1;
        if (none) {
            continue; // also in a directory that is the user's as a whole
        }
        for (const auto& file : work.files) {
            const auto path = work.root / bare(file);
            const bool named = (file.untracked || !untracked_only) &&
                               (matches(target, path, flags) ||
                                (glob == Glob::pathspec && file.path.ends_with('/') &&
                                 reaches_into(target, path)));
            if (named && is_there(path) && !std::ranges::contains(out, file.path)) {
                out.push_back(file.path);
                if (out.size() == most) {
                    return out;
                }
            }
        }
    }
    return out;
}

} // namespace lol::guards
