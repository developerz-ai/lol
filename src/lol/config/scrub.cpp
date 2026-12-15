#include "lol/config/scrub.hpp"

#include <algorithm>
#include <array>
#include <deque>
#include <limits>

namespace lol::config {

namespace {

constexpr std::uint32_t kNone = std::numeric_limits<std::uint32_t>::max();

// A stream never holds back more than this, even inside an unterminated PEM block.
constexpr std::size_t kMaxHold = std::size_t{1024} * 1024;

struct Shape {
    std::string_view prefix;
    std::size_t min_tail;
};

constexpr std::array kShapes{
    Shape{.prefix = "sk-", .min_tail = 16},      // OpenAI, Anthropic (sk-ant-), OpenRouter (sk-or-)
    Shape{.prefix = "mar_live_", .min_tail = 8}, // multi-ai-router
    Shape{.prefix = "ghp_",
          .min_tail = 20}, // GitHub tokens: personal, OAuth, user, server, refresh
    Shape{.prefix = "gho_", .min_tail = 20},
    Shape{.prefix = "ghu_", .min_tail = 20},
    Shape{.prefix = "ghs_", .min_tail = 20},
    Shape{.prefix = "ghr_", .min_tail = 20},
    Shape{.prefix = "github_pat_", .min_tail = 20},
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

} // namespace

Scrubber::Scrubber(std::span<const std::string> secrets) {
    nodes_.emplace_back();
    for (const auto& secret : secrets) {
        if (!secret.empty()) {
            add(secret, Pattern{.length = secret.size(), .kind = Kind::literal, .min_tail = 0});
        }
    }
    for (const auto& shape : kShapes) {
        add(shape.prefix,
            Pattern{
                .length = shape.prefix.size(), .kind = Kind::shape, .min_tail = shape.min_tail});
    }
    add(kPemBegin, Pattern{.length = kPemBegin.size(), .kind = Kind::pem, .min_tail = 0});
    link();
}

void Scrubber::add(std::string_view text, Pattern pattern) {
    std::uint32_t node = 0;
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        auto next = child(node, byte);
        if (next == kNone) {
            next = static_cast<std::uint32_t>(nodes_.size());
            auto& edges = nodes_.at(node).next;
            edges.insert(std::ranges::lower_bound(
                             edges, byte, {}, &std::pair<unsigned char, std::uint32_t>::first),
                         std::pair{byte, next});
            nodes_.emplace_back();
        }
        node = next;
    }
    nodes_.at(node).ends.push_back(static_cast<std::uint32_t>(patterns_.size()));
    patterns_.push_back(pattern);
    longest_ = std::max(longest_, text.size());
}

std::uint32_t Scrubber::child(std::uint32_t node, unsigned char byte) const {
    const auto& edges = nodes_.at(node).next;
    const auto it =
        std::ranges::lower_bound(edges, byte, {}, &std::pair<unsigned char, std::uint32_t>::first);
    return (it != edges.end() && it->first == byte) ? it->second : kNone;
}

// Breadth-first: fail links and output links (Aho–Corasick).
void Scrubber::link() {
    std::deque<std::uint32_t> queue;
    nodes_.at(0).output = nodes_.at(0).ends.empty() ? kNone : 0;
    for (const auto& [byte, next] : nodes_.at(0).next) {
        nodes_.at(next).fail = 0;
        queue.push_back(next);
    }
    while (!queue.empty()) {
        const auto node = queue.front();
        queue.pop_front();
        const auto fail = nodes_.at(node).fail;
        nodes_.at(node).output = !nodes_.at(node).ends.empty() ? node : nodes_.at(fail).output;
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

Scrubber::Found Scrubber::find(std::string_view text) const {
    Found found;
    std::vector<Span> spans;
    std::size_t shape_until = 0; // shape/PEM spans already cover text before this
    const auto mark_open = [&](std::size_t from) {
        found.open_from = found.open ? std::min(found.open_from, from) : from;
        found.open = true;
    };

    std::uint32_t node = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        node = step(node, static_cast<unsigned char>(text[i]));
        for (auto out = nodes_.at(node).output; out != kNone;) {
            for (const auto id : nodes_.at(out).ends) {
                const auto& pattern = patterns_.at(id);
                const std::size_t begin = i + 1 - pattern.length;
                if (pattern.kind == Kind::literal) {
                    spans.push_back(Span{.begin = begin, .end = i + 1});
                    continue;
                }
                if (begin < shape_until) {
                    continue;
                }
                if (pattern.kind == Kind::shape) {
                    // A shape starts a word: "task-…" holds "sk-" but is no key.
                    if (begin > 0 && is_word(text[begin - 1])) {
                        continue;
                    }
                    std::size_t end = i + 1;
                    bool digit = false;
                    bool letter = false;
                    while (end < text.size() && is_tail(text[end])) {
                        digit = digit || is_digit(text[end]);
                        letter = letter || is_letter(text[end]);
                        ++end;
                    }
                    if (end == text.size()) {
                        mark_open(begin);
                    }
                    if (end - (i + 1) >= pattern.min_tail && digit && letter) {
                        spans.push_back(Span{.begin = begin, .end = end});
                        shape_until = end;
                    }
                    continue;
                }
                // PEM: redact "-----BEGIN … PRIVATE KEY-----" through its "-----END …-----".
                const auto header_end = text.find(kPemDashes, i + 1);
                if (header_end == std::string_view::npos) {
                    mark_open(begin);
                    continue;
                }
                if (text.substr(i + 1, header_end - i - 1).find("PRIVATE KEY") ==
                    std::string_view::npos) {
                    continue;
                }
                const auto end_marker = text.find(kPemEnd, header_end + kPemDashes.size());
                const auto close = end_marker == std::string_view::npos
                                       ? std::string_view::npos
                                       : text.find(kPemDashes, end_marker + kPemEnd.size());
                const std::size_t end =
                    close == std::string_view::npos ? text.size() : close + kPemDashes.size();
                if (close == std::string_view::npos) {
                    mark_open(begin);
                }
                spans.push_back(Span{.begin = begin, .end = end});
                shape_until = end;
            }
            out = out == 0 ? kNone : nodes_.at(nodes_.at(out).fail).output;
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

std::string Scrubber::scrub(std::string_view text) const {
    const auto found = find(text);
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

std::string ScrubStream::push(std::string_view chunk) {
    pending_.append(chunk);
    return drain(false);
}

std::string ScrubStream::finish() {
    return drain(true);
}

std::string ScrubStream::drain(bool final) {
    std::size_t cut = pending_.size();
    if (!final) {
        const auto found = scrubber_->find(pending_);
        // A literal or shape prefix may be cut in half at the end of the chunk.
        const auto hold = scrubber_->longest_pattern() - 1;
        cut = pending_.size() > hold ? pending_.size() - hold : 0;
        if (found.open) {
            cut = std::min(cut, found.open_from);
        }
        for (const auto& span : found.spans) {
            if (span.begin < cut && span.end > cut) {
                cut = span.begin;
                break;
            }
        }
        if (pending_.size() - cut > kMaxHold) {
            cut = pending_.size() - kMaxHold;
        }
    }
    auto out = scrubber_->scrub(std::string_view{pending_}.substr(0, cut));
    pending_.erase(0, cut);
    return out;
}

} // namespace lol::config
