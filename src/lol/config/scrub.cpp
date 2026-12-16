#include "lol/config/scrub.hpp"

#include <algorithm>
#include <array>
#include <deque>
#include <limits>

namespace lol::config {

namespace {

constexpr std::uint32_t kNone = std::numeric_limits<std::uint32_t>::max();

// A stream holds back at most this much of an unfinished key shape before it gives up waiting.
constexpr std::size_t kMaxHold = std::size_t{64} * 1024;

// A PEM header line ends within this many bytes of its BEGIN marker.
constexpr std::size_t kMaxPemHeader = 128;

struct Shape {
    std::string_view prefix;
    std::size_t min_tail;
    bool mixed; // random keys of this kind always mix digits and letters
};

constexpr std::array kShapes{
    // OpenAI, Anthropic (sk-ant-), OpenRouter (sk-or-): the digit+letter rule spares prose like
    // "sk-learn-is-a-python-library-name".
    Shape{.prefix = "sk-", .min_tail = 16, .mixed = true},
    Shape{.prefix = "mar_live_", .min_tail = 8, .mixed = true}, // multi-ai-router
    // GitHub: personal, OAuth, user, server, refresh tokens are 36 random alphanumerics.
    Shape{.prefix = "ghp_", .min_tail = 36, .mixed = false},
    Shape{.prefix = "gho_", .min_tail = 36, .mixed = false},
    Shape{.prefix = "ghu_", .min_tail = 36, .mixed = false},
    Shape{.prefix = "ghs_", .min_tail = 36, .mixed = false},
    Shape{.prefix = "ghr_", .min_tail = 36, .mixed = false},
    Shape{.prefix = "github_pat_", .min_tail = 30, .mixed = false},
};

constexpr std::string_view kPemBegin = "-----BEGIN ";
constexpr std::string_view kPemEnd = "-----END ";
constexpr std::string_view kPemDashes = "-----";

bool is_word(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

bool is_tail(char c) {
    return is_word(c) || c == '-';
}

bool is_digit(char c) {
    return c >= '0' && c <= '9';
}

bool is_letter(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

using Edge = std::pair<unsigned char, std::uint32_t>;

} // namespace

Scrubber::Scrubber(std::span<const std::string> secrets) {
    std::vector<std::string> texts; // every pattern's text, for the start prefilter
    nodes_.emplace_back();
    for (const auto& secret : secrets) {
        if (secret.size() >= kMinSecretLength) {
            texts.push_back(secret);
            add(secret,
                Pattern{
                    .length = secret.size(), .kind = Kind::literal, .min_tail = 0, .mixed = false});
        }
    }
    for (const auto& shape : kShapes) {
        texts.emplace_back(shape.prefix);
        add(shape.prefix,
            Pattern{.length = shape.prefix.size(),
                    .kind = Kind::shape,
                    .min_tail = shape.min_tail,
                    .mixed = shape.mixed});
    }
    texts.emplace_back(kPemBegin);
    add(kPemBegin,
        Pattern{.length = kPemBegin.size(), .kind = Kind::pem, .min_tail = 0, .mixed = false});
    link();
    starts_ = simd::MultiLiteral(texts);
}

void Scrubber::add(std::string_view text, Pattern pattern) {
    std::uint32_t node = 0;
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        auto next = child(node, byte);
        if (next == kNone) {
            next = static_cast<std::uint32_t>(nodes_.size());
            auto& edges = nodes_.at(node).next;
            edges.insert(std::ranges::lower_bound(edges, byte, {}, &Edge::first), Edge{byte, next});
            const auto depth = nodes_.at(node).depth + 1;
            nodes_.emplace_back().depth = depth;
        }
        node = next;
        if (pattern.kind == Kind::literal) {
            nodes_.at(node).starts_literal = true;
        }
    }
    auto& end = nodes_.at(node);
    if (pattern.kind == Kind::literal) {
        end.longest_literal = std::max(end.longest_literal, pattern.length);
    } else {
        end.specials.push_back(static_cast<std::uint32_t>(patterns_.size()));
    }
    patterns_.push_back(pattern);
    longest_ = std::max(longest_, text.size());
}

std::uint32_t Scrubber::child(std::uint32_t node, unsigned char byte) const {
    const auto& edges = nodes_.at(node).next;
    const auto it = std::ranges::lower_bound(edges, byte, {}, &Edge::first);
    return (it != edges.end() && it->first == byte) ? it->second : kNone;
}

// Breadth-first: fail links, the longest literal per state, links to shape/PEM states.
void Scrubber::link() {
    std::deque<std::uint32_t> queue;
    auto& root = nodes_.at(0);
    root.special_link = kNone;
    for (const auto& [byte, next] : root.next) {
        nodes_.at(next).fail = 0;
        queue.push_back(next);
    }
    while (!queue.empty()) {
        const auto node = queue.front();
        queue.pop_front();
        const auto fail = nodes_.at(node).fail;
        auto& here = nodes_.at(node);
        here.longest_literal = std::max(here.longest_literal, nodes_.at(fail).longest_literal);
        here.special_link = !here.specials.empty() ? node : nodes_.at(fail).special_link;
        for (const auto& [byte, next] : nodes_.at(node).next) {
            nodes_.at(next).fail = node == 0 ? 0 : step(fail, byte);
            queue.push_back(next);
        }
    }
}

std::uint32_t Scrubber::step(std::uint32_t node, unsigned char byte) const {
    while (true) {
        if (const auto next = child(node, byte); next != kNone) {
            return next;
        }
        if (node == 0) {
            return 0;
        }
        node = nodes_.at(node).fail;
    }
}

std::size_t Scrubber::literal_prefix(std::string_view text) const {
    std::uint32_t node = 0;
    for (const char c : text) {
        node = step(node, static_cast<unsigned char>(c));
    }
    // The state is the longest suffix that is a prefix of any pattern; its fail chain holds the
    // shorter ones, longest first.
    for (; node != 0; node = nodes_.at(node).fail) {
        if (nodes_.at(node).starts_literal) {
            return nodes_.at(node).depth;
        }
    }
    return 0;
}

Scrubber::Found Scrubber::find(std::string_view text, char before) const {
    Found found;
    std::vector<Span> spans;
    std::size_t shape_until = 0; // a shape span already covers text before this
    std::size_t pem_until = 0;   // a PEM span already covers text before this
    const auto mark_open = [&](std::size_t from) {
        found.open_from = found.open ? std::min(found.open_from, from) : from;
        found.open = true;
    };

    // The current run of tail characters, scanned once however many prefixes fall inside it.
    constexpr auto kNoPos = std::string_view::npos;
    std::size_t run_begin = kNoPos;
    std::size_t run_end = 0;
    std::size_t last_digit = kNoPos;
    std::size_t last_letter = kNoPos;
    const auto tail_run = [&](std::size_t from) {
        if (run_begin != kNoPos && from >= run_begin && from <= run_end) {
            return;
        }
        run_begin = from;
        run_end = from;
        last_digit = kNoPos;
        last_letter = kNoPos;
        while (run_end < text.size() && is_tail(text[run_end])) {
            if (is_digit(text[run_end])) {
                last_digit = run_end;
            } else if (is_letter(text[run_end])) {
                last_letter = run_end;
            }
            ++run_end;
        }
    };

    std::uint32_t node = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (node == 0) {
            // At the root no match is under way, and one can only start where the prefilter
            // says a pattern may (exact: every pattern start is a candidate).
            i = starts_.find(text, i);
            if (i == simd::kNpos) {
                break;
            }
        }
        node = step(node, static_cast<unsigned char>(text[i]));
        const auto& state = nodes_.at(node);
        if (state.longest_literal > 0) {
            // Shorter literals ending here lie inside this one.
            spans.push_back(Span{.begin = i + 1 - state.longest_literal, .end = i + 1});
        }
        for (auto at = state.special_link; at != kNone;
             at = at == 0 ? kNone : nodes_.at(nodes_.at(at).fail).special_link) {
            for (const auto id : nodes_.at(at).specials) {
                const auto& pattern = patterns_.at(id);
                const std::size_t begin = i + 1 - pattern.length;
                if (pattern.kind == Kind::shape) {
                    if (begin < shape_until) {
                        continue; // inside a redacted run: its tail ends where that one ends
                    }
                    // A shape starts a word: "task-…" holds "sk-" but is no key.
                    if (is_word(begin > 0 ? text[begin - 1] : before)) {
                        continue;
                    }
                    tail_run(i + 1);
                    if (run_end == text.size()) {
                        mark_open(begin);
                    }
                    const bool mixed = last_digit != kNoPos && last_digit > i &&
                                       last_letter != kNoPos && last_letter > i;
                    if (run_end - (i + 1) >= pattern.min_tail && (!pattern.mixed || mixed)) {
                        spans.push_back(Span{.begin = begin, .end = run_end});
                        shape_until = run_end;
                    }
                    continue;
                }
                // PEM: "-----BEGIN … PRIVATE KEY-----" through its "-----END …-----", even when a
                // key shape's tail swallowed the leading dashes.
                if (begin < pem_until) {
                    continue;
                }
                const auto header = text.substr(i + 1, kMaxPemHeader);
                const auto header_end = header.find(kPemDashes);
                if (header_end == std::string_view::npos) {
                    if (header.size() < kMaxPemHeader) {
                        mark_open(begin); // the header may still arrive
                    }
                    continue;
                }
                if (header.substr(0, header_end).find("PRIVATE KEY") == std::string_view::npos) {
                    continue;
                }
                const auto body = i + 1 + header_end + kPemDashes.size();
                const auto end_marker = text.find(kPemEnd, body);
                const auto close = end_marker == std::string_view::npos
                                       ? std::string_view::npos
                                       : text.find(kPemDashes, end_marker + kPemEnd.size());
                std::size_t end = text.size();
                if (close == std::string_view::npos) {
                    if (!found.pem_open) {
                        found.pem_open = true;
                        found.pem_from = begin;
                    }
                } else {
                    end = close + kPemDashes.size();
                }
                spans.push_back(Span{.begin = begin, .end = end});
                pem_until = end;
            }
        }
    }

    std::ranges::sort(spans, {}, &Span::begin);
    for (const auto& span : spans) {
        if (!found.spans.empty() && span.begin <= found.spans.back().end) {
            found.spans.back().end = std::max(found.spans.back().end, span.end);
        } else {
            found.spans.push_back(span);
        }
    }
    return found;
}

std::string Scrubber::scrub(std::string_view text, char before) const {
    const auto found = find(text, before);
    if (found.spans.empty()) {
        return std::string{text};
    }
    std::string out;
    out.reserve(text.size());
    std::size_t at = 0;
    for (const auto& span : found.spans) {
        out.append(text.substr(at, span.begin - at));
        out.append(kRedacted);
        at = span.end;
    }
    out.append(text.substr(at));
    return out;
}

namespace {

// `cut`, or the start of the UTF-8 character it would split (or that is still arriving at the end
// of `text`). Bytes that cannot become a character hold nothing back, so it moves 3 bytes at most.
std::size_t character_start(std::string_view text, std::size_t cut) {
    for (std::size_t back = 1; back <= std::min<std::size_t>(cut, 3); ++back) {
        const auto byte = static_cast<unsigned char>(text[cut - back]);
        if ((byte & 0xC0U) == 0x80U) {
            continue; // a continuation byte: its lead is further back
        }
        const std::size_t length = byte >= 0xF0U ? 4 : byte >= 0xE0U ? 3 : byte >= 0xC0U ? 2 : 1;
        return length > back ? cut - back : cut;
    }
    return cut;
}

} // namespace

std::string ScrubStream::push(std::string_view chunk) {
    pending_.append(chunk);
    return drain(false);
}

std::string ScrubStream::finish() {
    return drain(true);
}

std::size_t ScrubStream::unseen_from(const Scrubber::Found& found, std::size_t at) const {
    // Everything from `at` is about to be dropped unseen, so a configured key that started
    // before it and would end in it can never be matched: redact its start too.
    auto from = at - scrubber_->literal_prefix(std::string_view{pending_}.substr(0, at));
    for (const auto& span : found.spans) {
        if (span.begin < from && span.end > from) {
            from = span.begin; // never cut a span in half
        }
    }
    return from;
}

void ScrubStream::emit(std::size_t n, std::string& out) {
    if (n == 0) {
        return;
    }
    out += scrubber_->scrub(std::string_view{pending_}.substr(0, n), before_);
    before_ = pending_.at(n - 1);
    pending_.erase(0, n);
}

std::string ScrubStream::drain(bool final) {
    std::string out;
    while (true) {
        if (mode_ == Mode::pem_body) {
            // Drop the key body; keep only what could be its END line (bounded, so a body that
            // never closes is never retained).
            const auto end_marker = pending_.find(kPemEnd);
            if (end_marker == std::string::npos) {
                const auto keep = final ? 0 : std::min(pending_.size(), kPemEnd.size() - 1);
                pending_.erase(0, pending_.size() - keep);
                return out;
            }
            const auto close = pending_.find(kPemDashes, end_marker + kPemEnd.size());
            if (close != std::string::npos && close - end_marker <= kMaxPemHeader) {
                pending_.erase(0, close + kPemDashes.size());
                before_ = '-';
                mode_ = Mode::text;
                continue;
            }
            if (close == std::string::npos && pending_.size() - end_marker <= kMaxPemHeader &&
                !final) {
                pending_.erase(0, end_marker); // the footer may still be arriving
                return out;
            }
            pending_.erase(0, end_marker + kPemEnd.size()); // not a footer: keep looking
            continue;
        }
        if (mode_ == Mode::key_tail) {
            // The rest of a key shape that outgrew the hold: drop it, not a byte is shown. Only a
            // real delimiter ends it, or a PEM header ("-----BEGIN "), which must still be seen.
            std::size_t at = 0;
            bool wait_for_more = false;
            while (at < pending_.size() && is_tail(pending_[at])) {
                if (pending_[at] == '-') {
                    const auto rest = std::string_view{pending_}.substr(at, kPemBegin.size());
                    if (rest == kPemBegin) {
                        break;
                    }
                    if (!final && at + rest.size() == pending_.size() &&
                        kPemBegin.starts_with(rest)) {
                        wait_for_more = true; // maybe the start of "-----BEGIN "
                        break;
                    }
                }
                ++at;
            }
            pending_.erase(0, at);
            if (pending_.empty() || wait_for_more) {
                return out; // still in the tail
            }
            mode_ = Mode::text;
            continue;
        }
        if (final) {
            emit(pending_.size(), out);
            return out;
        }

        const auto found = scrubber_->find(pending_, before_);
        if (found.pem_open) {
            // A private key header: show the redaction now, drop the body as it streams in.
            const auto from = unseen_from(found, found.pem_from);
            emit(from, out);
            out.append(kRedacted);
            // The body loop finds its END, even half of one.
            pending_.erase(0, found.pem_from - from + kPemBegin.size());
            mode_ = Mode::pem_body;
            continue;
        }
        // A literal or shape prefix may be cut in half at the end of the chunk; a complete span
        // is never cut in half.
        const auto hold = scrubber_->longest_pattern() - 1;
        const auto settle = [&](std::size_t cut) {
            for (const auto& span : found.spans) {
                if (span.begin < cut && span.end > cut) {
                    return span.begin;
                }
            }
            return cut;
        };
        std::size_t cut = pending_.size() > hold ? pending_.size() - hold : 0;
        if (found.open) {
            cut = std::min(cut, found.open_from);
        }
        cut = settle(character_start(pending_, cut));
        // Only an unfinished key shape holds without bound; a held literal is at most `hold`, and
        // a complete span crossing the cut is at most its own length.
        if (found.open && pending_.size() - cut > std::max(kMaxHold, hold)) {
            if (!found.spans.empty() && found.spans.back().end == pending_.size()) {
                // A key shape too long to hold: redact what is here, drop the rest of its tail.
                emit(unseen_from(found, found.spans.back().begin), out);
                out.append(kRedacted);
                before_ = pending_.back();
                pending_.clear();
                mode_ = Mode::key_tail;
                return out;
            }
            // Not (yet) a key: let it go, but never the last `hold` bytes.
            cut = settle(character_start(pending_, pending_.size() - hold));
        }
        emit(cut, out);
        return out;
    }
}

} // namespace lol::config
