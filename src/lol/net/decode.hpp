#pragma once

// Content-Encoding (RFC 9110 § 8.4.1) decoded as the body streams in: gzip, deflate (zlib-wrapped
// as the RFC says, or raw as some servers send it) and identity. The output is capped while it
// inflates, so a small body that inflates to gigabytes stops at the cap. Every gzip member is
// decoded (RFC 1952 § 2.2), and each trailer is checked against what it decoded to (CRC-32 and
// size, or Adler-32); bytes after the last member that start no other are dropped, as browsers do.
// Beast's zlib port: lol has no zlib dependency.

#include "lol/net/error.hpp"

#include <boost/beast/zlib/inflate_stream.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

namespace lol::net {

enum class Coding : std::uint8_t { identity, gzip, deflate };

// The coding a Content-Encoding header names; an empty header is identity. Anything lol does not
// advertise (br, zstd, stacked codings) is an error that names it.
[[nodiscard]] std::expected<Coding, Error> coding_of(std::string_view content_encoding);

class BodyDecoder {
public:
    explicit BodyDecoder(Coding coding) : coding_(coding) {}

    // Appends what `in` decodes to onto `out`; Code::too_large once `out` would pass `max`,
    // Code::protocol when the bytes are not what the coding says.
    [[nodiscard]] std::expected<void, Error>
    write(std::string_view in, std::string& out, std::size_t max);

    // The body ended: an error unless the compressed stream ended with it.
    [[nodiscard]] std::expected<void, Error> finish(std::string& out, std::size_t max);

private:
    // header → body → trailer → done; done → header when another gzip member follows, else rest.
    enum class Stage : std::uint8_t { header, body, trailer, done, rest };

    // Where the deflate stream starts in a member's first bytes, npos until they are whole; sets
    // trailer_.
    std::expected<std::size_t, Error> header_end(std::string_view head);
    void begin_member();
    // How many bytes of `in` the stream took; when it ended (stage trailer), the rest follow it.
    std::expected<std::size_t, Error> inflate(std::string_view in,
                                              std::string& out,
                                              std::size_t max,
                                              boost::beast::zlib::Flush flush);
    std::expected<void, Error> check_trailer();
    [[nodiscard]] std::string_view name() const noexcept;

    Coding coding_;
    Stage stage_ = Stage::header;
    std::string head_;        // bytes held until the gzip or zlib header is whole
    std::string recent_;      // the last real deflate bytes fed: Beast may have read them ahead
    std::string tail_;        // bytes after the deflate stream: its trailer, then what follows
    std::size_t trailer_ = 0; // bytes the format puts after the deflate stream
    std::uint32_t check_ = 0; // CRC-32 (gzip, pre-inverted) or Adler-32 (zlib) of the member
    std::uint32_t size_ = 0;  // the member's decoded size, mod 2^32
    boost::beast::zlib::inflate_stream inflater_;
    boost::beast::zlib::z_params zs_;
};

} // namespace lol::net
