#pragma once

// Compressed bodies for tests of Content-Encoding: raw deflate, zlib-wrapped deflate (RFC 1950)
// and gzip (RFC 1952), made with Beast's zlib port, as a server would send them.

#include "lol/update/gunzip.hpp"

#include <boost/beast/zlib/deflate_stream.hpp>

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

namespace lol::test {

inline std::string deflate_raw(std::string_view data) {
    namespace zlib = boost::beast::zlib;
    zlib::deflate_stream deflater;
    deflater.reset(6, 15, 8, zlib::Strategy::normal);
    std::string out(deflater.upper_bound(data.size()) + 64, '\0');
    zlib::z_params zs;
    zs.next_in = data.data();
    zs.avail_in = data.size();
    zs.next_out = out.data();
    zs.avail_out = out.size();
    boost::system::error_code ec;
    deflater.write(zs, zlib::Flush::finish, ec);
    if (ec && ec != zlib::error::end_of_stream) {
        throw std::runtime_error("deflate: " + ec.message());
    }
    out.resize(zs.total_out);
    return out;
}

namespace detail {

inline void put_le32(std::string& out, std::uint32_t v) {
    for (unsigned shift = 0; shift < 32; shift += 8) {
        out += static_cast<char>((v >> shift) & 0xffU);
    }
}

inline void put_be32(std::string& out, std::uint32_t v) {
    for (int shift = 24; shift >= 0; shift -= 8) {
        out += static_cast<char>((v >> static_cast<unsigned>(shift)) & 0xffU);
    }
}

} // namespace detail

inline std::string gzip(std::string_view data) {
    std::string out{"\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\x03", 10};
    out += deflate_raw(data);
    detail::put_le32(out, update::crc32(data));
    detail::put_le32(out, static_cast<std::uint32_t>(data.size()));
    return out;
}

// What HTTP calls "deflate": the zlib format, a 2-byte header and an Adler-32 trailer.
inline std::string zlib_wrap(std::string_view data) {
    std::uint32_t a = 1;
    std::uint32_t b = 0;
    for (const char c : data) {
        a = (a + static_cast<unsigned char>(c)) % 65521U;
        b = (b + a) % 65521U;
    }
    std::string out{"\x78\x9c", 2};
    out += deflate_raw(data);
    detail::put_be32(out, (b << 16U) | a);
    return out;
}

} // namespace lol::test
