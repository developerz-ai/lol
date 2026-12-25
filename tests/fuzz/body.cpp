// Fuzz target: the Content-Encoding decoder gives one answer however the network cuts a body, keeps
// its cap, and undoes what a server packed. Built with -fsanitize=fuzzer under LOL_FUZZ (Clang);
// otherwise linked with replay_main.cpp, which runs the corpus in corpus/body/ once.

#include "lol/net/decode.hpp"

#include "support/compress.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>

namespace {

using lol::net::BodyDecoder;
using lol::net::Code;
using lol::net::Coding;

constexpr std::size_t kMost = 64UZ * 1024;

struct Decoded {
    std::optional<Code> error;
    std::string body; // compared only without an error: how much came before one may differ

    friend bool operator==(const Decoded& a, const Decoded& b) {
        return a.error == b.error && (a.error || a.body == b.body);
    }
};

// `packed` in pieces of 1 to `longest` bytes, their lengths taken from its own bytes.
Decoded decoded(Coding coding, std::string_view packed, std::size_t longest) {
    BodyDecoder decoder(coding);
    Decoded out{.error = std::nullopt, .body = {}};
    for (std::size_t at = 0; at < packed.size();) {
        const auto length = 1 + (static_cast<unsigned char>(packed[at]) % longest);
        const auto done = decoder.write(packed.substr(at, length), out.body, kMost);
        if (out.body.size() > kMost) {
            std::abort();
        }
        if (!done) {
            out.error = done.error().code;
            return out;
        }
        at += length;
    }
    if (const auto done = decoder.finish(out.body, kMost); !done) {
        out.error = done.error().code;
    }
    return out;
}

Decoded whole(Coding coding, std::string_view packed) {
    BodyDecoder decoder(coding);
    Decoded out{.error = std::nullopt, .body = {}};
    auto done = decoder.write(packed, out.body, kMost);
    if (done) {
        done = decoder.finish(out.body, kMost);
    }
    if (!done) {
        out.error = done.error().code;
    }
    return out;
}

void check(Coding coding, std::string_view packed, const Decoded& want) {
    for (const std::size_t longest : {1UZ, 9UZ, 200UZ}) {
        if (decoded(coding, packed, longest) != want) {
            std::abort();
        }
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size == 0 || size > kMost) {
        return 0;
    }
    // NOLINTNEXTLINE(*-reinterpret-cast): libFuzzer hands bytes
    const std::string_view bytes(reinterpret_cast<const char*>(data) + 1, size - 1);
    const auto coding = (data[0] & 1U) != 0 ? Coding::gzip : Coding::deflate;
    if ((data[0] & 2U) == 0) { // what a server may send
        check(coding, bytes, whole(coding, bytes));
        return 0;
    }
    const auto packed =
        coding == Coding::gzip ? lol::test::gzip(bytes) : lol::test::zlib_wrap(bytes);
    const Decoded want{.error = std::nullopt, .body = std::string(bytes)};
    if (whole(coding, packed) != want) {
        std::abort();
    }
    check(coding, packed, want);
    return 0;
}
