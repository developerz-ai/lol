// Fuzz target (findings/tests.md QA9): the three dialect decoders, one SSE event at a time. Built
// with -fsanitize=fuzzer under LOL_FUZZ (Clang); otherwise linked with replay_main.cpp, which runs
// the corpus in corpus/decoders/ once.

#include "lol/net/sse.hpp"
#include "lol/provider/dialect.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace {

class Sink final : public lol::provider::EventSink {
public:
    void on_event(const lol::provider::StreamEvent& /*event*/) override { ++events; }

    std::size_t events = 0;
};

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size == 0) {
        return 0;
    }
    using lol::provider::Dialect;
    const Dialect dialects[] = {
        Dialect::anthropic, Dialect::openai_chat, Dialect::openai_responses};
    // NOLINTNEXTLINE(*-reinterpret-cast): libFuzzer hands bytes
    const std::string_view bytes(reinterpret_cast<const char*>(data) + 1, size - 1);
    auto decoder = lol::provider::make_decoder(dialects[data[0] % 3]);
    Sink sink;
    lol::net::SseParser parser;
    parser.feed(bytes);
    for (auto ev = parser.next(); ev; ev = parser.next()) {
        const auto& event = *ev;
        if (!event) {
            break;
        }
        decoder->on_event(event->event, event->data, sink);
    }
    for (auto ev = parser.finish(); ev; ev = parser.finish()) {
        const auto& event = *ev;
        if (!event) {
            break;
        }
        decoder->on_event(event->event, event->data, sink);
    }
    decoder->finish(sink);
    return 0;
}
