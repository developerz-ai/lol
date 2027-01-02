// edit (contracts § 3): edits[] of old → new, matched against the ORIGINAL file, non-overlapping,
// all or nothing. Exact first, then the looser rungs of the ladder; line endings, BOM and the
// trailing newline kept; a miss returns the nearest numbered lines or "already applied". A file
// over 5 MiB takes exact matches, found through a mapped view and written as splices. `paths`,
// `regex` or `dry_run` select the replace mode (decision 013): every match in every file of a
// glob, literal or regex, staged and renamed in together or not at all.

#include "lol/config/scrub.hpp"
#include "lol/simd/simd.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/charset.hpp"
#include "lol/tools/edit_match.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/index_git.hpp"
#include "lol/tools/keys.hpp"
#include "lol/tools/near.hpp"
#include "lol/tools/regex_guard.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/state.hpp"
#include "lol/tools/walk.hpp"
#include "lol/tools/workers.hpp"

#include <boost/regex.hpp>

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <deque>
#include <expected>
#include <format>
#include <functional>
#include <iterator>
#include <memory>
#include <numeric>
#include <optional>
#include <ranges>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace lol::tools {

namespace {

struct Planned {
    std::size_t edit = 0; // 1-based index in edits[]
    edit::Span span;      // in the normalised text
    // One copy per edit, shared by all its spans: all:true over many matches must not copy the
    // replacement once per match.
    std::shared_ptr<const std::string> replacement;
};

constexpr std::size_t kShownLocations = 10;
constexpr std::size_t kLookedThrough = 64; // files searched for an `old` that is not in its own

// One file's match plan is held in RAM until it is staged: past these it is refused, and the error
// says what to use instead. Equal replacements are stored once, so the text cap only binds a plan
// of distinct ones.
constexpr std::size_t kMaxMatches = 1'000'000;
constexpr std::size_t kMaxPlanBytes = 64UZ * 1024 * 1024; // 12x a 5 MiB file regex mode reads

std::string too_many(std::string_view what) {
    return std::format("{}: more than {} matches, or over {} MiB of replacement text, in one file: "
                       "a rewrite this size is a byte-level job (bash: `sed -i`, `perl -pi`), or "
                       "make old more specific",
                       what,
                       kMaxMatches,
                       kMaxPlanBytes / (1024UZ * 1024));
}

// The replacements of one edit's spans where the rung rewrites `new` per match (re-indented, or
// the file's own quotes kept): one copy per distinct matched text. all:true over a million equal
// matches holds one. `bytes` is the whole file plan's count, every edit's: past kMaxPlanBytes the
// plan is refused.
class SharedReplacements {
public:
    explicit SharedReplacements(std::size_t& bytes) : bytes_(&bytes) {}

    template <typename Make>
    std::expected<std::shared_ptr<const std::string>, std::string>
    get(std::string_view matched, std::size_t edit, Make&& make) {
        if (const auto it = by_match_.find(matched); it != by_match_.end()) {
            return it->second;
        }
        auto made = std::forward<Make>(make)();
        if (!made) {
            return std::unexpected(std::move(made.error()));
        }
        *bytes_ += made->size();
        if (*bytes_ > kMaxPlanBytes) {
            return std::unexpected(too_many(std::format("edit {}", edit)));
        }
        auto shared = std::make_shared<const std::string>(std::move(*made));
        by_match_.emplace(matched, shared);
        return shared;
    }

private:
    std::unordered_map<std::string_view, std::shared_ptr<const std::string>> by_match_;
    std::size_t* bytes_;
};

// "3, 7, 19 and 41 more": line numbers of the first spans, in one forward scan.
std::string locations(std::string_view text, const std::vector<edit::Span>& spans) {
    std::string out;
    std::size_t line = 1;
    std::size_t at = 0;
    for (std::size_t i = 0; i < spans.size() && i < kShownLocations; ++i) {
        line += static_cast<std::size_t>(
            std::count(text.begin() + static_cast<std::ptrdiff_t>(at),
                       text.begin() + static_cast<std::ptrdiff_t>(spans[i].begin),
                       '\n'));
        at = spans[i].begin;
        out += std::format("{}{}", out.empty() ? "" : ", ", line);
    }
    if (spans.size() > kShownLocations) {
        out += std::format(" and {} more", spans.size() - kShownLocations);
    }
    return out;
}

// The lines of a loose match that `old` does not have as they are, for a refusal: with them the
// next `old` is exact.
std::string differing_lines(std::string_view text, edit::Span sp, std::string_view old) {
    constexpr std::size_t kShown = 12;
    std::string out = "These lines are different in the file, copy them exactly:";
    std::size_t differing = 0;
    auto line = edit::line_of(text, sp.begin);
    std::size_t from = 0; // in old
    for (std::size_t at = sp.begin; at < sp.end; ++line) {
        const auto end = std::min(text.find('\n', at), sp.end);
        const auto old_end = std::min(old.find('\n', from), old.size());
        const auto have = text.substr(at, end - at);
        if (have != old.substr(from, old_end - from) && ++differing <= kShown) {
            out += std::format("\n{}: {}", line, have);
        }
        at = end + 1;
        from = std::min(old_end + 1, old.size());
    }
    return differing > kShown ? std::format("{}\n… and {} more", out, differing - kShown) : out;
}

struct Spec {
    std::string old;
    std::string replacement;
    bool all = false;
    bool foreign = false; // `old` has a character the file's encoding lacks, and is UTF-8 still
};

std::expected<std::vector<Spec>, std::string> specs_of(const Args& args) {
    std::vector<Spec> out;
    for (const auto& e : args.at("edits").as_array()) {
        const auto& o = e.as_object();
        Spec s{.old = std::string(o.at("old").as_string()),
               .replacement = std::string(o.at("new").as_string()),
               .all = o.contains("all") && o.at("all").as_bool()};
        // Match on LF text: a CRLF `old` from the model would never match the normalised file.
        s.old = edit::with_endings(s.old, false);
        s.replacement = edit::with_endings(s.replacement, false);
        out.push_back(std::move(s));
    }
    if (out.empty()) {
        return std::unexpected(std::string("edits is empty"));
    }
    return out;
}

// Why `text`, the `new` of an edit, does not go into the file at `path`.
std::string
does_not_fit(std::string_view text, const std::filesystem::path& path, Charset charset) {
    const auto character = not_in_charset(text, charset);
    if (character == "\uFFFD") { // how a byte that is no character is shown
        return std::format(
            "\uFFFD in new stands for a byte of {}, which is no UTF-8; leave what it "
            "stands in out of old and new. Nothing was changed",
            path.string());
    }
    return std::format(
        "new has {}, and {} is no UTF-8 but {}: written there, it would be valid in "
        "neither. Nothing was changed. Write it in ASCII, or convert the file first: "
        "`iconv -f <its encoding> -t UTF-8`",
        character,
        path.string(),
        to_string(charset));
}

// `specs` with their text as the file at `path` has it. What was written that way goes into
// `notes`.
std::expected<std::vector<Spec>, std::string> as_in_file(std::vector<Spec> specs,
                                                         Charset charset,
                                                         const std::filesystem::path& path,
                                                         std::vector<std::string>& notes) {
    bool changed = false;
    for (std::size_t i = 0; i < specs.size() && charset != Charset::utf8; ++i) {
        auto& s = specs[i];
        auto with = in_charset(s.replacement, charset);
        if (!with) {
            return std::unexpected(
                std::format("edit {}: {}", i + 1, does_not_fit(s.replacement, path, charset)));
        }
        changed = changed || *with != s.replacement;
        s.replacement = std::move(*with);
        if (auto old = in_charset(s.old, charset)) {
            s.old = std::move(*old);
        } else {
            s.foreign = true;
        }
    }
    if (changed) {
        notes.push_back(std::format("the file is {}, and new went in as that", to_string(charset)));
    }
    return specs;
}

// Whether an edit has more than ASCII in it: only then does the encoding of the file matter.
bool past_ascii(std::span<const Spec> specs) {
    return std::ranges::any_of(specs, [](const Spec& s) {
        return !search::is_ascii(s.old) || !search::is_ascii(s.replacement);
    });
}

// What the agent knows of the bytes an edit is planned on.
struct Basis {
    bool known =
        false; // it read or wrote exactly these: the whole ladder; else a unique exact match
    bool whole = false; // FileState::Seen::whole after the edit
    std::string why;    // not known: why, for a refusal and for the note on a success
};

Basis basis_of(const std::filesystem::path& path,
               const std::optional<FileState::Seen>& seen,
               std::uint64_t hash_now) {
    if (!seen) {
        return Basis{.why = "you have not read it; read it first"};
    }
    if (auto current = fresh(path, *seen, hash_now); !current) {
        return Basis{.why = std::move(current.error())};
    }
    return Basis{.known = true, .whole = seen->whole, .why = {}};
}

// An edit whose `new` is its `old` is left out and said: refused, it took the good ones of its call
// down with it, and the model wrote the whole file instead.
std::string no_op(std::size_t n) {
    return std::format("edit {} changes nothing (old and new are identical): skipped", n);
}

constexpr std::string_view kAllNoOps = "every edit has identical old and new: nothing to change";
constexpr std::string_view kNoByte =
    "no edit changes a byte: the file is as new has it already, or what new leaves out of old is "
    "not in it; nothing to change";

// The file, of those the agent has seen, that holds an `old` this one does not; empty: none.
using Elsewhere = std::function<std::string(std::string_view old)>;

// Where an edit's `old` is in the file, and the pair as it was meant.
struct Located {
    std::optional<edit::Match> match; // nullopt: nowhere
    std::string old;
    std::string replacement;
    bool from_line_start = false; // `old` stood behind a line number: only there does it count
    std::string note{};           // how it was read, when not as it was sent
};

// A character that the file's encoding lacks is not in the file: an `old` with one may stand for
// ASCII (its curly quotes for straight ones), and never for the bytes that UTF-8 has for it, which
// are other characters there.
void drop_raw(std::optional<edit::Match>& match, std::string_view text, bool foreign) {
    if (match && foreign) {
        std::erase_if(match->spans, [text](const edit::Span& at) {
            return !search::is_ascii(text.substr(at.begin, at.end - at.begin));
        });
        if (match->spans.empty()) {
            match.reset();
        }
    }
}

std::expected<Located, std::string>
locate(std::string_view text, const Spec& s, std::size_t n, const config::Scrubber* keys) {
    const auto find = [&](std::string_view old) {
        auto match = edit::find(text, old);
        drop_raw(match, text, s.foreign);
        return match;
    };
    Located out{.match = find(s.old), .old = s.old, .replacement = s.replacement};
    if (out.match) {
        return out;
    }
    // Some models send XML-escaped arguments (&lt; &#10;): retry unescaped.
    if (auto unescaped = edit::xml_unescape(s.old)) {
        if (auto match = find(*unescaped)) {
            return Located{.match = std::move(match),
                           .old = std::move(*unescaped),
                           .replacement = edit::xml_unescape(s.replacement).value_or(s.replacement),
                           .note = std::format("edit {}: matched after XML-unescaping", n)};
        }
    }
    // Copied with the line numbers read and grep show.
    auto found = edit::find_unnumbered(text, s.old, s.replacement, keys);
    if (!found) {
        return std::unexpected(std::format("edit {}: {}", n, found.error()));
    }
    if (std::optional<edit::Unnumbered>& bare = *found) {
        std::optional match(std::move(bare->match));
        drop_raw(match, text, s.foreign);
        if (!match) {
            return out;
        }
        return Located{.match = std::move(match),
                       .old = std::move(bare->old),
                       .replacement = std::move(bare->replacement),
                       .from_line_start = true,
                       .note = std::format("edit {}: matched without its line numbers", n)};
    }
    return out;
}

// How much of a file is searched for keys at once behind the place of an edit.
constexpr std::size_t kKeysAhead = 256UZ * 1024;

// Why `old`, which is not in the file, may not be: a mark of the scrubber in it, where the file has
// a key. Empty: another reason. No line of the file is quoted, as it may be one of the key's.
std::expected<std::string, std::string>
why_missed(Keys& keys, std::string_view old, std::size_t n) {
    const auto mark = config::mark_in(old);
    if (mark.empty()) {
        return std::string();
    }
    const auto key = keys.next(0, Keys::kEnd);
    if (!key) {
        return std::unexpected(key.error());
    }
    return *key ? std::format(
                      "edit {}: old is not in the file. {} in it may stand for a key that is: "
                      "leave such lines out of old",
                      n,
                      mark)
                : std::string();
}

// An error where an edit would put a mark of the scrubber in the place of a key: what replaces the
// `size` bytes of the file at `at` has one (`mark`, empty: none), and a key has a byte there.
std::expected<void, std::string>
keeps_key(Keys& keys, std::uint64_t at, std::size_t size, std::string_view mark) {
    if (mark.empty()) {
        return {};
    }
    const auto key = keys.next(at, at + size);
    if (!key) {
        return std::unexpected(key.error());
    }
    if (*key) {
        return std::unexpected(
            std::format("{} in new stands for a key, and old takes in a key of the file; nothing "
                        "was changed: narrow the edit so that it leaves the key's line alone",
                        mark));
    }
    return {};
}

// The spans and replacements of edit `n`. `plan_bytes`: every replacement held so far, one budget
// per file.
std::expected<std::vector<Planned>, std::string> plan_one(std::string_view text,
                                                          const Spec& s,
                                                          std::size_t n,
                                                          const Basis& basis,
                                                          const Elsewhere& elsewhere,
                                                          const config::Scrubber* keys,
                                                          Keys& file_keys,
                                                          std::size_t& plan_bytes,
                                                          std::vector<std::string>& notes) {
    std::vector<Planned> planned;
    if (s.old.empty()) {
        return std::unexpected(std::format("edit {}: old is empty; use write to create a file", n));
    }
    if (const auto line = edit::omission_placeholder(s.replacement);
        line != 0 && edit::omission_placeholder(s.old) == 0) {
        return std::unexpected(std::format(
            "edit {}: line {} of new is an omission placeholder (\"... rest of code\") and would "
            "take the place of the code; write out what stands there, or edit only the lines that "
            "change",
            n,
            line));
    }
    auto there = locate(text, s, n, keys);
    if (!there) {
        return std::unexpected(std::move(there.error()));
    }
    if (!there->match) {
        auto why = why_missed(file_keys, s.old, n);
        if (!why || !why->empty()) {
            return std::unexpected(std::move(why ? *why : why.error()));
        }
        return std::unexpected(std::format(
            "edit {}: {}", n, edit::miss_hint(text, s.old, s.replacement, elsewhere(s.old), keys)));
    }
    const auto match = std::move(there->match);
    const auto old = std::move(there->old);
    auto replacement = std::move(there->replacement);
    if (!there->note.empty()) {
        notes.push_back(std::move(there->note));
    }
    if (old == replacement) { // once unescaped or without line numbers
        notes.push_back(no_op(n));
        return planned;
    }
    if (match->spans.size() > 1 && !s.all) {
        return std::unexpected(std::format("edit {}: old matches {} places (lines {}); add "
                                           "surrounding lines to make it unique, "
                                           "or set all:true",
                                           n,
                                           match->spans.size(),
                                           locations(text, match->spans)));
    }
    // The matcher skips past each exact hit, so `ana` in `banana` reports one span; a second
    // occurrence overlapping it still makes `old` ambiguous.
    // The same holds on a looser rung: search again just past the first hit, at any rung no
    // looser than the one that matched.
    if (match->spans.size() == 1 && (!s.all || !basis.known)) {
        const auto first = match->spans.front().begin;
        std::optional<std::size_t> again;
        const auto counts = [&](std::size_t at) {
            return !there->from_line_start || edit::starts_line(text, at);
        };
        if (match->rung == edit::Rung::exact) {
            for (auto at = text.find(old, first + 1); at != std::string_view::npos && !again;
                 at = text.find(old, at + 1)) {
                again = counts(at) ? std::optional(at) : std::nullopt;
            }
        } else {
            // whole-line rungs match from a line start: the next one after the first hit
            const auto nl = text.find('\n', first);
            const auto from = match->rung == edit::Rung::typographic ? first + 1
                              : nl == std::string_view::npos         ? text.size()
                                                                     : nl + 1;
            if (auto m = edit::find(text.substr(from), old); m && m->rung <= match->rung) {
                // One that ends where the first does is the first, without what nobody sees before
                // it.
                const auto next = std::ranges::find_if(m->spans, [&](const edit::Span& hit) {
                    return counts(from + hit.begin) && from + hit.end != match->spans.front().end;
                });
                if (next != m->spans.end()) {
                    again = from + next->begin;
                }
            }
        }
        if (again) {
            return std::unexpected(std::format(
                "edit {}: old matches overlapping places (lines {}, {}); add surrounding "
                "lines to make it unique",
                n,
                edit::line_of(text, first),
                edit::line_of(text, *again)));
        }
    }
    if (!basis.known && (match->rung != edit::Rung::exact || match->spans.size() > 1)) {
        return std::unexpected(std::format(
            "edit {}: only a unique exact match may edit this file: {}. {}",
            n,
            std::string_view(basis.why).substr(0, basis.why.rfind("; read it")),
            match->spans.size() > 1
                ? std::format("Read it: old matches at lines {}", locations(text, match->spans))
                : differing_lines(text, match->spans.front(), old)));
    }
    // A whole-line match of the last line stands for `old` though the file ends without its line
    // break: it still does after the edit.
    const auto placed = [&](edit::Span sp, std::shared_ptr<const std::string> with) {
        if (old.ends_with('\n') && with->ends_with('\n') && sp.end == text.size() &&
            !text.ends_with('\n')) {
            with = std::make_shared<const std::string>(with->substr(0, with->size() - 1));
        }
        return Planned{.edit = n, .span = sp, .replacement = std::move(with)};
    };
    if (match->rung == edit::Rung::whitespace || match->rung == edit::Rung::trailing_ws) {
        // `new` takes the file's indentation where `old` was written at another depth, and the
        // file's own blanks where it changes nothing.
        std::string_view shifted;
        std::string_view own;
        SharedReplacements shared(plan_bytes);
        for (const auto& sp : match->spans) {
            const auto matched = text.substr(sp.begin, sp.end - sp.begin);
            const auto refused = [&](std::string_view why) {
                return std::unexpected(
                    std::format("edit {}: old matches lines {}-{} only with {}; nothing was "
                                "changed. {}",
                                n,
                                edit::line_of(text, sp.begin),
                                edit::line_of(text, sp.end == sp.begin ? sp.end : sp.end - 1),
                                why,
                                differing_lines(text, sp, old)));
            };
            auto with = shared.get(matched, n, [&]() -> std::expected<std::string, std::string> {
                const auto as_file = match->rung == edit::Rung::whitespace
                                         ? edit::reindent(matched, old, replacement)
                                         : std::optional(replacement);
                if (!as_file) {
                    return refused("indentation ignored, and the file indents them differently in "
                                   "no uniform way");
                }
                auto kept = edit::keep_blanks(matched, old, replacement, *as_file);
                if (!kept) {
                    return refused("blanks ignored, and new repeats some that the file has "
                                   "otherwise inside a line");
                }
                if (*as_file != replacement) {
                    shifted = "; new re-indented as the file is";
                }
                if (*kept != *as_file) {
                    own = "; the file's own blanks were kept around the change";
                }
                return std::move(*kept);
            });
            if (!with) {
                return std::unexpected(std::move(with.error()));
            }
            planned.push_back(placed(sp, std::move(*with)));
        }
        notes.push_back(
            std::format("edit {} matched {}{}{}", n, edit::to_string(match->rung), shifted, own));
        return planned;
    }
    if (match->rung == edit::Rung::typographic) {
        SharedReplacements shared(plan_bytes);
        for (const auto& sp : match->spans) {
            const auto matched = text.substr(sp.begin, sp.end - sp.begin);
            auto with = shared.get(matched, n, [&]() -> std::expected<std::string, std::string> {
                return edit::keep_typography(matched, old, replacement);
            });
            if (!with) {
                return std::unexpected(std::move(with.error()));
            }
            planned.push_back({.edit = n, .span = sp, .replacement = std::move(*with)});
        }
        notes.push_back(std::format("edit {} matched {}; the file's own quotes and dashes "
                                    "were kept around the change",
                                    n,
                                    edit::to_string(match->rung)));
        return planned;
    }
    plan_bytes += replacement.size();
    if (plan_bytes > kMaxPlanBytes) {
        return std::unexpected(too_many(std::format("edit {}", n)));
    }
    const auto shared = std::make_shared<const std::string>(std::move(replacement));
    for (const auto& sp : match->spans) {
        planned.push_back(placed(sp, shared));
    }
    return planned;
}

// What became of an edit whose `old` an earlier one of the call writes.
struct Fold {
    bool done = false;     // it changed that edit's `new`
    std::string refused{}; // why nobody can say what it means
};

// An `old` that only an earlier edit of the call writes means the file as that edit leaves it: it
// changes that edit's `new` and is done.
std::vector<Fold> fold_into_earlier(std::string_view text,
                                    std::span<Spec> specs,
                                    const config::Scrubber* keys,
                                    std::vector<std::string>& notes) {
    constexpr std::size_t kShownText = 200;
    std::vector<Fold> folds(specs.size());
    for (std::size_t i = 1; i < specs.size(); ++i) {
        const auto& old = specs[i].old;
        // What an earlier one writes is in the file's encoding by now: one it lacks is not in
        // there.
        if (old.empty() || specs[i].foreign || simd::find_literal(text, old) != simd::kNpos) {
            continue;
        }
        const auto earlier = specs.first(i);
        const auto writes_it = [&](const Spec& s) { return s.replacement.contains(old); };
        const auto host = std::ranges::find_if(earlier, writes_it);
        if (host == earlier.end() || std::any_of(host + 1, earlier.end(), writes_it) ||
            host->replacement.find(old) != host->replacement.rfind(old)) {
            continue; // in no `new`, or in more than one place
        }
        const auto writer = std::distance(earlier.begin(), host) + 1;
        const auto there = locate(text, specs[i], i + 1, keys);
        if (!there) {
            continue; // refused for what it is, by plan_one
        }
        if (there->match) {
            const auto at = there->match->spans.front();
            const auto line = text.substr(at.begin, text.find('\n', at.begin) - at.begin);
            folds[i].refused = std::format(
                "edit {0}: old is in what edit {1} writes, and in the file in another way, line "
                "{2}: {3}\nNothing says which is meant: put the change into edit {1}'s new, or "
                "copy old as the file has it",
                i + 1,
                writer,
                edit::line_of(text, at.begin),
                config::first_bytes(line, kShownText, keys));
            continue;
        }
        if (host->all && !specs[i].all) {
            folds[i].refused = std::format(
                "edit {0}: old is only in what edit {1} writes, in every place that matches; set "
                "all:true here too, or write it into edit {1}'s new",
                i + 1,
                writer);
            continue;
        }
        host->replacement.replace(host->replacement.find(old), old.size(), specs[i].replacement);
        folds[i].done = true;
        notes.push_back(std::format("edit {} changed what edit {} writes", i + 1, writer));
    }
    return folds;
}

// Every edit's plan in file order, or why none is applied: each failing edit with its own hint, so
// one more call can fix them all.
std::expected<std::vector<Planned>, std::string> plan(const edit::Normalized& norm,
                                                      std::string_view bytes,
                                                      std::span<const Spec> sent,
                                                      const Basis& basis,
                                                      const Elsewhere& elsewhere,
                                                      const config::Scrubber* keys,
                                                      std::vector<std::string>& notes) {
    const std::string_view text = norm.text();
    std::vector<Spec> specs(sent.begin(), sent.end());
    const auto folds = fold_into_earlier(text, specs, keys, notes);
    constexpr std::size_t kMaxWhy = 4UZ * 1024; // past it an edit is named without its hint
    std::vector<Planned> planned;
    Keys file_keys(bytes, keys, kKeysAhead); // of the file as it is: its line ends, too
    std::size_t plan_bytes = 0;
    std::size_t failed = 0;
    std::string why;
    std::string unshown;
    bool no_byte = false; // an edit matched and would have left the file as it is
    for (std::size_t i = 0; i < specs.size(); ++i) {
        if (folds[i].done) {
            continue;
        }
        if (specs[i].old == specs[i].replacement && !specs[i].old.empty()) {
            notes.push_back(no_op(i + 1));
            continue;
        }
        const auto told = notes.size();
        auto one =
            folds[i].refused.empty()
                ? plan_one(
                      text, specs[i], i + 1, basis, elsewhere, keys, file_keys, plan_bytes, notes)
                : std::unexpected(folds[i].refused);
        // That of each distinct replacement, which may go to a million places.
        std::unordered_map<const std::string*, std::string_view> marks;
        for (std::size_t k = 0; one && k < one->size(); ++k) {
            const auto& p = one->at(k);
            const auto [mark, is_new] = marks.try_emplace(p.replacement.get());
            if (is_new) {
                mark->second = config::mark_in(*p.replacement);
            }
            if (mark->second.empty()) {
                continue;
            }
            const auto begin = norm.raw_offset(p.span.begin);
            const auto size = norm.raw_offset(p.span.end) - begin;
            if (auto kept = keeps_key(file_keys, begin, size, mark->second); !kept) {
                one = std::unexpected(std::format("edit {}: {}", i + 1, kept.error()));
            }
        }
        if (one) {
            const auto as_it_is = [text](const Planned& p) {
                return *p.replacement == text.substr(p.span.begin, p.span.end - p.span.begin);
            };
            if (std::erase_if(*one, as_it_is) > 0 && one->empty()) {
                notes.resize(told); // how it matched says nothing of an edit that does nothing
                notes.push_back(std::format("edit {} changes nothing (the file is as new has it, "
                                            "or lacks what new leaves out): skipped",
                                            i + 1));
                no_byte = true;
            }
            planned.insert(planned.end(),
                           std::make_move_iterator(one->begin()),
                           std::make_move_iterator(one->end()));
            continue;
        }
        if (++failed == 1 || why.size() + one.error().size() <= kMaxWhy) {
            why += (why.empty() ? "" : "\n") + one.error();
        } else {
            unshown += std::format("{}{}", unshown.empty() ? "" : ", ", i + 1);
        }
    }
    if (failed > 0 && specs.size() == 1) {
        return std::unexpected(std::move(why));
    }
    if (failed > 0) {
        return std::unexpected(std::format(
            "{} of {} edits failed, so none was applied; send all of them again with these "
            "fixed:\n{}{}",
            failed,
            specs.size(),
            why,
            unshown.empty() ? "" : std::format("\nedits that failed too: {}", unshown)));
    }
    if (planned.empty()) {
        return std::unexpected(std::string(no_byte ? kNoByte : kAllNoOps));
    }
    std::ranges::sort(planned, {}, [](const Planned& p) { return p.span.begin; });
    // The same edit sent twice is that edit.
    const auto again = std::ranges::unique(planned, [](const Planned& a, const Planned& b) {
        return a.span.begin == b.span.begin && a.span.end == b.span.end &&
               *a.replacement == *b.replacement;
    });
    planned.erase(again.begin(), again.end());
    for (std::size_t i = 1; i < planned.size(); ++i) {
        if (planned[i].span.begin < planned[i - 1].span.end) {
            return std::unexpected(
                std::format("edits {} and {} overlap (line {}); merge them into one edit",
                            planned[i - 1].edit,
                            planned[i].edit,
                            edit::line_of(text, planned[i].span.begin)));
        }
    }
    return planned;
}

// The near path when the model mistyped one, else how to create the file.
std::string does_not_exist(const std::filesystem::path& path, const std::filesystem::path& cwd) {
    if (const auto near = nearest_path(path, cwd)) {
        return std::format("{} does not exist; did you mean {}? (to create it, use write)",
                           path.string(),
                           near->string());
    }
    return std::format("{} does not exist; use write to create it", path.string());
}

// A splice and the 1-based edit it came from, so an overlap can name both edits.
struct Tagged {
    Splice splice;
    std::size_t edit = 0;
};

struct Overlap {
    std::size_t first = 0;
    std::size_t second = 0;
    std::uint64_t at = 0; // where the second begins
};

// The splices in file order, or the first two that overlap.
std::expected<std::vector<Splice>, Overlap> ordered(std::vector<Tagged> tagged) {
    std::ranges::sort(tagged, {}, [](const Tagged& t) { return t.splice.begin; });
    std::vector<Splice> out;
    out.reserve(tagged.size());
    for (std::size_t i = 0; i < tagged.size(); ++i) {
        if (i > 0 && tagged[i].splice.begin < tagged[i - 1].splice.end) {
            return std::unexpected(Overlap{.first = tagged[i - 1].edit,
                                           .second = tagged[i].edit,
                                           .at = tagged[i].splice.begin});
        }
        out.push_back(tagged[i].splice);
    }
    return out;
}

// A file over kInMemoryEditBytes, mapped: its conventions from its head, and what the agent knows
// of it.
struct BigText {
    MappedFile file;
    bool binary = false;
    bool crlf = false;
    Basis basis{};
};

std::expected<BigText, std::string> open_big(const std::filesystem::path& path,
                                             const std::optional<FileState::Seen>& seen) {
    constexpr std::size_t kHead = 64UZ * 1024;
    auto file = MappedFile::open(path);
    if (!file) {
        return std::unexpected(file.error());
    }
    auto head = head_of(*file, kHead);
    if (!head) {
        return std::unexpected(head.error());
    }
    if (looks_binary(*head)) {
        return BigText{.file = std::move(*file), .binary = true, .crlf = false};
    }
    std::uint64_t hash = 0;
    if (seen) {
        auto index = line_index(*file);
        if (!index) {
            return std::unexpected(index.error());
        }
        hash = (*index)->hash;
    }
    return BigText{.file = std::move(*file),
                   .binary = false,
                   .crlf = edit::conventions_of(*head).crlf,
                   .basis = basis_of(path, seen, hash)};
}

std::expected<Charset, std::string> charset_of(const MappedFile& file) {
    CharsetScan scan;
    const auto read = file.scan(
        0, file.size(), [&scan](std::string_view window, std::uint64_t) { scan.feed(window); });
    if (!read) {
        return std::unexpected(read.error());
    }
    return scan.result();
}

Charset charset_of(std::string_view bytes) {
    CharsetScan scan;
    scan.feed(bytes);
    return scan.result();
}

// The replacement of one regex match, given its groups (0: the whole match): `$N` and `${N}` a
// group the regex has, `$&` the whole match, `$$` one `$`; every other byte as written, so `\d` and
// `$5` of a regex with fewer groups stay the text the model typed (code is full of them). `with`
// has the file's line breaks: a CRLF of it after a capture that ends on `\r` gives that CR its LF
// only. nullopt once it would pass `room` bytes: `$1$1$1…` of a big capture is refused before it is
// held.
std::optional<std::string>
expand(std::span<const std::string_view> groups, std::string_view with, std::size_t room) {
    std::string out;
    const auto put = [&](std::string_view part) {
        if (part.size() > room - out.size()) {
            return false;
        }
        out += part;
        return true;
    };
    for (std::size_t i = 0; i < with.size();) {
        std::string_view part = with.substr(i, 1);
        std::size_t used = 1;
        if (with[i] == '\r' && i + 1 < with.size() && with[i + 1] == '\n' && out.ends_with('\r')) {
            // a CRLF file's line break after a capture that ends on the CR: one CRLF, not two CRs
            part = {};
        } else if (with[i] == '$' && i + 1 < with.size()) {
            const auto rest = with.substr(i + 1);
            const bool braced = rest.starts_with('{');
            const auto digits = rest.substr(braced ? 1 : 0);
            std::size_t n = 0;
            const auto [end, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), n);
            const auto len = static_cast<std::size_t>(end - digits.data());
            const bool closed = !braced || (len < digits.size() && digits[len] == '}');
            if (rest.starts_with('$')) {
                part = "$";
                used = 2;
            } else if (rest.starts_with('&')) {
                part = groups[0];
                used = 2;
            } else if (ec == std::errc() && len > 0 && closed && n < groups.size()) {
                part = groups[n];
                used = 1 + len + (braced ? 2 : 0);
            }
        }
        if (!put(part)) {
            return std::nullopt;
        }
        i += used;
    }
    return out;
}

// Every non-overlapping occurrence of `needle`, in order, through the mapping; more than
// kMaxMatches is an error (too_many), never a plan that exhausts RAM.
std::expected<std::vector<std::uint64_t>, std::string> literal_hits(const MappedFile& file,
                                                                    std::string_view needle) {
    std::vector<std::uint64_t> hits;
    for (std::uint64_t from = 0;;) {
        if (hits.size() > kMaxMatches) {
            return std::unexpected(too_many(file.path().string()));
        }
        auto at = file.find(needle, from);
        if (!at) {
            return std::unexpected(at.error());
        }
        if (*at == MappedFile::npos) {
            return hits;
        }
        hits.push_back(*at);
        from = *at + needle.size();
    }
}

// What a worker wrote, for the strand to record in the agent's file state, and what to answer.
struct EditDone {
    struct File {
        std::filesystem::path path;
        Written written;
        bool whole = false; // FileState::Seen::whole
    };

    ToolResult result{};
    std::vector<File> files{};
};

void recorded(Ctx& ctx, const EditDone& done) {
    for (const auto& f : done.files) {
        record_edit(ctx.agent, f.path, f.written, f.whole, ctx.call_id);
    }
}

// "" for a file as the agent knows it; else a note: an edit of a file that changed meanwhile went
// into what is there now, which the agent has not seen.
std::string changed_note(const Basis& basis, const std::optional<FileState::Seen>& seen) {
    return basis.known || !seen ? std::string()
                                : "\nthe file had changed on disk since you last saw it; read it "
                                  "again for what else changed";
}

// Where an `old` that is not in a mapped file comes closest: its most distinctive line (the
// longest, trimmed) found exactly, and the numbered lines around it. Empty when no line of it is
// there.
std::expected<std::string, std::string> big_miss(const MappedFile& file, std::string_view old) {
    constexpr std::size_t kMinLine = 8;
    constexpr std::size_t kTries = 4;
    constexpr std::size_t kBefore = 5;
    constexpr std::size_t kShown = 12;
    constexpr std::uint64_t kWindow = 4096;
    std::vector<std::string_view> lines;
    for (std::size_t pos = 0; pos <= old.size();) {
        const auto nl = old.find('\n', pos);
        auto line = old.substr(pos, nl == std::string_view::npos ? old.size() - pos : nl - pos);
        const auto first = line.find_first_not_of(" \t\r");
        if (first != std::string_view::npos) {
            line = line.substr(first, line.find_last_not_of(" \t\r") - first + 1);
            if (line.size() >= kMinLine) {
                lines.push_back(line);
            }
        }
        if (nl == std::string_view::npos) {
            break;
        }
        pos = nl + 1;
    }
    std::ranges::sort(lines, std::greater{}, &std::string_view::size);
    for (std::size_t i = 0; i < lines.size() && i < kTries; ++i) {
        auto at = file.find(lines[i], 0);
        if (!at) {
            return std::unexpected(at.error());
        }
        if (*at == MappedFile::npos) {
            continue;
        }
        auto index = line_index(file);
        if (!index) {
            return std::unexpected(index.error());
        }
        auto line = line_of(file, **index, *at);
        if (!line) {
            return std::unexpected(line.error());
        }
        const auto from = *at > kWindow ? *at - kWindow : 0;
        auto bytes = file.copy(from, 2 * kWindow);
        if (!bytes) {
            return std::unexpected(bytes.error());
        }
        // The start of the hit's line, then of up to kBefore whole lines before it in the window.
        const std::string_view text = *bytes;
        const std::size_t hit = *at - from;
        const auto own = hit == 0 ? std::string_view::npos : text.rfind('\n', hit - 1);
        std::size_t start = own == std::string_view::npos ? 0 : own + 1;
        std::size_t back = 0;
        while (back < kBefore && start > 0) {
            const auto prev = start >= 2 ? text.rfind('\n', start - 2) : std::string_view::npos;
            if (prev == std::string_view::npos) {
                if (from == 0) { // the file's first line, whole in the window
                    start = 0;
                    ++back;
                }
                break;
            }
            start = prev + 1;
            ++back;
        }
        std::string out = std::format("the closest place is line {}:", *line);
        auto n = *line - back;
        for (std::size_t shown = 0; shown < kShown && start < text.size(); ++shown, ++n) {
            const auto nl = text.find('\n', start);
            auto content =
                text.substr(start, (nl == std::string_view::npos ? text.size() : nl) - start);
            if (content.ends_with('\r')) {
                content.remove_suffix(1);
            }
            out += std::format("\n{}: {}", n, content);
            if (nl == std::string_view::npos) {
                break;
            }
            start = nl + 1;
        }
        return out;
    }
    return std::string{};
}

// The literal edits of one file, owned: they run on the blocking pool, off the agent's strand.
struct EditJob {
    std::filesystem::path path;
    std::vector<Spec> specs;
    bool dry = false;
    std::optional<FileState::Seen> seen;  // the strand's snapshot of what the agent last saw
    std::vector<FileState::Probe> others; // the files it saw last, for an `old` that is not in this
    std::filesystem::path cwd;
    std::filesystem::path scratch;
    const config::Scrubber* keys = nullptr; // Services::known(), for the lines a hint quotes
};

// What a dry run of one file says: the plan the same call without dry_run applies.
EditDone dry_result(std::size_t edits, std::size_t added, std::size_t removed) {
    return EditDone{.result =
                        ok(std::format("dry run: {} edits, +{} −{}; nothing written\nThe same "
                                       "call without dry_run applies it.",
                                       edits,
                                       added,
                                       removed)),
                    .files = {}};
}

// A file over kInMemoryEditBytes: exact matches only (the ladder needs the whole text), found
// through the mapping and written as splices.
std::expected<EditDone, std::string> edit_mapped(const EditJob& job) {
    const auto& path = job.path;
    auto big = open_big(path, job.seen);
    if (!big) {
        return std::unexpected(big.error());
    }
    if (big->binary) {
        return std::unexpected(
            std::format("{} is binary; edit works on text files", path.string()));
    }
    const auto& file = big->file;
    const auto charset = past_ascii(job.specs) ? charset_of(file) : Charset::utf8;
    if (!charset) {
        return std::unexpected(charset.error());
    }
    std::vector<std::string> told;
    const auto fitted = as_in_file(job.specs, *charset, path, told);
    if (!fitted) {
        return std::unexpected(fitted.error());
    }
    const auto& specs = *fitted;
    std::deque<std::string> owned; // what the splices point into
    std::vector<Tagged> tagged;
    std::size_t added = 0;
    std::size_t removed = 0;
    std::string notes;
    Keys file_keys(file, job.keys, kKeysAhead);
    for (std::size_t i = 0; i < specs.size(); ++i) {
        const auto& s = specs[i];
        const auto n = i + 1;
        if (s.old.empty()) {
            return std::unexpected(
                std::format("edit {}: old is empty; use write to create a file", n));
        }
        if (s.old == s.replacement) {
            notes += "\n" + no_op(n);
            continue;
        }
        const auto& old = owned.emplace_back(edit::with_endings(s.old, big->crlf));
        const auto& with = owned.emplace_back(edit::with_endings(s.replacement, big->crlf));
        std::vector<std::uint64_t> hits;
        if (s.foreign) {
            // its bytes are other characters there
        } else if (s.all && big->basis.known) {
            auto all = literal_hits(file, old);
            if (!all) {
                return std::unexpected(all.error());
            }
            hits = std::move(*all);
        } else {
            auto first = file.find(old, 0);
            if (!first) {
                return std::unexpected(first.error());
            }
            if (*first != MappedFile::npos) {
                hits.push_back(*first);
                // A second occurrence, even one overlapping the first, makes old ambiguous.
                auto again = file.find(old, *first + 1);
                if (!again) {
                    return std::unexpected(again.error());
                }
                if (*again != MappedFile::npos) {
                    if (!big->basis.known) {
                        return std::unexpected(
                            std::format("edit {}: only a unique exact match may edit this file: {}",
                                        n,
                                        big->basis.why));
                    }
                    auto index = line_index(file);
                    if (!index) {
                        return std::unexpected(index.error());
                    }
                    auto a = line_of(file, **index, *first);
                    auto b = line_of(file, **index, *again);
                    if (!a || !b) {
                        return std::unexpected(!a ? a.error() : b.error());
                    }
                    return std::unexpected(
                        std::format("edit {}: old matches more than one place (lines {}, {}); add "
                                    "surrounding lines to make it unique, or set all:true",
                                    n,
                                    *a,
                                    *b));
                }
            }
        }
        if (hits.empty()) {
            auto why = why_missed(file_keys, s.old, n);
            if (!why || !why->empty()) {
                return std::unexpected(std::move(why ? *why : why.error()));
            }
            auto near = big_miss(file, s.old);
            if (!near) {
                return std::unexpected(near.error());
            }
            return std::unexpected(
                std::format("edit {}: old is not in the file{}{}\nA file over {} bytes takes exact "
                            "matches only: copy old from those lines, without the `N: ` prefix",
                            n,
                            near->empty() ? "" : "; ",
                            *near,
                            kInMemoryEditBytes));
        }
        const auto mark = config::mark_in(with);
        for (const auto at : hits) {
            if (auto kept = keeps_key(file_keys, at, old.size(), mark); !kept) {
                return std::unexpected(std::format("edit {}: {}", n, kept.error()));
            }
            tagged.push_back(
                Tagged{.splice = {.begin = at, .end = at + old.size(), .with = with}, .edit = n});
        }
        removed += hits.size() * edit::count_lines(s.old);
        added += hits.size() * edit::count_lines(s.replacement);
    }
    auto splices = ordered(std::move(tagged));
    if (!splices) {
        return std::unexpected(std::format("edits {} and {} overlap; merge them into one edit",
                                           splices.error().first,
                                           splices.error().second));
    }
    if (splices->empty()) {
        return std::unexpected(std::string(kAllNoOps));
    }
    for (const auto& note : told) {
        notes += "\n" + note;
    }
    if (job.dry) {
        auto done = dry_result(splices->size(), added, removed);
        done.result.content += notes;
        return done;
    }
    auto written = replace_one(FileBatch::journals(job.scratch),
                               path,
                               ByteSource{.fd = file.fd(), .size = file.size()},
                               *splices,
                               file.stamp());
    if (!written) {
        return std::unexpected(written.error());
    }
    return EditDone{
        .result = ok(std::format("ok: {} edits, +{} −{}{}{}",
                                 splices->size(),
                                 added,
                                 removed,
                                 notes,
                                 changed_note(big->basis, job.seen))),
        .files = {{.path = path, .written = std::move(*written), .whole = big->basis.whole}}};
}

// The other files the agent saw last that hold an `old` this one does not: a model that changes
// several files puts an edit under the wrong one. Good as long as `job`.
Elsewhere among(const EditJob& job) {
    return [&job](std::string_view old) -> std::string {
        constexpr std::size_t kTelling = 10; // shorter text is in many files
        if (old.size() < kTelling) {
            return {};
        }
        for (const auto& other : job.others) {
            if (other.path == job.path || !stamp_of(other.path)) {
                continue;
            }
            const auto bytes = read_file_upto(other.path, kMapAboveBytes);
            if (!bytes || !*bytes) {
                continue; // unreadable, or too big for a guess
            }
            if (edit::Normalized(**bytes).text().contains(old)) {
                return search::display_path(other.path, job.cwd);
            }
        }
        return {};
    };
}

// One file's edit under its lock: in RAM with the whole matching ladder up to kInMemoryEditBytes,
// through the mapping above. For the blocking pool.
std::expected<EditDone, std::string>
edit_one(PathLocks& locks, const EditJob& job, const std::stop_token& stop) {
    const auto& path = job.path;
    const auto guard = locks.lock(path);
    // A call cancelled while it waited for the lock (Esc during a codemod) changes nothing.
    if (stop.stop_requested()) {
        return std::unexpected(std::format("cancelled; {} was not changed", path.string()));
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        return std::unexpected(std::filesystem::exists(path, ec)
                                   ? std::format("{} is not a regular file", path.string())
                                   : does_not_exist(path, job.cwd));
    }
    const auto before = stamp_of(path); // taken first: a save from here on is noticed
    auto raw = read_file_upto(path, kInMemoryEditBytes);
    if (!raw) {
        return std::unexpected(raw.error());
    }
    const std::optional<std::string>& loaded = *raw;
    if (!loaded) {
        return edit_mapped(job);
    }
    const std::string& bytes = *loaded;
    if (looks_binary(bytes)) {
        return std::unexpected(
            std::format("{} is binary; edit works on text files", path.string()));
    }
    // Judged on the bytes the edit is planned on, not on a second read that could differ.
    const auto basis = basis_of(path, job.seen, job.seen ? hash_bytes(bytes) : 0);
    const edit::Normalized norm(bytes);
    std::vector<std::string> notes;
    const auto specs = as_in_file(
        job.specs, past_ascii(job.specs) ? charset_of(bytes) : Charset::utf8, path, notes);
    if (!specs) {
        return std::unexpected(specs.error());
    }
    auto planned = plan(norm, bytes, *specs, basis, among(job), job.keys, notes);
    if (!planned) {
        return std::unexpected(std::move(planned.error())); // the call named the file
    }
    const bool crlf = norm.conventions().crlf;
    // One encoded replacement per distinct text (an edit's spans share one, unless the
    // whitespace rung re-indented them apart); the new file is streamed from the old bytes and
    // these, never built whole. A deque: the splices' views into it stay valid as it grows.
    std::deque<std::string> encoded;

    struct Encoded {
        std::string_view text;
        std::size_t lines = 0;
    };

    std::unordered_map<const std::string*, Encoded> encoded_of;
    std::vector<Splice> splices;
    splices.reserve(planned->size());
    std::size_t added = 0;
    std::size_t removed = 0;
    for (const auto& p : *planned) {
        auto [with, fresh_text] = encoded_of.try_emplace(p.replacement.get());
        if (fresh_text) {
            with->second =
                Encoded{.text = encoded.emplace_back(edit::with_endings(*p.replacement, crlf)),
                        .lines = edit::count_lines(*p.replacement)};
        }
        splices.push_back(Splice{.begin = norm.raw_offset(p.span.begin),
                                 .end = norm.raw_offset(p.span.end),
                                 .with = with->second.text});
        removed += edit::count_lines(norm.text().substr(p.span.begin, p.span.end - p.span.begin));
        added += with->second.lines;
    }
    if (job.dry) {
        auto done = dry_result(planned->size(), added, removed);
        for (const auto& n : notes) {
            done.result.content += "\n" + n;
        }
        return done;
    }
    auto written = replace_one(
        FileBatch::journals(job.scratch), path, ByteSource{.bytes = bytes}, splices, before);
    if (!written) {
        return std::unexpected(written.error());
    }
    std::string text = std::format("ok: {} edits, +{} −{}", planned->size(), added, removed);
    for (const auto& n : notes) {
        text += "\n" + n;
    }
    text += changed_note(basis, job.seen);
    return EditDone{
        .result = ok(std::move(text)),
        .files = {{.path = path, .written = std::move(*written), .whole = basis.whole}}};
}

// ---- replace mode (decision 013) ----------------------------------------------------------

constexpr std::size_t kMaxReplaceFiles = 20'000;
constexpr std::size_t kListedFiles = 20;

struct Rule {
    std::string old;
    std::string with;
    std::optional<boost::regex> re;
    // For a file with more than ASCII in it: the engine takes a byte for a character.
    std::optional<search::Alphabet> alphabet{};
    boost::regex narrow_re = boost::regex();
    bool refers_back = false; // then the characters of the file need bytes of their own too
    bool names_cr = false;    // a regex for the bytes of a CRLF file as they are
    bool foreign = false;     // a literal `old` the file's encoding lacks: Spec::foreign
};

// `.` stops at a line end, as in grep and sed: `from .*;` must not run on to the last `;` of the
// file (an inline `(?s)` still crosses lines).
constexpr auto kRegexFlags = boost::regex::perl | boost::regex::no_mod_s;

std::expected<std::vector<Rule>, std::string> rules_of(const Args& args) {
    std::vector<Rule> out;
    std::size_t n = 0;
    for (const auto& e : args.at("edits").as_array()) {
        ++n;
        const auto& o = e.as_object();
        Rule r{.old = std::string(o.at("old").as_string()),
               .with = std::string(o.at("new").as_string()),
               .re = std::nullopt};
        if (r.old.empty()) {
            return std::unexpected(std::format("edit {}: old is empty", n));
        }
        if (o.contains("regex") && o.at("regex").as_bool()) {
            r.old = search::with_quotes_as_text(r.old);
            if (auto safe = search::check_regex(r.old); !safe) {
                return std::unexpected(std::format("edit {}: {}", n, safe.error()));
            }
            try {
                r.re.emplace(r.old, kRegexFlags);
                r.refers_back = search::refers_back(r.old);
                r.names_cr = search::names_cr(r.old);
                r.alphabet = search::Alphabet::of(r.old, false);
                if (r.alphabet) {
                    r.narrow_re.assign(r.alphabet->pattern(), kRegexFlags);
                    if (!search::is_ascii(r.old)) {
                        r.re = r.narrow_re; // `é?` in a file of ASCII too: a character, not a byte
                    }
                } else if (!search::exact_in_bytes(r.old)) {
                    return std::unexpected(std::format("edit {}: {}", n, search::kTooManyOwn));
                }
            } catch (const boost::regex_error& err) {
                return std::unexpected(
                    std::format("edit {}: bad regex \"{}\": {}", n, r.old, err.what()));
            }
        } else {
            r.old = edit::with_endings(r.old, false);
            r.with = edit::with_endings(r.with, false);
        }
        out.push_back(std::move(r));
    }
    if (out.empty()) {
        return std::unexpected(std::string("edits is empty"));
    }
    return out;
}

// One brace alternative of `paths`: a root resolved on the strand (Ctx::resolve), the rest
// matched by the walk.
struct GlobRoot {
    std::filesystem::path root;
    std::string rest; // empty: the root is the file itself
    bool prefixed = false;
    std::shared_ptr<const search::Tracked> tracked{}; // WalkOptions::tracked
};

std::expected<std::vector<GlobRoot>, std::string> glob_roots(const std::string& pattern,
                                                             const Ctx& ctx) {
    auto alternatives = search::expand_glob(pattern);
    if (!alternatives) {
        return std::unexpected(alternatives.error());
    }
    std::vector<GlobRoot> roots;
    roots.reserve(alternatives->size());
    for (const auto& alt : *alternatives) {
        auto split = search::split_glob(alt);
        roots.push_back(GlobRoot{.root = split.prefix.empty() ? ctx.cwd : ctx.resolve(split.prefix),
                                 .rest = std::move(split.rest),
                                 .prefixed = !split.prefix.empty()});
    }
    return roots;
}

// Why a glob that names tracked files matches none: an ignore rule hides them from every walk.
boost::asio::awaitable<std::expected<std::string, std::string>>
hidden_note(const std::vector<GlobRoot>& roots, const Ctx& ctx) {
    search::FirstFew hidden;
    for (const auto& r : roots) {
        std::error_code ec;
        if (!std::filesystem::is_directory(r.root, ec)) {
            continue;
        }
        auto tracked = co_await gitq::tracked_ignored(r.root, ctx);
        if (!tracked) {
            co_return std::unexpected(std::move(tracked.error()));
        }
        for (const auto& rel : *tracked) {
            if (search::wildmatch(r.rest, rel)) {
                hidden.add(search::quoted_name(search::display_path(r.root / rel, ctx.cwd)));
            }
        }
    }
    co_return hidden.count == 0
        ? std::string()
        : std::format("; .gitignore hides {}: name it as path", hidden.list());
}

// The files the roots name, as the glob tool finds them (.gitignore honoured, tracked build output
// included, lol's scratch skipped), sorted and unique. A worker for the blocking pool.
std::expected<std::vector<std::filesystem::path>, std::string>
walk_roots(const std::vector<GlobRoot>& roots,
           const std::string& pattern,
           const std::filesystem::path& cwd,
           const std::filesystem::path& scratch,
           const boost::asio::any_io_executor& pool,
           const std::stop_token& stop) {
    std::vector<std::filesystem::path> found;
    bool too_many = false;
    for (const auto& r : roots) {
        std::error_code ec;
        if (r.rest.empty()) {
            if (std::filesystem::is_regular_file(r.root, ec)) {
                found.push_back(r.root);
            }
            continue;
        }
        if (!std::filesystem::is_directory(r.root, ec)) {
            continue;
        }
        (void)search::walk(
            search::WalkOptions{
                .root = r.root,
                .skip = {scratch},
                .rules = r.prefixed ? search::Rules::all : search::rules_for(r.root, cwd),
                .root_may_be_ignored = r.prefixed,
                .ignore_base = cwd,
                .tracked = r.tracked,
                .keep = [&r](std::string_view rel) { return search::wildmatch(r.rest, rel); },
                .pool = pool,
                .stop = stop},
            [&](const search::WalkEntry& e) {
                found.push_back(e.path());
                too_many = found.size() > kMaxReplaceFiles;
                return !too_many;
            });
        if (stop.stop_requested()) {
            return std::unexpected(std::string("cancelled"));
        }
        if (too_many) {
            return std::unexpected(std::format("{} matches more than {} files; narrow it (one "
                                               "directory or extension per call)",
                                               pattern,
                                               kMaxReplaceFiles));
        }
    }
    std::ranges::sort(found);
    const auto dup = std::ranges::unique(found);
    found.erase(dup.begin(), dup.end());
    return found;
}

std::string same_character(std::size_t edit) {
    return std::format(
        "edit {}: whether a backreference finds the same character outside ASCII "
        "again can only be told in a UTF-8 file with at most 31 different ones, which "
        "this one is not; nothing was changed (bash: `perl -CSD -pi -e`)",
        edit);
}

// Every match of every rule in `raw`, as splices of it; `owned` keeps regex replacements. A match
// that is as `new` has it counts in `per_rule` and is no splice. `old` is looked for in the file's
// text as it is with `\n` line ends; a regex that names a `\r`, in the bytes as they are.
std::expected<std::vector<Splice>, std::string> matches_in(std::string_view raw,
                                                           std::span<const Rule> rules,
                                                           bool crlf,
                                                           Keys& keys,
                                                           std::deque<std::string>& owned,
                                                           std::vector<std::size_t>& per_rule,
                                                           std::size_t& added,
                                                           std::size_t& removed) {
    std::optional<edit::Normalized> lines; // of a file that has a CRLF
    if (raw.contains("\r\n")) {
        lines.emplace(raw);
    }
    std::vector<Tagged> found;
    std::size_t plan_bytes = 0; // distinct regex expansions held
    std::string_view mark;      // in owned.back()
    for (std::size_t i = 0; i < rules.size(); ++i) {
        const auto& r = rules[i];
        const bool by_line = lines && !r.names_cr;
        const std::string_view text = by_line ? std::string_view(lines->text()) : raw;
        const auto in_raw = [&](std::size_t at) { return by_line ? lines->raw_offset(at) : at; };
        if (r.re) {
            // The line breaks `new` spells are the file's; a capture keeps its own bytes.
            const auto with_template = edit::with_endings(r.with, crlf);
            const bool wide = r.alphabet && !search::is_ascii(text);
            std::string narrowed;
            std::vector<std::uint32_t> starts; // of its characters, in `text`
            boost::regex own_re;
            const boost::regex* re = wide ? &r.narrow_re : &*r.re;
            // Characters of the file share a byte: `\\1` may match too much, never too little.
            bool by_gap = false;
            if (wide) {
                if (r.refers_back && search::ignores_case_in_part(r.old)) {
                    return std::unexpected(std::format(
                        "edit {}: a pattern with a backreference ignores case as a whole or not at "
                        "all in a file with characters outside ASCII: start it with `(?i)`, once, "
                        "or leave that out; nothing was changed",
                        i + 1));
                }
                auto own = r.refers_back ? search::Alphabet::of(r.old, false, text) : std::nullopt;
                if (own) {
                    own_re.assign(own->pattern(), kRegexFlags);
                    re = &own_re;
                } else if (r.refers_back && !search::refers_back_plainly(r.old)) {
                    return std::unexpected(same_character(i + 1));
                }
                by_gap = r.refers_back && !own;
                (own ? *own : *r.alphabet).narrow(text, narrowed, &starts);
            }
            const std::string_view subject = wide ? narrowed : text;
            const auto offset = [&](const char* at) {
                const auto n = static_cast<std::size_t>(at - subject.data());
                return in_raw(wide ? starts[n] : n);
            };
            std::vector<std::string_view> groups;
            try {
                for (boost::cregex_iterator
                         it(subject.data(), subject.data() + subject.size(), *re),
                     end;
                     it != end;
                     ++it) {
                    const auto& m = *it;
                    if (m.length() == 0) {
                        continue; // an empty match replaces nothing a reader could see
                    }
                    if (found.size() >= kMaxMatches) {
                        return std::unexpected(too_many(std::format("edit {}", i + 1)));
                    }
                    // Expanded into a sink that stops at what the plan has left (or the size of
                    // the last expansion, which a repeat equals): `$1$1$1…` of a big capture
                    // is refused before it is held. Stored once while it repeats.
                    const auto room = std::max(kMaxPlanBytes - plan_bytes,
                                               owned.empty() ? 0 : owned.back().size());
                    groups.clear();
                    for (const auto& group : m) {
                        groups.push_back(
                            group.matched ? raw.substr(offset(group.first),
                                                       offset(group.second) - offset(group.first))
                                          : std::string_view());
                    }
                    if (by_gap &&
                        !std::ranges::all_of(groups | std::views::drop(1), search::is_ascii)) {
                        return std::unexpected(same_character(i + 1));
                    }
                    auto expanded = expand(groups, with_template, room);
                    if (!expanded) {
                        return std::unexpected(too_many(std::format("edit {}", i + 1)));
                    }
                    ++per_rule[i];
                    if (*expanded == groups[0]) {
                        continue; // it is as `new` has it
                    }
                    if (owned.empty() || owned.back() != *expanded) {
                        plan_bytes += expanded->size();
                        if (plan_bytes > kMaxPlanBytes) {
                            return std::unexpected(too_many(std::format("edit {}", i + 1)));
                        }
                        owned.push_back(std::move(*expanded));
                        mark = config::mark_in(owned.back());
                    }
                    const auto& with = owned.back();
                    const std::uint64_t begin = offset(m[0].first);
                    const std::uint64_t len = groups[0].size();
                    if (auto kept = keeps_key(keys, begin, len, mark); !kept) {
                        return std::unexpected(std::move(kept.error()));
                    }
                    found.push_back(
                        Tagged{.splice = {.begin = begin, .end = begin + len, .with = with},
                               .edit = i + 1});
                    removed += edit::count_lines(raw.substr(begin, len));
                    added += edit::count_lines(with);
                }
            } catch (const std::runtime_error& err) {
                return std::unexpected(
                    std::format("edit {}: the regex gave up: {}", i + 1, err.what()));
            }
            continue;
        }
        if (r.foreign) {
            continue;
        }
        const auto& with = owned.emplace_back(edit::with_endings(r.with, crlf));
        mark = config::mark_in(with);
        std::size_t from = 0;
        while (from <= text.size()) {
            const auto at = simd::find_literal(text.substr(from), r.old);
            if (at == simd::kNpos) {
                break;
            }
            if (found.size() >= kMaxMatches) {
                return std::unexpected(too_many(std::format("edit {}", i + 1)));
            }
            ++per_rule[i];
            if (r.old == r.with) {
                break; // as `new` has it, here and further on
            }
            from += at + r.old.size();
            const std::uint64_t begin = in_raw(from - r.old.size());
            const std::uint64_t end = in_raw(from);
            if (auto kept = keeps_key(keys, begin, end - begin, mark); !kept) {
                return std::unexpected(std::move(kept.error()));
            }
            found.push_back(
                Tagged{.splice = {.begin = begin, .end = end, .with = with}, .edit = i + 1});
            removed += edit::count_lines(r.old);
            added += edit::count_lines(r.with);
        }
    }
    auto out = ordered(std::move(found));
    if (!out) {
        return std::unexpected(std::format("edits {} and {} overlap at line {}; merge them",
                                           out.error().first,
                                           out.error().second,
                                           edit::line_of(raw, out.error().at)));
    }
    return std::move(*out);
}

// Everything the replace worker needs, owned: it runs on the blocking pool and never touches
// the agent's state.
struct ReplaceJob {
    struct Target {
        std::filesystem::path path;
        std::optional<FileState::Seen> seen; // the strand's snapshot of what the agent last saw
        std::string refused{};               // why lol never writes it (a lockfile); empty: it may
    };

    std::vector<Target> files;
    std::vector<Rule> rules;
    bool dry = false;
    bool globbed = false;
    std::string what; // the glob or the path, as the model wrote it
    std::filesystem::path cwd;
    std::filesystem::path scratch;
    const config::Scrubber* keys = nullptr; // Services::known()
};

// One file's part of a replace. The splices point into `owned` and are cut from `source()`.
struct FilePlan {
    std::vector<Splice> splices;
    std::deque<std::string> owned;
    std::string bytes;                // the file, up to kInMemoryEditBytes
    std::optional<MappedFile> mapped; // a bigger one
    FileStamp stamp{};
    bool binary = false;
    bool too_big = false; // over kInMemoryEditBytes, and a rule is a regex
    std::string unfit{};  // why the `new` of a rule that matches does not go in: then no splices
    bool whole = false;   // FileState::Seen::whole after the replace
    std::size_t added = 0;
    std::size_t removed = 0;

    [[nodiscard]] ByteSource source() const {
        return mapped ? ByteSource{.fd = mapped->fd(), .size = mapped->size()}
                      : ByteSource{.bytes = bytes};
    }
};

// The rules as a file that is no UTF-8 has their text.
struct FileRules {
    std::vector<Rule> own{};
    std::vector<std::size_t> unfit{}; // those whose `new` has a character it has not
};

bool past_ascii(std::span<const Rule> rules) {
    return std::ranges::any_of(rules, [](const Rule& r) {
        return !search::is_ascii(r.with) || (!r.re && !search::is_ascii(r.old));
    });
}

FileRules as_in_file(std::span<const Rule> rules, Charset charset) {
    FileRules out{.own = {rules.begin(), rules.end()}};
    for (std::size_t i = 0; i < out.own.size(); ++i) {
        auto& r = out.own[i];
        if (auto with = in_charset(r.with, charset)) {
            r.with = std::move(*with);
        } else {
            out.unfit.push_back(i);
        }
        if (auto old = r.re ? std::nullopt : in_charset(r.old, charset)) {
            r.old = std::move(*old);
        } else {
            r.foreign = !r.re;
        }
    }
    return out;
}

// Why the file at `path` takes no rule of `rules` that is in `unfit` and matches (`met`, by rule).
std::string why_unfit(std::span<const Rule> rules,
                      std::span<const std::size_t> unfit,
                      std::span<const std::size_t> met,
                      const std::filesystem::path& path,
                      Charset charset) {
    for (const auto i : unfit) {
        if (met[i] > 0) {
            return std::format("edit {}: {}", i + 1, does_not_fit(rules[i].with, path, charset));
        }
    }
    return {};
}

// Every match of every rule in one file, counted in `per_rule`. nullopt: the file is gone.
std::expected<std::optional<FilePlan>, std::string>
plan_file(const std::filesystem::path& f,
          const std::optional<FileState::Seen>& seen,
          std::span<const Rule> rules,
          const config::Scrubber* keys,
          std::vector<std::size_t>& per_rule) {
    const auto stamp = stamp_of(f);
    if (!stamp) {
        return std::nullopt;
    }
    FilePlan p;
    p.stamp = *stamp;
    if (stamp->size <= kInMemoryEditBytes) {
        auto loaded = read_file(f, kInMemoryEditBytes * 2);
        if (!loaded) {
            return std::unexpected(loaded.error());
        }
        p.bytes = std::move(*loaded);
        if (looks_binary(p.bytes)) {
            p.binary = true;
            return p;
        }
        p.whole = seen && basis_of(f, seen, hash_bytes(p.bytes)).whole;
        // `^` finds the first line behind a BOM, as grep does.
        const auto conventions = edit::conventions_of(p.bytes);
        const auto start = conventions.bom ? kUtf8Bom.size() : 0;
        const auto text = std::string_view(p.bytes).substr(start);
        Keys file_keys(text, keys, kKeysAhead);
        const auto charset = past_ascii(rules) ? charset_of(p.bytes) : Charset::utf8;
        FileRules fitted;
        if (charset != Charset::utf8) {
            fitted = as_in_file(rules, charset);
        }
        auto splices =
            matches_in(text,
                       charset == Charset::utf8 ? rules : std::span<const Rule>(fitted.own),
                       conventions.crlf,
                       file_keys,
                       p.owned,
                       per_rule,
                       p.added,
                       p.removed);
        // First: nothing goes into such a file, so nothing of it can be in the way of the others.
        p.unfit = why_unfit(rules, fitted.unfit, per_rule, f, charset);
        if (!p.unfit.empty()) {
            return p;
        }
        if (!splices) {
            return std::unexpected(std::format("{}: {}", f.string(), splices.error()));
        }
        p.splices = std::move(*splices);
        for (auto& splice : p.splices) {
            splice.begin += start;
            splice.end += start;
        }
        return p;
    }
    if (std::ranges::any_of(rules, [](const Rule& rule) { return rule.re.has_value(); })) {
        p.too_big = true;
        return p;
    }
    auto big = open_big(f, seen);
    if (!big) {
        return std::unexpected(big.error());
    }
    p.binary = big->binary;
    p.whole = big->basis.whole;
    p.stamp = big->file.stamp();
    if (p.binary) {
        return p;
    }
    const auto charset = past_ascii(rules) ? charset_of(big->file) : Charset::utf8;
    if (!charset) {
        return std::unexpected(charset.error());
    }
    const auto fitted = as_in_file(rules, *charset);
    std::vector<Tagged> found;
    Keys file_keys(big->file, keys, kKeysAhead);
    for (std::size_t i = 0; i < rules.size(); ++i) {
        if (fitted.own[i].foreign) {
            continue;
        }
        const auto& old = p.owned.emplace_back(edit::with_endings(fitted.own[i].old, big->crlf));
        const auto& with = p.owned.emplace_back(edit::with_endings(fitted.own[i].with, big->crlf));
        auto hits = literal_hits(big->file, old);
        if (!hits) {
            return std::unexpected(hits.error());
        }
        per_rule[i] += hits->size();
        if (old == with) {
            continue;
        }
        const auto mark = config::mark_in(with);
        for (const auto at : *hits) {
            if (auto kept = keeps_key(file_keys, at, old.size(), mark); !kept) {
                return std::unexpected(std::format("{}: {}", f.string(), kept.error()));
            }
            found.push_back(Tagged{.splice = {.begin = at, .end = at + old.size(), .with = with},
                                   .edit = i + 1});
        }
        p.removed += hits->size() * edit::count_lines(rules[i].old);
        p.added += hits->size() * edit::count_lines(rules[i].with);
    }
    p.unfit = why_unfit(rules, fitted.unfit, per_rule, f, *charset);
    if (!p.unfit.empty()) {
        return p;
    }
    auto in_order = ordered(std::move(found));
    if (!in_order) {
        return std::unexpected(std::format("{}: edits {} and {} overlap; merge them",
                                           f.string(),
                                           in_order.error().first,
                                           in_order.error().second));
    }
    p.splices = std::move(*in_order);
    p.mapped = std::move(big->file);
    return p;
}

// Lines of a list the result shows whole up to `shown`, then a count.
class Listed {
public:
    explicit Listed(std::size_t shown) : shown_(shown) {}

    void add(std::string line) {
        if (count_++ < shown_) {
            text_ += "\n" + std::move(line);
        }
    }

    [[nodiscard]] std::size_t count() const { return count_; }

    [[nodiscard]] std::string text(std::string_view more) const {
        return count_ <= shown_
                   ? text_
                   : std::format("{}\n  … and {} more {}", text_, count_ - shown_, more);
    }

private:
    std::size_t shown_;
    std::size_t count_ = 0;
    std::string text_;
};

// Plans every file, stages each new content, then renames them all in or none (FileBatch). A file
// of the glob that lol never rewrites is left out and named (decision 013).
std::expected<EditDone, std::string>
replace_files(PathLocks& locks, const ReplaceJob& job, const std::stop_token& stop) {
    std::vector<std::filesystem::path> paths;
    paths.reserve(job.files.size());
    for (const auto& f : job.files) {
        paths.push_back(f.path);
    }
    const auto guard = locks.lock_all(paths);
    FileBatch batch(FileBatch::journals(job.scratch));
    EditDone done;
    constexpr std::size_t kNamedLeftOut = 5;
    Listed changed(kListedFiles);
    Listed left_out(kNamedLeftOut);
    std::size_t total = 0;
    std::size_t added = 0;
    std::size_t removed = 0;
    std::size_t binary = 0;
    std::vector<std::size_t> per_rule(job.rules.size()); // matches of each edit, every file
    std::vector<std::size_t> skipped(job.rules.size());  // those in files lol never rewrites
    for (const auto& f : job.files) {
        if (stop.stop_requested()) {
            return std::unexpected(std::string("cancelled; no file was changed"));
        }
        const bool writable = f.refused.empty();
        std::vector<std::size_t> met(job.rules.size());
        auto planned = plan_file(f.path, f.seen, job.rules, job.keys, met);
        if (!planned && !writable) { // what stops a write there stops nothing
            left_out.add("left out: " + f.refused);
            continue;
        }
        if (!planned) {
            return std::unexpected(planned.error());
        }
        const std::optional<FilePlan>& there = *planned;
        if (!there) {
            if (!job.globbed) {
                return std::unexpected(does_not_exist(f.path, job.cwd));
            }
            continue;
        }
        const FilePlan& p = *there;
        if (p.binary) {
            ++binary;
            continue;
        }
        if (!p.unfit.empty() && writable && !job.globbed) {
            return std::unexpected(p.unfit);
        }
        auto& counts = writable && p.unfit.empty() ? per_rule : skipped;
        std::ranges::transform(counts, met, counts.begin(), std::plus{});
        if (p.too_big) {
            auto why = std::format("{} is over {} MiB: a regex replace works on files up to that "
                                   "size; use a literal old for it",
                                   f.path.string(),
                                   kInMemoryEditBytes >> 20U);
            if (!job.globbed) {
                return std::unexpected(std::move(why));
            }
            left_out.add("left out, not searched: " + why);
            continue;
        }
        if (p.splices.empty() && p.unfit.empty()) {
            continue;
        }
        if (const auto& why = writable ? p.unfit : f.refused; !why.empty()) {
            const auto matches = p.unfit.empty()
                                     ? p.splices.size()
                                     : std::accumulate(met.begin(), met.end(), std::size_t{0});
            left_out.add(std::format("left out, {} matches: {}", matches, why));
            continue;
        }
        if (!job.dry) {
            if (auto staged = batch.stage(f.path, p.source(), p.splices, p.stamp); !staged) {
                return std::unexpected(std::format("{}; no file was changed", staged.error()));
            }
            done.files.push_back({.path = f.path, .written = {}, .whole = p.whole});
        }
        changed.add(
            std::format("  {}: {}", search::display_path(f.path, job.cwd), p.splices.size()));
        total += p.splices.size();
        added += p.added;
        removed += p.removed;
    }
    std::string rest = left_out.text("left out");
    if (binary > 0) {
        rest += std::format("\n{} binary files not searched", binary);
    }
    if (total == 0) {
        const bool met = std::ranges::any_of(per_rule, [](std::size_t n) { return n > 0; });
        return std::unexpected(
            std::format("{} in {} ({} files); nothing was changed{}",
                        met ? "every match is already what new writes" : "no edit matched",
                        job.what,
                        job.files.size(),
                        rest));
    }
    auto list = changed.text("files");
    for (std::size_t i = 0; i < per_rule.size(); ++i) {
        if (per_rule[i] == 0) {
            list += std::format("\nedit {} matched {}",
                                i + 1,
                                skipped[i] == 0 ? "nothing in any file; check its old"
                                                : "only in files left out");
        }
    }
    list += rest;
    if (job.dry) {
        done.result = ok(std::format(
            "dry run: {} replacements in {} files, +{} −{}; nothing written{}\nThe same call "
            "without dry_run applies it, to every file or none.",
            total,
            changed.count(),
            added,
            removed,
            list));
        return done;
    }
    if (stop.stop_requested()) {
        return std::unexpected(std::string("cancelled; no file was changed"));
    }
    auto written = batch.commit();
    if (!written) {
        return std::unexpected(written.error());
    }
    done.result = ok(std::format("ok: {} replacements in {} files, +{} −{}{}",
                                 total,
                                 changed.count(),
                                 added,
                                 removed,
                                 list));
    for (std::size_t i = 0; i < written->size(); ++i) {
        done.files[i].written = std::move((*written)[i]);
    }
    return done;
}

boost::asio::awaitable<ToolResult> run_replace(const Args& args, Ctx& ctx) {
    ReplaceJob job;
    job.dry = args.contains("dry_run") && args.at("dry_run").as_bool();
    job.globbed = args.contains("paths");
    job.cwd = ctx.cwd;
    job.scratch = ctx.scratch_dir;
    job.keys = ctx.services.known();
    auto rules = rules_of(args);
    if (!rules) {
        co_return fail(rules.error());
    }
    job.rules = std::move(*rules);
    std::vector<std::filesystem::path> files;
    if (job.globbed) {
        const auto meant = meant_glob(args.at("paths").as_string(), ctx.cwd, ctx.cwd);
        job.what = shown_glob(args.at("paths").as_string(), meant);
        auto roots = glob_roots(meant, ctx);
        if (!roots) {
            co_return fail(roots.error());
        }
        std::error_code ec;
        for (auto& r : *roots) {
            if (r.rest.empty() || !std::filesystem::is_directory(r.root, ec)) {
                continue;
            }
            auto tracked = co_await gitq::tracked_prunables(r.root, ctx);
            if (!tracked) {
                co_return fail(tracked.error());
            }
            r.tracked = std::move(*tracked);
        }
        // Named locals: GCC ICEs on a braced temporary inside co_await.
        auto walk = [roots = *roots,
                     what = job.what,
                     cwd = ctx.cwd,
                     scratch = ctx.scratch_dir,
                     pool = ctx.services.blocking](const std::stop_token& stop) {
            return walk_roots(roots, what, cwd, scratch, pool, stop);
        };
        auto globbed = co_await offload(ctx.services.blocking, std::move(walk));
        if (!globbed) {
            co_return fail(globbed.error());
        }
        files = std::move(*globbed);
        if (files.empty()) {
            const auto hidden = co_await hidden_note(*roots, ctx);
            co_return fail(hidden ? std::format("no files match {}{}", job.what, *hidden)
                                  : hidden.error());
        }
    } else {
        files.push_back(ctx.resolve(args.at("path").as_string()));
        job.what = files.front().string();
    }
    // Every refusal comes before anything is staged: all or nothing. A protected file among a
    // glob's is no refusal: it is left out, and named when it holds a match.
    job.files.reserve(files.size());
    for (auto& f : files) {
        auto refused = edit::refuse_path(f);
        if (refused && !job.globbed) {
            co_return fail(std::move(*refused));
        }
        if (!refused && ctx.may_write) {
            for (const auto& target : edit::write_targets(f)) {
                if (auto allowed = ctx.may_write(target); !allowed) {
                    co_return fail(allowed.error());
                }
            }
        }
        const auto seen = ctx.agent.files.seen_as(f);
        job.files.push_back({.path = std::move(f),
                             .seen = seen,
                             .refused = std::move(refused).value_or(std::string())});
    }
    auto work = [job = std::move(job), &locks = ctx.services.locks](const std::stop_token& stop) {
        return replace_files(locks, job, stop);
    };
    auto done = co_await offload(ctx.services.blocking, std::move(work));
    if (!done) {
        co_return fail(done.error());
    }
    recorded(ctx, *done);
    co_return std::move(done->result);
}

boost::asio::awaitable<ToolResult> run_edit(const Args& args, Ctx& ctx) {
    const bool has_path = args.contains("path");
    const bool has_paths = args.contains("paths");
    if (has_path == has_paths) {
        co_return fail("edit needs path (one file) or paths (a glob), not both");
    }
    // One file's literal edits take the same plan with dry_run as without (the ladder, the
    // uniqueness rule): a dry run never approves what the real call then refuses.
    const bool dry = args.contains("dry_run") && args.at("dry_run").as_bool();
    const bool replace_mode =
        has_paths ||
        std::ranges::any_of(args.at("edits").as_array(), [](const boost::json::value& e) {
            const auto* o = e.if_object();
            return o != nullptr && o->contains("regex") && o->at("regex").as_bool();
        });
    if (replace_mode) {
        co_return co_await run_replace(args, ctx);
    }
    const auto path = ctx.resolve(args.at("path").as_string());
    if (auto refused = edit::refuse_path(path)) {
        co_return fail(std::move(*refused));
    }
    if (ctx.may_write) {
        for (const auto& target : edit::write_targets(path)) {
            if (auto allowed = ctx.may_write(target); !allowed) {
                co_return fail(allowed.error());
            }
        }
    }
    auto specs = specs_of(args);
    if (!specs) {
        co_return fail(specs.error());
    }
    // The locked part runs on the blocking pool: a path lock may be held there for minutes (a
    // codemod), and the agent's strand must never wait on it.
    auto work = [&locks = ctx.services.locks,
                 job = EditJob{.path = path,
                               .specs = std::move(*specs),
                               .dry = dry,
                               .seen = ctx.agent.files.seen_as(path),
                               .others = ctx.agent.files.probes(kLookedThrough),
                               .cwd = ctx.cwd,
                               .scratch = ctx.scratch_dir,
                               .keys = ctx.services.known()}](const std::stop_token& stop) {
        return edit_one(locks, job, stop);
    };
    auto done = co_await offload(ctx.services.blocking, std::move(work));
    if (!done) {
        co_return fail(done.error());
    }
    recorded(ctx, *done);
    co_return std::move(done->result);
}

} // namespace

Tool edit_tool() {
    return Tool{
        .name = "edit",
        .description =
            "Replace text in a file you have read. `old` must match exactly once, copied "
            "without the `N: ` prefix, or set all. Every edit matches the file as it was "
            "before the call; all apply or none. `paths`: every match in every file of a glob.",
        .schema = schema(R"json({
            "type": "object",
            "properties": {
                "path": {"type": "string"},
                "paths": {"type": "string", "description": "glob, instead of path"},
                "dry_run": {"type": "boolean", "description": "count, write nothing"},
                "edits": {
                    "type": "array",
                    "minItems": 1,
                    "items": {
                        "type": "object",
                        "properties": {
                            "old": {"type": "string"},
                            "new": {"type": "string"},
                            "all": {"type": "boolean", "description": "replace every match"},
                            "regex": {"type": "boolean", "description": "old is a regex, new may use $1"}
                        },
                        "required": ["old", "new"]
                    }
                }
            },
            "required": ["edits"]
        })json"),
        .run = run_edit,
    };
}

} // namespace lol::tools
