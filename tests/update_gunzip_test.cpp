#include "lol/update/gunzip.hpp"

#include "support/update_fakes.hpp"

#include <boost/beast/zlib/inflate_stream.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>
#include <string_view>

using namespace lol::update;

namespace {

// One final fixed-Huffman deflate block (RFC 1951 § 3.2.6) holding `data` as literals.
class FixedBlock {
public:
    explicit FixedBlock(std::string_view data) {
        bits(1, 1); // BFINAL
        bits(1, 2); // BTYPE 01: fixed Huffman
        for (const char ch : data) {
            const auto c = static_cast<unsigned char>(ch);
            if (c < 144) {
                code(0x30U + c, 8);
            } else {
                code(0x190U + c - 144U, 9);
            }
        }
        code(0, 7); // end of block
        spare_ = (8 - used_) % 8;
        if (used_ != 0) {
            out_ += static_cast<char>(acc_);
        }
    }

    [[nodiscard]] const std::string& bytes() const { return out_; }

    // Unused bits in the last byte.
    [[nodiscard]] unsigned spare() const { return spare_; }

private:
    void bits(std::uint32_t value, unsigned count) {
        for (unsigned i = 0; i < count; ++i) {
            push((value >> i) & 1U);
        }
    }

    // Huffman codes go most significant bit first.
    void code(std::uint32_t value, unsigned count) {
        for (unsigned i = count; i-- > 0;) {
            push((value >> i) & 1U);
        }
    }

    void push(std::uint32_t bit) {
        acc_ |= bit << used_;
        if (++used_ == 8) {
            out_ += static_cast<char>(acc_);
            acc_ = 0;
            used_ = 0;
        }
    }

    std::string out_;
    std::uint32_t acc_ = 0;
    unsigned used_ = 0;
    unsigned spare_ = 0;
};

std::string with_gzip_frame(std::string_view deflate, std::uint32_t crc, std::uint32_t size) {
    std::string out{"\x1f\x8b\x08\x00\x00\x00\x00\x00\x02\x03", 10}; // as `gzip -9n` writes it
    out += deflate;
    for (const std::uint32_t v : {crc, size}) {
        for (unsigned shift = 0; shift < 32; shift += 8) {
            out += static_cast<char>((v >> shift) & 0xffU);
        }
    }
    return out;
}

// Does Beast end the stream when given the deflate bytes and nothing after them (lol 0.1.0)?
bool ends_without_lookahead(std::string_view deflate, std::size_t size) {
    namespace zlib = boost::beast::zlib;
    std::string out(size, '\0');
    zlib::inflate_stream inflater;
    zlib::z_params zs;
    zs.next_in = deflate.data();
    zs.avail_in = deflate.size();
    zs.next_out = out.data();
    zs.avail_out = out.size();
    boost::system::error_code ec;
    inflater.write(zs, zlib::Flush::finish, ec);
    return ec == zlib::error::end_of_stream;
}

} // namespace

TEST_CASE("gunzip rejects corrupt input", "[update]") {
    const std::string data = "hello, lol\n";
    const auto good = test::gzip(data, crc32(data));

    SECTION("not gzip") {
        CHECK(gunzip("hello world, not gzip", 1024).error().code == Code::corrupt);
    }
    SECTION("truncated") {
        CHECK(!gunzip(good.substr(0, good.size() - 9), 1024).has_value());
    }
    SECTION("bad crc") {
        const auto bad = test::gzip(data, crc32(data) ^ 1U);
        CHECK(gunzip(bad, 1024).error().code == Code::corrupt);
    }
    SECTION("flipped deflate byte") {
        auto bad = good;
        bad[12] = static_cast<char>(bad[12] ^ 0x55);
        CHECK(!gunzip(bad, 1024).has_value());
    }
    SECTION("over the size limit") {
        CHECK(gunzip(good, data.size() - 1).error().code == Code::corrupt);
    }
}

TEST_CASE("gunzip round-trips data", "[update]") {
    std::string big;
    for (int i = 0; i < 100'000; ++i) {
        big += static_cast<char>((i * 7919) % 251);
    }
    for (const auto& data : {std::string{}, std::string{"lol"}, big}) {
        const auto out = gunzip(test::gzip(data, crc32(data)), data.size() + 1);
        REQUIRE(out.has_value());
        CHECK(*out == data);
    }
}

TEST_CASE("crc32 matches the standard check value", "[update]") {
    CHECK(crc32("123456789") == 0xcbf43926U);
}

// The published lol-linux-x86_64.gz of 0.1.0 ended so: its last byte had no spare bit, and lol
// 0.1.0 called it corrupt ("need buffers"). Ten literals, six of them 9 bits long: 3 + 4*8 + 6*9 +
// 7 = 96.
TEST_CASE("gunzip reads a stream that ends on a byte boundary", "[update]") {
    const std::string data = "aaaa\xc8\xc8\xc8\xc8\xc8\xc8";
    const FixedBlock block(data);
    REQUIRE(block.spare() == 0);
    REQUIRE_FALSE(ends_without_lookahead(block.bytes(), data.size())); // the trap is real
    const auto size = static_cast<std::uint32_t>(data.size());

    SECTION("whole") {
        const auto out = gunzip(with_gzip_frame(block.bytes(), crc32(data), size), 1024);
        REQUIRE(out.has_value());
        CHECK(*out == data);
    }
    SECTION("its CRC is still checked") {
        CHECK(gunzip(with_gzip_frame(block.bytes(), crc32(data) ^ 1U, size), 1024).error().code ==
              Code::corrupt);
    }
    SECTION("its size is still checked") {
        CHECK(gunzip(with_gzip_frame(block.bytes(), crc32(data), size + 1), 1024).error().code ==
              Code::corrupt);
        CHECK(gunzip(with_gzip_frame(block.bytes(), crc32(data), size - 1), 1024).error().code ==
              Code::corrupt);
    }
    SECTION("bytes between the stream and its trailer are corrupt") {
        // One byte is what Beast may hold as look-ahead: it must not hide there.
        for (const std::string gap : {"j", "junk"}) {
            CHECK(gunzip(with_gzip_frame(block.bytes() + gap, crc32(data), size), 1024)
                      .error()
                      .code == Code::corrupt);
        }
    }
}

TEST_CASE("gunzip refuses a stream the trailer would complete", "[update]") {
    // Empty data: 3 header bits + a 7-bit end code of zeros, 2 bytes. Without the last one, the
    // trailer's first byte (the CRC of nothing, 0) would supply the missing zero bits.
    const FixedBlock block("");
    REQUIRE(block.bytes().size() == 2);
    const auto cut = block.bytes().substr(0, 1);
    CHECK(gunzip(with_gzip_frame(cut, crc32(""), 0), 64).error().code == Code::corrupt);
    REQUIRE(gunzip(with_gzip_frame(block.bytes(), crc32(""), 0), 64).has_value());
}

TEST_CASE("gunzip reads a stream ending on any bit of its last byte", "[update]") {
    // 'a' is an 8-bit literal and 0xc8 a 9-bit one: with 0 to 7 of them the end moves by a bit.
    for (int nine = 0; nine < 8; ++nine) {
        const std::string data =
            std::string(5, 'a') + std::string(static_cast<std::size_t>(nine), '\xc8');
        const FixedBlock block(data);
        const auto out = gunzip(
            with_gzip_frame(block.bytes(), crc32(data), static_cast<std::uint32_t>(data.size())),
            64);
        INFO("spare bits " << block.spare());
        REQUIRE(out.has_value());
        CHECK(*out == data);
        const auto size = static_cast<std::uint32_t>(data.size());
        const auto& bytes = block.bytes();
        CHECK_FALSE(
            gunzip(with_gzip_frame(bytes.substr(0, bytes.size() - 1), crc32(data), size), 64)
                .has_value());
        CHECK_FALSE(gunzip(with_gzip_frame(bytes + "j", crc32(data), size), 64).has_value());
    }
}
