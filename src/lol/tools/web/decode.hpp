#pragma once

// Content-Encoding (RFC 9110 § 8.4.1) decoded as the body streams in: gzip, deflate (zlib-wrapped
// as the RFC says, or raw as some servers send it) and identity. The output is capped while it
// inflates, so a small body that inflates to gigabytes stops at the cap. Beast's zlib port: lol
// has no zlib dependency.

#include <boost/beast/zlib/inflate_stream.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

namespace lol::tools::web {

enum class Coding : std::uint8_t { identity, gzip, deflate };

// The coding a Content-Encoding header names; an empty header is identity. Anything lol does not
// advertise (br, zstd, stacked codings) is an error that names it.
[[nodiscard]] std::expected<Coding, std::string> coding_of(std::string_view content_encoding);

class BodyDecoder {
public:
    explicit BodyDecoder(Coding coding) : coding_(coding) {}

    // Appends what `in` decodes to onto `out`; an error once `out` would pass `max`.
    [[nodiscard]] std::expected<void, std::string>
    write(std::string_view in, std::string& out, std::size_t max);

    // The body ended: an error unless the compressed stream ended with it.
    [[nodiscard]] std::expected<void, std::string> finish(std::string& out, std::size_t max);

private:
    enum class Stage : std::uint8_t { header, body, done };

    std::expected<void, std::string> inflate(std::string_view in,
                                             std::string& out,
                                             std::size_t max,
                                             boost::beast::zlib::Flush flush);
    [[nodiscard]] std::string_view name() const noexcept;

    Coding coding_;
    Stage stage_ = Stage::header;
    std::string head_;        // bytes held until the gzip or zlib header is whole
    std::size_t trailer_ = 0; // bytes the format puts after the deflate stream
    std::size_t fed_ = 0;     // deflate bytes fed, padding not counted
    std::size_t used_ = 0;    // deflate bytes the stream took, once it ended
    boost::beast::zlib::inflate_stream inflater_;
    boost::beast::zlib::z_params zs_;
};

} // namespace lol::tools::web
