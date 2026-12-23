// Fuzz target (findings/tests.md QA9): the SSE parser gives the events the specification says, and
// the same ones however the stream is split. Built with -fsanitize=fuzzer under LOL_FUZZ (Clang);
// otherwise linked with replay_main.cpp, which runs the corpus in corpus/sse/ once.

#include "lol/net/sse.hpp"

#include "support/sse_spec.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace {

// Every event of `bytes` fed in pieces cut at `cuts`; "!" plus the error code on a refusal.
std::vector<std::string> events(std::string_view bytes, const std::vector<std::size_t>& cuts) {
    lol::net::SseParser parser(std::pmr::get_default_resource(), 4096);
    std::vector<std::string> out;
    std::vector<std::string> pieces; // each fed piece must live until next() drains it
    std::size_t at = 0;
    const auto drain = [&](auto pull) {
        while (true) {
            auto ev = pull();
            if (!ev) {
                out.emplace_back("!too_large");
                return false;
            }
            if (!*ev) {
                return true;
            }
            out.push_back(std::string{(*ev)->event} + "\x1f" + std::string{(*ev)->data} + "\x1f" +
                          std::string{(*ev)->id});
        }
    };
    for (const auto cut : cuts) {
        if (cut <= at || cut > bytes.size()) {
            continue;
        }
        parser.feed(bytes.substr(at, cut - at));
        at = cut;
        if (!drain([&] { return parser.next(); })) {
            return out;
        }
    }
    parser.feed(bytes.substr(at));
    if (drain([&] { return parser.next(); })) {
        drain([&] { return parser.finish(); });
    }
    return out;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    // NOLINTNEXTLINE(*-reinterpret-cast): libFuzzer hands bytes
    const std::string_view bytes(reinterpret_cast<const char*>(data), size);
    const auto whole = events(bytes, {});
    if (whole.empty() || whole.back() != "!too_large") { // the size limit is not the spec's
        std::vector<std::string> want;
        for (const auto& e : lol::test::by_the_book(std::string{bytes})) {
            want.push_back(e.event + "\x1f" + e.data + "\x1f" + e.id);
        }
        if (whole != want) {
            std::abort();
        }
    }
    // Cut points from the bytes themselves: deterministic per input, anywhere in it.
    std::vector<std::size_t> cuts;
    for (std::size_t i = 0; i < bytes.size() && cuts.size() < 16;
         i += 1 + static_cast<unsigned char>(bytes[i]) % 7U) {
        cuts.push_back(i);
    }
    if (events(bytes, cuts) != whole) {
        std::abort(); // the stream split anywhere must equal the stream whole
    }
    std::vector<std::size_t> every;
    for (std::size_t i = 1; i < bytes.size() && i < 512; ++i) {
        every.push_back(i);
    }
    if (events(bytes, every) != whole) {
        std::abort();
    }
    return 0;
}
