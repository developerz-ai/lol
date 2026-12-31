#include "lol/tools/keys.hpp"

#include "lol/config/scrub.hpp"
#include "lol/tools/fs.hpp"

#include <algorithm>

namespace lol::tools {

Keys::Keys(std::string_view text, const config::Scrubber* known, std::size_t ahead)
    : text_(text), size_(text.size()), known_(known), ahead_(ahead) {
}

Keys::Keys(const MappedFile& file, const config::Scrubber* known, std::size_t ahead)
    : file_(&file), size_(file.size()), known_(known), ahead_(ahead) {
}

std::expected<std::optional<KeySpan>, std::string> Keys::next(std::uint64_t from,
                                                              std::uint64_t to) {
    to = std::min(to, size_);
    while (from < to) {
        if (from < from_ || from >= until_) {
            if (auto searched = search(from); !searched) {
                return std::unexpected(std::move(searched.error()));
            }
        }
        const auto limit = std::min(to, until_);
        const auto key = std::ranges::upper_bound(found_, from, {}, &KeySpan::end);
        if (key != found_.end() && key->begin < limit) {
            return *key;
        }
        from = limit;
    }
    return std::nullopt;
}

std::expected<void, std::string> Keys::search(std::uint64_t from) {
    const std::size_t reach = config::longest_secret(known_);
    const std::uint64_t begin = from - std::min<std::uint64_t>(from, reach);
    const std::size_t bytes = (from - begin) + ahead_ + reach;
    std::string copied;
    if (file_ != nullptr) {
        auto part = file_->copy(begin, bytes);
        if (!part) {
            return std::unexpected(std::move(part.error()));
        }
        copied = std::move(*part);
    }
    const auto part = file_ != nullptr ? std::string_view(copied) : text_.substr(begin, bytes);
    const auto found = config::secrets_in(part, known_);
    std::vector<KeySpan> all;
    std::size_t until = 0; // where the last broken one ends
    for (const auto& span : found.spans) {
        // One may start inside the one before it: a key that ends in the name of a signed
        // parameter, whose value is none to anybody without it.
        // And a private key may stand in a string that starts in a line above.
        const bool broken =
            span.from < until || part.substr(span.from, span.end - span.from).contains('\n');
        until = broken ? span.end : until;
        all.push_back({.begin = begin + span.begin, .end = begin + span.end, .broken = broken});
    }
    for (const auto& span : found.named) {
        all.push_back({.begin = begin + span.begin, .end = begin + span.end});
    }
    std::ranges::sort(all, {}, &KeySpan::begin);
    found_.clear();
    for (const auto& span : all) {
        if (!found_.empty() && span.begin < found_.back().end) { // a key and a header share bytes
            found_.back().end = std::max(found_.back().end, span.end);
            found_.back().broken = found_.back().broken || span.broken;
        } else {
            found_.push_back(span);
        }
    }
    from_ = from;
    until_ = from + ahead_;
    return {};
}

} // namespace lol::tools
