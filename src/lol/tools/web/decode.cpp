#include "lol/tools/web/decode.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <format>

namespace lol::tools::web {

namespace {

namespace zlib = boost::beast::zlib;

constexpr std::size_t kNeedMore = std::string_view::npos; // the header is not whole yet
constexpr std::size_t kMaxHeader = 64UZ * 1024; // a gzip name or comment past this is not a page
constexpr std::size_t kGzipTrailer = 8;         // CRC-32, size
constexpr std::size_t kZlibTrailer = 4;         // Adler-32
constexpr std::size_t kPadding = 8;             // look-ahead Beast needs to see a stream's end

constexpr std::size_t kRecent = 8; // more than the 7 bytes Beast can read ahead
constexpr unsigned char kGzipMagic = 0x1f;
constexpr std::uint32_t kCrcInit = 0xffffffffU;

constexpr unsigned char kFlagHcrc = 0x02;
constexpr unsigned char kFlagExtra = 0x04;
constexpr unsigned char kFlagName = 0x08;
constexpr unsigned char kFlagComment = 0x10;
constexpr unsigned char kFlagReserved = 0xe0;

unsigned char byte_at(std::string_view s, std::size_t i) {
    return static_cast<unsigned char>(s[i]);
}

std::uint32_t le32(std::string_view s, std::size_t at) {
    std::uint32_t v = 0;
    for (std::size_t i = 4; i-- > 0;) {
        v = (v << 8U) | byte_at(s, at + i);
    }
    return v;
}

std::uint32_t be32(std::string_view s, std::size_t at) {
    std::uint32_t v = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        v = (v << 8U) | byte_at(s, at + i);
    }
    return v;
}

constexpr auto kCrcTable = [] {
    constexpr std::uint32_t kPoly = 0xedb88320U; // RFC 1952 § 8, reflected
    std::array<std::uint32_t, 256> table{};
    for (std::uint32_t n = 0; n < table.size(); ++n) {
        std::uint32_t c = n;
        for (int k = 0; k < 8; ++k) {
            c = (c & 1U) != 0 ? kPoly ^ (c >> 1U) : c >> 1U;
        }
        table.at(n) = c;
    }
    return table;
}();

// The running CRC-32 (kept inverted: start at kCrcInit, invert to finish).
std::uint32_t crc32_update(std::uint32_t c, std::string_view data) {
    for (const char ch : data) {
        c = kCrcTable.at((c ^ static_cast<unsigned char>(ch)) & 0xffU) ^ (c >> 8U);
    }
    return c;
}

// RFC 1950 § 8: two sums mod 65521, reduced every 5552 bytes (the most before 32 bits overflow).
std::uint32_t adler32_update(std::uint32_t adler, std::string_view data) {
    constexpr std::uint32_t kBase = 65521;
    constexpr std::size_t kMaxRun = 5552;
    std::uint32_t a = adler & 0xffffU;
    std::uint32_t b = adler >> 16U;
    while (!data.empty()) {
        const auto run = data.substr(0, kMaxRun);
        for (const char ch : run) {
            a += static_cast<unsigned char>(ch);
            b += a;
        }
        a %= kBase;
        b %= kBase;
        data.remove_prefix(run.size());
    }
    return (b << 16U) | a;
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
    // One pass over `in`, member after member: no byte is copied but a header split across writes.
    std::string joined;
    for (;;) {
        switch (stage_) {
        case Stage::rest:
            return {};
        case Stage::done:
            if (in.empty()) {
                return {};
            }
            if (coding_ != Coding::gzip || byte_at(in, 0) != kGzipMagic) {
                stage_ = Stage::rest; // not another member: dropped, as browsers do
                return {};
            }
            stage_ = Stage::header;
            break;
        case Stage::header: {
            if (!head_.empty()) {
                head_.append(in);
                joined = std::move(head_);
                head_.clear();
                in = joined;
            }
            auto start = header_end(in);
            if (!start) {
                return std::unexpected(start.error());
            }
            if (*start == kNeedMore) {
                if (in.size() > kMaxHeader) {
                    return std::unexpected(std::string("gzip body: header too long"));
                }
                head_.assign(in);
                return {};
            }
            begin_member();
            in.remove_prefix(*start);
            break;
        }
        case Stage::body: {
            auto after = inflate(in, out, max, zlib::Flush::none);
            if (!after) {
                return std::unexpected(after.error());
            }
            if (stage_ == Stage::body) {
                return {};
            }
            in.remove_prefix(*after);
            break;
        }
        case Stage::trailer: {
            const auto take = std::min(in.size(), trailer_ - std::min(trailer_, tail_.size()));
            tail_.append(in.substr(0, take));
            in.remove_prefix(take);
            if (tail_.size() < trailer_) {
                return {};
            }
            if (auto r = check_trailer(); !r) {
                return r;
            }
            break;
        }
        }
    }
}

std::expected<std::size_t, std::string> BodyDecoder::header_end(std::string_view h) {
    if (h.empty()) {
        return kNeedMore;
    }
    if (coding_ == Coding::gzip) {
        trailer_ = kGzipTrailer;
        return gzip_header(h);
    }
    if (h.size() < 2) {
        return kNeedMore;
    }
    if (zlib_header(byte_at(h, 0), byte_at(h, 1))) {
        constexpr unsigned char kFlagDict = 0x20;
        if ((byte_at(h, 1) & kFlagDict) != 0) {
            return std::unexpected(std::string("deflate body: needs a preset dictionary"));
        }
        trailer_ = kZlibTrailer;
        return 2;
    }
    trailer_ = 0; // raw deflate, as some servers send it: no header, no trailer
    return 0;
}

void BodyDecoder::begin_member() {
    stage_ = Stage::body;
    check_ = trailer_ == kZlibTrailer ? 1U : kCrcInit;
    size_ = 0;
    recent_.clear();
    tail_.clear();
    inflater_.reset();
    zs_ = {};
}

std::expected<std::size_t, std::string>
BodyDecoder::inflate(std::string_view in, std::string& out, std::size_t max, zlib::Flush flush) {
    constexpr std::size_t kBuffer = 16UZ * 1024;
    std::array<char, kBuffer> buf{};
    const bool real = flush == zlib::Flush::none; // else the padding finish() adds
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
        const std::string_view got(buf.data(), produced);
        out.append(got);
        size_ += static_cast<std::uint32_t>(produced);
        if (trailer_ == kGzipTrailer) {
            check_ = crc32_update(check_, got);
        } else if (trailer_ == kZlibTrailer) {
            check_ = adler32_update(check_, got);
        }
        if (ec == zlib::error::end_of_stream) {
            // The bits Beast read ahead are whole bytes once the last block ended (as in zlib's
            // data_type); those bytes, and the input after them, follow the stream.
            constexpr int kHeldBits = 63;
            const auto held = static_cast<std::size_t>(zs_.data_type & kHeldBits);
            const auto took = in.size() - zs_.avail_in;
            const auto ahead = held / 8;
            const auto earlier = ahead > took ? ahead - took : 0; // read ahead in earlier writes
            if (held % 8 != 0 || earlier > recent_.size() || (!real && took > ahead)) {
                return std::unexpected(std::format("{} body: corrupt end of stream", name()));
            }
            tail_ = recent_.substr(recent_.size() - earlier);
            stage_ = Stage::trailer;
            if (!real) {
                return 0;
            }
            return earlier > 0 ? 0 : took - ahead;
        }
        if (ec && ec != zlib::error::need_buffers) {
            return std::unexpected(std::format("{} body: {}", name(), ec.message()));
        }
        if (ec == zlib::error::need_buffers || (zs_.avail_in == 0 && zs_.avail_out != 0)) {
            if (real) { // all input taken: its last bytes may be the trailer's, read ahead
                recent_.append(in.substr(in.size() - std::min(in.size(), kRecent)));
                recent_.erase(0, recent_.size() - std::min(recent_.size(), kRecent));
            }
            return in.size();
        }
    }
}

std::expected<void, std::string> BodyDecoder::check_trailer() {
    const std::string_view t(tail_);
    if (trailer_ == kGzipTrailer) {
        if (le32(t, 0) != (check_ ^ kCrcInit)) {
            return std::unexpected(std::string("gzip body: CRC-32 mismatch"));
        }
        if (le32(t, 4) != size_) {
            return std::unexpected(std::string("gzip body: size mismatch"));
        }
    } else if (trailer_ == kZlibTrailer && be32(t, 0) != check_) {
        return std::unexpected(std::string("deflate body: Adler-32 mismatch"));
    }
    // Only gzip has members after members; bytes past another format's trailer are dropped.
    stage_ = trailer_ == kGzipTrailer && tail_.size() == trailer_ ? Stage::done : Stage::rest;
    tail_.clear();
    return {};
}

std::expected<void, std::string> BodyDecoder::finish(std::string& out, std::size_t max) {
    if (coding_ == Coding::identity) {
        return {};
    }
    const auto cut = [this] { return std::unexpected(std::format("{} body cut short", name())); };
    switch (stage_) {
    case Stage::done:
    case Stage::rest:
        return {};
    case Stage::header:
        if (head_.empty()) {
            return {}; // nothing was encoded (HEAD, 204, 304), or nothing after the last member
        }
        return cut();
    case Stage::body: {
        // A stream whose last byte has 0 or 1 spare bits ends only with input after it.
        constexpr std::array<char, kPadding> kAfter{};
        if (auto r = inflate({kAfter.data(), kAfter.size()}, out, max, zlib::Flush::finish); !r) {
            return r.error() == over(max) ? std::unexpected(r.error())
                                          : cut(); // the padding is not data: any error is a cut
        }
        if (stage_ != Stage::trailer) {
            return cut();
        }
        break;
    }
    case Stage::trailer:
        break;
    }
    if (tail_.size() < trailer_) {
        return cut();
    }
    return check_trailer();
}

} // namespace lol::tools::web
