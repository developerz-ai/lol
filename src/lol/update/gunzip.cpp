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

struct Inflated {
    boost::system::error_code ec; // end_of_stream when the stream ended
    std::size_t produced = 0;     // bytes written to `out`
    std::size_t used = 0;         // input bytes the stream itself took, look-ahead not counted
};

// Inflates `deflate` into `out`, then eight zero bytes after it: Beast reads ahead of the last
// code, and a stream whose last byte has 0 or 1 spare bits reports its end only with input after
// it (lol 0.1.0 refused its own release so). Where the stream really ended comes from the bits
// Beast still holds (`data_type`, as in zlib: a whole number of bytes once the last block ended).
Inflated inflate(std::string_view deflate, std::string& out) {
    zlib::inflate_stream inflater;
    zlib::z_params zs;
    zs.next_in = deflate.data();
    zs.avail_in = deflate.size();
    zs.next_out = out.data();
    zs.avail_out = out.size();
    boost::system::error_code ec;
    inflater.write(zs, zlib::Flush::none, ec);
    if (!ec || ec == zlib::error::need_buffers) {
        const std::array<char, kTrailer> after{};
        zs.next_in = after.data();
        zs.avail_in = after.size();
        ec = {};
        inflater.write(zs, zlib::Flush::finish, ec);
    }
    constexpr int kHeldBits = 63; // the low bits of data_type
    const auto held = static_cast<std::size_t>(zs.data_type & kHeldBits);
    return Inflated{.ec = ec,
                    .produced = zs.total_out,
                    .used = held % 8 == 0 && held / 8 <= zs.total_in ? zs.total_in - held / 8
                                                                     : std::size_t{0}};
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

    const auto deflate = gz.substr(start, trailer - start);
    std::string out(want_size, '\0');
    const auto got = inflate(deflate, out);
    if (got.ec != zlib::error::end_of_stream) {
        return std::unexpected(
            corrupt(got.ec ? got.ec.message() : "deflate stream is longer than its size"));
    }
    if (got.used != deflate.size()) {
        return std::unexpected(corrupt(got.used > deflate.size()
                                           ? "deflate stream is cut short"
                                           : "bytes between the deflate stream and its trailer"));
    }
    if (got.produced != want_size) {
        return std::unexpected(corrupt("size does not match the gzip trailer"));
    }
    if (crc32(out) != want_crc) {
        return std::unexpected(corrupt("CRC-32 mismatch"));
    }
    return out;
}

} // namespace lol::update
