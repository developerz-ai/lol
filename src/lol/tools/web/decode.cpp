#include "lol/tools/web/decode.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>

namespace lol::tools::web {

namespace {

namespace zlib = boost::beast::zlib;

constexpr std::size_t kNeedMore = 0;            // a header is never 0 bytes
constexpr std::size_t kMaxHeader = 64UZ * 1024; // a gzip name or comment past this is not a page
constexpr std::size_t kGzipTrailer = 8;         // CRC-32, size
constexpr std::size_t kZlibTrailer = 4;         // Adler-32
constexpr std::size_t kPadding = 8;             // look-ahead Beast needs to see a stream's end

constexpr unsigned char kFlagHcrc = 0x02;
constexpr unsigned char kFlagExtra = 0x04;
constexpr unsigned char kFlagName = 0x08;
constexpr unsigned char kFlagComment = 0x10;
constexpr unsigned char kFlagReserved = 0xe0;

unsigned char byte_at(std::string_view s, std::size_t i) {
    return static_cast<unsigned char>(s[i]);
}

std::string trim_lower(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())) != 0) {
        s.remove_prefix(1);
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())) != 0) {
        s.remove_suffix(1);
    }
    std::string out(s);
    std::ranges::transform(
        out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

std::string over(std::size_t max) {
    return std::format("response body over {} bytes", max);
}

// Where the deflate stream starts after a gzip header (RFC 1952 § 2.3), or kNeedMore.
std::expected<std::size_t, std::string> gzip_header(std::string_view h) {
    constexpr std::string_view kMagic{"\x1f\x8b\x08", 3};
    const auto seen = std::min(h.size(), kMagic.size());
    if (h.substr(0, seen) != kMagic.substr(0, seen)) {
        return std::unexpected(std::string("gzip body: not gzip data"));
    }
    constexpr std::size_t kFixed = 10;
    if (h.size() < kFixed) {
        return kNeedMore;
    }
    const unsigned char flags = byte_at(h, 3);
    if ((flags & kFlagReserved) != 0) {
        return std::unexpected(std::string("gzip body: reserved header flags set"));
    }
    std::size_t pos = kFixed;
    if ((flags & kFlagExtra) != 0) {
        if (pos + 2 > h.size()) {
            return kNeedMore;
        }
        pos += 2 + (static_cast<std::size_t>(byte_at(h, pos)) |
                    (static_cast<std::size_t>(byte_at(h, pos + 1)) << 8U));
    }
    for (const unsigned char flag : {kFlagName, kFlagComment}) {
        if ((flags & flag) == 0) {
            continue;
        }
        const auto nul = pos < h.size() ? h.find('\0', pos) : std::string_view::npos;
        if (nul == std::string_view::npos) {
            return kNeedMore;
        }
        pos = nul + 1;
    }
    if ((flags & kFlagHcrc) != 0) {
        pos += 2;
    }
    return pos <= h.size() ? pos : kNeedMore;
}

// RFC 1950 § 2.2: method 8, window ≤ 32 KB, the check bits.
bool zlib_header(unsigned char cmf, unsigned char flg) {
    constexpr unsigned kMethodMask = 0x0f;
    constexpr unsigned kDeflate = 8;
    constexpr unsigned kMaxWindow = 7;
    constexpr unsigned kCheck = 31;
    return (cmf & kMethodMask) == kDeflate && (cmf >> 4U) <= kMaxWindow &&
           ((static_cast<unsigned>(cmf) << 8U) | flg) % kCheck == 0;
}

} // namespace

std::expected<Coding, std::string> coding_of(std::string_view content_encoding) {
    auto coding = Coding::identity;
    std::size_t start = 0;
    while (start <= content_encoding.size()) {
        auto end = content_encoding.find(',', start);
        if (end == std::string_view::npos) {
            end = content_encoding.size();
        }
        const auto name = trim_lower(content_encoding.substr(start, end - start));
        start = end + 1;
        if (name.empty() || name == "identity") {
            continue;
        }
        std::optional<Coding> next;
        if (name == "gzip" || name == "x-gzip") {
            next = Coding::gzip;
        } else if (name == "deflate") {
            next = Coding::deflate;
        }
        if (!next || coding != Coding::identity) {
            return std::unexpected(
                std::format("unsupported Content-Encoding \"{}\" (lol decodes gzip and deflate)",
                            trim_lower(content_encoding)));
        }
        coding = *next;
    }
    return coding;
}

std::string_view BodyDecoder::name() const noexcept {
    return coding_ == Coding::gzip ? "gzip" : "deflate";
}

std::expected<void, std::string>
BodyDecoder::write(std::string_view in, std::string& out, std::size_t max) {
    if (coding_ == Coding::identity) {
        if (in.size() > max - std::min(max, out.size())) {
            return std::unexpected(over(max));
        }
        out.append(in);
        return {};
    }
    if (stage_ == Stage::done) {
        fed_ += in.size(); // the trailer
        return {};
    }
    if (stage_ == Stage::body) {
        fed_ += in.size();
        return inflate(in, out, max, zlib::Flush::none);
    }
    head_.append(in);
    std::size_t start = 0;
    if (coding_ == Coding::gzip) {
        auto at = gzip_header(head_);
        if (!at) {
            return std::unexpected(at.error());
        }
        if (*at == kNeedMore) {
            if (head_.size() > kMaxHeader) {
                return std::unexpected(std::string("gzip body: header too long"));
            }
            return {};
        }
        start = *at;
        trailer_ = kGzipTrailer;
    } else {
        if (head_.size() < 2) {
            return {};
        }
        if (zlib_header(byte_at(head_, 0), byte_at(head_, 1))) {
            constexpr unsigned char kFlagDict = 0x20;
            if ((byte_at(head_, 1) & kFlagDict) != 0) {
                return std::unexpected(std::string("deflate body: needs a preset dictionary"));
            }
            start = 2;
            trailer_ = kZlibTrailer;
        } // else raw deflate, as some servers send it: no header, no trailer
    }
    stage_ = Stage::body;
    std::string held;
    held.swap(head_);
    const auto rest = std::string_view(held).substr(start);
    fed_ += rest.size();
    return inflate(rest, out, max, zlib::Flush::none);
}

std::expected<void, std::string>
BodyDecoder::inflate(std::string_view in, std::string& out, std::size_t max, zlib::Flush flush) {
    constexpr std::size_t kBuffer = 16UZ * 1024;
    std::array<char, kBuffer> buf{};
    zs_.next_in = in.data();
    zs_.avail_in = in.size();
    for (;;) {
        zs_.next_out = buf.data();
        zs_.avail_out = buf.size();
        boost::system::error_code ec;
        inflater_.write(zs_, flush, ec);
        const auto produced = buf.size() - zs_.avail_out;
        if (produced > max - std::min(max, out.size())) {
            return std::unexpected(over(max));
        }
        out.append(buf.data(), produced);
        if (ec == zlib::error::end_of_stream) {
            // The bits Beast read ahead are whole bytes once the last block ended (as in zlib's
            // data_type); the bytes after them are the trailer.
            constexpr int kHeldBits = 63;
            const auto held = static_cast<std::size_t>(zs_.data_type & kHeldBits);
            if (held % 8 != 0 || held / 8 > zs_.total_in) {
                return std::unexpected(std::format("{} body: corrupt end of stream", name()));
            }
            used_ = zs_.total_in - held / 8;
            stage_ = Stage::done;
            return {};
        }
        if (ec && ec != zlib::error::need_buffers) {
            return std::unexpected(std::format("{} body: {}", name(), ec.message()));
        }
        if (ec == zlib::error::need_buffers || (zs_.avail_in == 0 && zs_.avail_out != 0)) {
            return {}; // all input taken, all output out: wait for more
        }
    }
}

std::expected<void, std::string> BodyDecoder::finish(std::string& out, std::size_t max) {
    if (coding_ == Coding::identity || (stage_ == Stage::header && head_.empty())) {
        return {}; // nothing was encoded: an empty body (HEAD, 204, 304)
    }
    const auto cut = [this] { return std::unexpected(std::format("{} body cut short", name())); };
    if (stage_ == Stage::header) {
        return cut();
    }
    if (stage_ == Stage::body) {
        // A stream whose last byte has 0 or 1 spare bits ends only with input after it.
        constexpr std::array<char, kPadding> kAfter{};
        if (auto r = inflate({kAfter.data(), kAfter.size()}, out, max, zlib::Flush::finish); !r) {
            return r.error() == over(max) ? r
                                          : cut(); // the padding is not data: any error is a cut
        }
        if (stage_ != Stage::done) {
            return cut();
        }
    }
    // The end must lie in what was sent, the format's trailer after it.
    if (used_ > fed_ || fed_ - used_ < trailer_) {
        return cut();
    }
    return {};
}

} // namespace lol::tools::web
