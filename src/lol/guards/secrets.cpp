// Keys and local paths about to become public: in a commit's diff, a commit message, a PR's text.

#include "lol/config/scrub.hpp"
#include "lol/guards/diff.hpp"
#include "lol/guards/guards.hpp"
#include "lol/guards/shell.hpp"
#include "lol/simd/simd.hpp"

#include <algorithm>
#include <array>
#include <bitset>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace lol::guards {

namespace {

std::size_t distinct_bytes(std::string_view body) {
    std::bitset<256> seen;
    for (const char c : body) {
        seen.set(static_cast<unsigned char>(c));
    }
    return seen.count();
}

bool word_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

// The run of characters a key may hold that goes on from a key's start: read once, for all the keys
// that start in it (`sk-sk-sk-…`).
struct KeyRun {
    std::size_t end = 0;
    std::size_t digits = 0; // where the last digit ends, and the last letter
    std::size_t letters = 0;

    KeyRun() = default;

    KeyRun(std::string_view text, std::size_t from) : end(from) {
        for (; end < text.size() && (word_char(text[end]) || text[end] == '-'); ++end) {
            const auto c = static_cast<unsigned char>(text[end]);
            digits = std::isdigit(c) != 0 ? end + 1 : digits;
            letters = std::isalpha(c) != 0 ? end + 1 : letters;
        }
    }
};

// The kind of the first key of config::kKeyShapes in `text`. A documented example (AWS's
// `…EXAMPLE` key) and a placeholder (`sk-xxxx…`) are no key.
std::optional<std::string_view> key_shape_in(std::string_view text) {
    static constexpr std::string_view kExample = "EXAMPLE";
    constexpr std::size_t kLooked = 128; // at a key's start, for characters that differ
    // Every added line of a commit comes by here: what cannot start a key is passed over.
    static const simd::MultiLiteral kStarts([] {
        std::vector<std::string> prefixes;
        for (const auto& s : config::kKeyShapes) {
            prefixes.emplace_back(s.prefix);
        }
        return prefixes;
    }());
    KeyRun run;
    for (auto i = kStarts.find(text); i != simd::kNpos; i = kStarts.find(text, i + 1)) {
        if (i > 0 && word_char(text[i - 1])) {
            continue; // a shape starts a word: "task-…" holds "sk-"
        }
        const config::KeyShape* shape = nullptr;
        for (const auto& s : config::kKeyShapes) {
            if (text.substr(i).starts_with(s.prefix) &&
                (shape == nullptr || s.prefix.size() > shape->prefix.size())) {
                shape = &s;
            }
        }
        if (shape == nullptr) {
            continue;
        }
        if (i >= run.end) {
            run = KeyRun(text, i);
        }
        const auto from = i + shape->prefix.size();
        const auto tail = text.substr(from, run.end - from);
        if (tail.size() < shape->min_tail ||
            (shape->mixed && (run.digits <= from || run.letters <= from)) ||
            distinct_bytes(tail.substr(0, kLooked)) < 8) {
            continue;
        }
        const auto example = tail.rfind(kExample);
        if (example == std::string_view::npos) {
            return shape->kind;
        }
        i = from + example; // the ones before it are examples like this one
    }
    return std::nullopt;
}

constexpr std::string_view kPemKind = "PEM private key";

// Where a PEM private key header ends in `text`, npos when there is none.
std::size_t pem_header_end(std::string_view text) {
    static constexpr std::string_view kBegin = "-----BEGIN ";
    static constexpr std::string_view kEnd = "PRIVATE KEY-----";
    for (auto at = text.find(kBegin); at != std::string_view::npos;
         at = text.find(kBegin, at + 1)) {
        // Any words before the end: `RSA `, `OPENSSH `, `EC `.
        for (auto rest = text.substr(at + kBegin.size());;) {
            if (rest.starts_with(kEnd)) {
                return text.size() - rest.size() + kEnd.size();
            }
            const auto word = rest.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789");
            if (word == 0 || word == std::string_view::npos || rest[word] != ' ') {
                break;
            }
            rest.remove_prefix(word + 1);
        }
    }
    return std::string_view::npos;
}

// A PEM body: a run of 40 base64 characters. A header alone (a parser's constant, a doc) is no
// key.
bool pem_body(std::string_view text) {
    std::size_t run = 0;
    for (const char c : text) {
        run =
            std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '+' || c == '/' ? run + 1 : 0;
        if (run >= 40) {
            return true;
        }
    }
    return false;
}

// A PEM header with no body on its line: a key when the body follows, right away or, encrypted,
// past `Proc-Type:`, `DEK-Info:` and a blank line.
struct PemHeader {
    std::uint64_t line = 0;
    std::uint64_t behind = 0; // in a diff: the number of the line right behind the last one read
    bool encrypted = false;

    [[nodiscard]] bool goes_on(std::string_view next) {
        next.remove_prefix(std::min(next.find_first_not_of(" \t\"'"), next.size()));
        const bool about = next.starts_with("Proc-Type:") || next.starts_with("DEK-Info:");
        encrypted = encrypted || about;
        return about || (encrypted && next.find_first_not_of(" \t\r") == next.npos);
    }
};

} // namespace

bool env_file(std::string_view path) {
    const auto name = basename(path);
    if (name == ".env") {
        return true;
    }
    if (!name.starts_with(".env.")) {
        return false;
    }
    const auto suffix = name.substr(5);
    return suffix != "example" && suffix != "sample" && suffix != "template" && suffix != "dist" &&
           suffix != "test";
}

// The secret checks of one diff, fed a line at a time: the hits found so far, no diff text kept.
class SecretScanner::Impl {
public:
    explicit Impl(const config::Scrubber* known)
        : reader_([this](const DiffLine& added) { on_line(added); },
                  [this](const FileHeader& f) {
                      // A .env git already has is judged by what is added to it, like any file.
                      if (!f.deleted && f.added && env_file(f.path)) {
                          add(f.path, 0, ".env file");
                      }
                  })
        , known_(known) {}

    void line(std::string_view l) { reader_.line(l); }

    // A part of a line too long to hold; `first`: it holds the line's start.
    void part(char marker, std::string_view text, bool first) {
        if (marker != '+') {
            return;
        }
        if (!first) {
            if (known_ != nullptr && known_->holds_literal(text)) {
                add(reader_.file(), reader_.next_line(), "configured API key");
            }
            // By its shape a key starts a word, and a word cut in two starts none: it was whole in
            // the part before.
            text.remove_prefix(
                static_cast<std::size_t>(std::ranges::find_if_not(text, word_char) - text.begin()));
        }
        look_at(reader_.file(), reader_.next_line(), text);
        pem_.reset();
    }

    // Its end: it counts as the line it was, by its first character alone, so the hunk numbering
    // stays right.
    void end_of_long(char marker) { reader_.line(std::string_view(&marker, 1)); }

    std::vector<SecretHit> finish() {
        reader_.finish();
        return std::move(hits_);
    }

private:
    // Hits come in diff order, so a repeat of (file, line, kind) can only sit among the last hits
    // of that same line: only those are compared, never the whole list.
    void add(std::string_view file, std::uint64_t line, std::string_view kind) {
        bool dup = false;
        for (auto h = hits_.rbegin(); h != hits_.rend() && h->file == file && h->line == line;
             ++h) {
            dup = dup || h->kind == kind;
        }
        if (!dup) {
            hits_.push_back(
                SecretHit{.file = std::string(file), .line = line, .kind = std::string(kind)});
        }
    }

    void on_line(const DiffLine& added) {
        if (added.kind != '+') {
            return;
        }
        if (pem_ && (pem_->first != added.file || pem_->second.behind++ != added.line)) {
            pem_.reset();
        }
        if (pem_ && pem_body(added.text)) {
            add(added.file, pem_->second.line, kPemKind);
        }
        if (pem_ && !pem_->second.goes_on(added.text)) {
            pem_.reset();
        }
        look_at(added.file, added.line, added.text);
    }

    void look_at(std::string_view file, std::uint64_t line, std::string_view text) {
        if (const auto kind = key_shape_in(text)) {
            add(file, line, *kind);
        }
        if (known_ != nullptr && known_->holds_literal(text)) {
            add(file, line, "configured API key");
        }
        if (const auto end = pem_header_end(text); end != std::string_view::npos) {
            if (pem_body(text.substr(end))) {
                add(file, line, kPemKind); // "…-----\nMIIE…" in one string
            } else {
                pem_.emplace(std::string(file), PemHeader{.line = line, .behind = line + 1});
            }
        }
    }

    using OnLine = std::function<void(const DiffLine&)>;
    using OnFile = std::function<void(const FileHeader&)>;
    DiffReader<OnLine, OnFile> reader_;
    std::vector<SecretHit> hits_;
    const config::Scrubber* known_;
    std::optional<std::pair<std::string, PemHeader>> pem_; // the last one, and its file
};

SecretScanner::SecretScanner(const config::Scrubber* known) : impl_(std::make_unique<Impl>(known)) {
}

SecretScanner::~SecretScanner() = default;

void SecretScanner::feed(std::string_view chunk) {
    while (!chunk.empty()) {
        const auto nl = chunk.find('\n');
        const auto piece = chunk.substr(0, nl);
        const bool ends = nl != std::string_view::npos;
        if (ends && partial_.empty() && !overlong_ && piece.size() <= kMaxLine) {
            impl_->line(piece); // whole in this chunk: nothing to hold
            chunk.remove_prefix(nl + 1);
            continue;
        }
        const auto taken = std::min(piece.size(), kMaxLine - partial_.size());
        partial_ += piece.substr(0, taken);
        chunk.remove_prefix(taken);
        if (ends && taken == piece.size()) {
            chunk.remove_prefix(1);
            end_line();
        } else if (partial_.size() == kMaxLine) {
            check_part();
        }
    }
}

// partial_ is full and its line goes on.
void SecretScanner::check_part() {
    marker_ = overlong_ ? marker_ : partial_.front();
    impl_->part(marker_, partial_, !overlong_);
    overlong_ = true;
    partial_.erase(0, partial_.size() - kOverlap);
}

void SecretScanner::end_line() {
    if (overlong_) {
        impl_->part(marker_, partial_, false);
        impl_->end_of_long(marker_);
        overlong_ = false;
        partial_.shrink_to_fit(); // the memory goes back now, not at the end of the diff
    } else {
        impl_->line(partial_);
    }
    partial_.clear();
}

std::vector<SecretHit> SecretScanner::finish() && {
    if (overlong_ || !partial_.empty()) {
        end_line();
    }
    return impl_->finish();
}

std::vector<SecretHit> scan_diff(std::string_view unified_diff, const config::Scrubber* known) {
    SecretScanner scanner(known);
    scanner.feed(unified_diff);
    return std::move(scanner).finish();
}

namespace {

std::string listed(const std::vector<SecretHit>& hits) {
    std::string out;
    for (const auto& h : hits) {
        out += h.line == 0 ? std::format("- {}: {}\n", h.file, h.kind)
                           : std::format("- {}:{}: {}\n", h.file, h.line, h.kind);
    }
    return out;
}

constexpr std::string_view kMoveOut =
    "move the value to an env var or secret store, `git restore --staged <file>`, add files that "
    "must never be committed (like .env) to .gitignore, then commit again. A made-up key in a test "
    "or a doc: put EXAMPLE in it, or build it from two strings.";

} // namespace

Verdict secrets_verdict(const std::vector<SecretHit>& hits) {
    if (hits.empty()) {
        return Allow{};
    }
    return Redirect{std::format(
        "refused: this commit would add secrets to git:\n{}fix: {}", listed(hits), kMoveOut)};
}

std::string secrets_pushed(const std::vector<SecretHit>& hits, std::string_view way_back) {
    return std::format(
        "refused: this push would publish secrets:\n{}fix: {}{}", listed(hits), way_back, kMoveOut);
}

Verdict check_commit_diff(std::string_view unified_diff) {
    return secrets_verdict(scan_diff(unified_diff));
}

namespace {

// `/home/<name>` with nothing under it: a home of this machine's, or a web route (a feed or a
// settings page under `/home` or `/Users`) that only starts like one.
bool local_home(std::string_view name) {
    const auto user = [](const char* var) {
        const char* v = std::getenv(var); // NOLINT(concurrency-mt-unsafe): never set after start
        return v == nullptr ? std::string_view() : std::string_view(v);
    };
    std::error_code ec;
    return name == user("USER") || name == basename(user("HOME")) ||
           std::filesystem::is_directory(std::filesystem::path("/home") / name, ec) ||
           std::filesystem::is_directory(std::filesystem::path("/Users") / name, ec);
}

// The next `/home/<name>` or `/Users/<name>` in `line` that starts a path (`docs/home/x` does
// not), at `at` or after: <name>, with `at` moved past it. Empty when there is none.
std::string_view next_home(std::string_view line, std::size_t& at) {
    const auto in_name = [](char c) { return word_char(c) || c == '.' || c == '-'; };
    const auto from = at;
    for (auto i = line.find('/', from); i != std::string_view::npos; i = line.find('/', i + 1)) {
        const auto rest = line.substr(i);
        const std::size_t root = rest.starts_with("/home/")    ? 6
                                 : rest.starts_with("/Users/") ? 7
                                                               : 0;
        if (root == 0 || (i > from && in_name(line[i - 1]))) {
            continue;
        }
        const auto name = rest.substr(root);
        const auto* const end = std::ranges::find_if_not(name, in_name);
        if (end != name.begin()) {
            const auto found = name.substr(0, static_cast<std::size_t>(end - name.begin()));
            at = i + root + found.size();
            return found;
        }
    }
    return {};
}

// An agent's scratch directory: `/tmp/claude-<digits>/`.
bool names_agent_scratch(std::string_view line) {
    static constexpr std::string_view kRoot = "/tmp/claude-";
    for (auto at = line.find(kRoot); at != std::string_view::npos; at = line.find(kRoot, at + 1)) {
        const auto rest = line.substr(at + kRoot.size());
        const auto digits = rest.find_first_not_of("0123456789");
        if (digits != 0 && digits != std::string_view::npos && rest[digits] == '/') {
            return true;
        }
    }
    return false;
}

} // namespace

namespace {

std::optional<std::string>
scan_text(std::string_view text, const config::Scrubber* known, bool paths_too) {
    // A home dir with a real user name. The accounts of CI, cloud and container images (a
    // Dockerfile's WORKDIR under /home) are nobody's, and docs have their placeholders.
    static constexpr std::array<std::string_view, 20> kPlaceholder{
        "runner",  "user",      "app",      "you",      "me",      "node",      "ubuntu",
        "debian",  "vscode",    "circleci", "ec2-user", "git",     "linuxbrew", "jovyan",
        "vagrant", "codespace", "gitpod",   "builder",  "nonroot", "username"};
    const auto secret = [](std::size_t n, std::string_view kind) {
        return std::format(
            "refused: line {} holds a secret ({}); remove it and send again", n, kind);
    };
    std::size_t n = 0;
    std::optional<PemHeader> pem;
    for (const auto line : std::views::split(text, '\n')) {
        ++n;
        const std::string_view l(line.begin(), line.end());
        if (pem && pem_body(l)) {
            return secret(pem->line, kPemKind);
        }
        if (pem && !pem->goes_on(l)) {
            pem.reset();
        }
        if (const auto kind = key_shape_in(l)) {
            return secret(n, *kind);
        }
        if (known != nullptr && known->holds_literal(l)) {
            return secret(n, "configured API key");
        }
        if (const auto end = pem_header_end(l); end != std::string_view::npos) {
            if (pem_body(l.substr(end))) {
                return secret(n, kPemKind);
            }
            pem = PemHeader{.line = n};
        }
        if (!paths_too) {
            continue;
        }
        std::size_t at = 0;
        for (auto name = next_home(l, at); !name.empty(); name = next_home(l, at)) {
            const bool deeper = at + 1 < l.size() && l[at] == '/' &&
                                std::isspace(static_cast<unsigned char>(l[at + 1])) == 0;
            if (std::ranges::find(kPlaceholder, name) == kPlaceholder.end() &&
                (deeper || local_home(name))) {
                return std::format("refused: line {} names a local home directory. Use a "
                                   "repo-relative path, or drop the local output, and send again",
                                   n);
            }
        }
        if (names_agent_scratch(l)) {
            return std::format("refused: line {} names a local scratch path. Drop it and send "
                               "again",
                               n);
        }
    }
    return std::nullopt;
}

} // namespace

std::optional<std::string> scan_public_text(std::string_view text, const config::Scrubber* known) {
    return scan_text(text, known, true);
}

std::optional<std::string> scan_secrets(std::string_view text, const config::Scrubber* known) {
    return scan_text(text, known, false);
}

} // namespace lol::guards
