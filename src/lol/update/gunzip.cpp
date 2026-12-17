#include "lol/update/gunzip.hpp"

#include <boost/beast/zlib/inflate_stream.hpp>

#include <array>
#include <cstdint>
#include <format>

namespace lol::update {

namespace {

namespace zlib = boost::beast::zlib;

constexpr std::size_t kTrailer = 8; // CRC-32 and size, little-endian
constexpr unsigned char kFlagHcrc = 0x02;
constexpr unsigned char kFlagExtra = 0x04;
constexpr unsigned char kFlagName = 0x08;
constexpr unsigned char kFlagComment = 0x10;

Error corrupt(std::string_view what) {
    return Error{.code = Code::corrupt,
                 .message = std::format("corrupt download: {}", what),
                 .fix = "lol update"};
}

unsigned char byte_at(std::string_view s, std::size_t i) {
    return static_cast<unsigned char>(s[i]);
}

std::uint32_t le32(std::string_view s, std::size_t i) {
    return static_cast<std::uint32_t>(byte_at(s, i)) |
           (static_cast<std::uint32_t>(byte_at(s, i + 1)) << 8U) |
           (static_cast<std::uint32_t>(byte_at(s, i + 2)) << 16U) |
           (static_cast<std::uint32_t>(byte_at(s, i + 3)) << 24U);
}

// Offset of the deflate stream after the gzip header, or npos when the header is invalid.
std::size_t header_end(std::string_view gz) {
    if (gz.size() < 18 || byte_at(gz, 0) != 0x1f || byte_at(gz, 1) != 0x8b || byte_at(gz, 2) != 8) {
        return std::string_view::npos;
    }
    const unsigned char flags = byte_at(gz, 3);
    std::size_t pos = 10;
    if ((flags & kFlagExtra) != 0) {
        if (pos + 2 > gz.size()) {
            return std::string_view::npos;
        }
        pos += 2 + (static_cast<std::size_t>(byte_at(gz, pos)) |
                    (static_cast<std::size_t>(byte_at(gz, pos + 1)) << 8U));
    }
    for (const unsigned char flag : {kFlagName, kFlagComment}) {
        if ((flags & flag) != 0) {
            const auto nul = gz.find('\0', pos);
            if (nul == std::string_view::npos) {
                return std::string_view::npos;
            }
            pos = nul + 1;
        }
    }
    if ((flags & kFlagHcrc) != 0) {
        pos += 2;
    }
    return pos + kTrailer <= gz.size() ? pos : std::string_view::npos;
}

constexpr std::array<std::uint32_t, 256> kCrcTable = [] {
    std::array<std::uint32_t, 256> table{};
    for (std::uint32_t n = 0; n < 256; ++n) {
        std::uint32_t c = n;
        for (int k = 0; k < 8; ++k) {
            c = (c & 1U) != 0 ? 0xedb88320U ^ (c >> 1U) : c >> 1U;
        }
        table.at(n) = c;
    }
    return table;
}();

// Inflates `deflate`, then eight `filler` bytes after it, into `out`; `produced` is how much came
// out. end_of_stream when the stream ended.
boost::system::error_code
inflate_then(std::string_view deflate, char filler, std::string& out, std::size_t& produced) {
    zlib::inflate_stream inflater;
    zlib::z_params zs;
    zs.next_in = deflate.data();
    zs.avail_in = deflate.size();
    zs.next_out = out.data();
    zs.avail_out = out.size();
    boost::system::error_code ec;
    inflater.write(zs, zlib::Flush::none, ec);
    if (!ec || ec == zlib::error::need_buffers) {
        std::array<char, kTrailer> after{};
        after.fill(filler);
        zs.next_in = after.data();
        zs.avail_in = after.size();
        ec = {};
        inflater.write(zs, zlib::Flush::finish, ec);
    }
    produced = zs.total_out;
    return ec;
}

} // namespace

std::uint32_t crc32(std::string_view data) {
    std::uint32_t c = 0xffffffffU;
    for (const char ch : data) {
        c = kCrcTable.at((c ^ static_cast<unsigned char>(ch)) & 0xffU) ^ (c >> 8U);
    }
    return c ^ 0xffffffffU;
}

std::expected<std::string, Error> gunzip(std::string_view gz, std::size_t max_size) {
    const auto start = header_end(gz);
    if (start == std::string_view::npos) {
        return std::unexpected(corrupt("not a gzip file"));
    }
    const auto trailer = gz.size() - kTrailer;
    const std::uint32_t want_crc = le32(gz, trailer);
    const std::uint32_t want_size = le32(gz, trailer + 4);
    if (want_size > max_size) {
        return std::unexpected(
            corrupt(std::format("{} bytes is over the {} limit", want_size, max_size)));
    }

    // Beast reads ahead of the last code: a stream whose last byte has 0 or 1 spare bits reports
    // its end only with bytes after it (lol 0.1.0 refused its own release so). Filler goes after
    // the deflate bytes, and where the stream ends is proven, not taken from what Beast left over:
    // with zero bits and with one bits after it, it decodes the same; without its last byte, not.
    const auto deflate = gz.substr(start, trailer - start);
    std::string out(want_size, '\0');
    std::size_t produced = 0;
    const auto ec = inflate_then(deflate, '\0', out, produced);
    if (ec != zlib::error::end_of_stream) {
        return std::unexpected(
            corrupt(ec ? ec.message() : "deflate stream is longer than its size"));
    }
    if (produced != want_size) {
        return std::unexpected(corrupt("size does not match the gzip trailer"));
    }
    if (crc32(out) != want_crc) {
        return std::unexpected(corrupt("CRC-32 mismatch"));
    }
    std::string again(want_size, '\0');
    const auto whole = [&](std::string_view bytes, char filler) {
        std::size_t n = 0;
        return inflate_then(bytes, filler, again, n) == zlib::error::end_of_stream &&
               n == want_size && crc32(again) == want_crc;
    };
    if (!whole(deflate, '\xff')) {
        return std::unexpected(corrupt("deflate stream is cut short"));
    }
    const auto shorter = deflate.substr(0, deflate.size() - 1);
    if (whole(shorter, '\0') && whole(shorter, '\xff')) {
        return std::unexpected(corrupt("bytes between the deflate stream and its trailer"));
    }
    return out;
}

} // namespace lol::update
