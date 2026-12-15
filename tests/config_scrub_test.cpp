#include "lol/config/scrub.hpp"

#include <catch2/catch_test_macros.hpp>

#include <random>
#include <string>
#include <vector>

using lol::config::kRedacted;
using lol::config::Scrubber;
using lol::config::ScrubStream;

namespace {

std::string redact(std::string_view text, std::vector<std::string> secrets = {}) {
    return Scrubber{secrets}.scrub(text);
}

// «redacted», as a std::string for concatenation in expectations.
std::string r() {
    return std::string{kRedacted};
}

} // namespace

TEST_CASE("scrub: look-alikes that are not keys survive", "[config][scrub]") {
    CHECK(redact("task-management-system-v2-overview") == "task-management-system-v2-overview");
    CHECK(redact("sk-short1") == "sk-short1");
    CHECK(redact("sk-learn-is-a-python-library-name") == "sk-learn-is-a-python-library-name");
    CHECK(redact("-----BEGIN CERTIFICATE-----\nMIIB\n-----END CERTIFICATE-----") ==
          "-----BEGIN CERTIFICATE-----\nMIIB\n-----END CERTIFICATE-----");
    CHECK(redact("") == "");
    CHECK(Scrubber{std::vector<std::string>{""}}.scrub("abc") == "abc"); // empty secret ignored
}

TEST_CASE("scrub: configured key values go wherever they appear", "[config][scrub]") {
    CHECK(redact("auth: hunter2hunter2.", {"hunter2hunter2"}) == "auth: " + r() + ".");
    CHECK(redact("xhunter2hunter2y hunter2hunter2", {"hunter2hunter2"}) == "x" + r() + "y " + r());
    // Overlapping secrets merge into one redaction.
    CHECK(redact("abcdef", {"abcd", "cdef"}) == r());
    CHECK(redact("abc", {"abc", "b"}) == r());
}

TEST_CASE("scrub: common key shapes are redacted", "[config][scrub]") {
    // Fake keys are split into adjacent literals so bin/check-public-tree never sees a key shape.
    CHECK(redact("key=sk-ant-"
                 "api03-AbC123dEf456GhI789 end") == "key=" + r() + " end");
    CHECK(redact("Bearer sk-or-v1-0123456789abcdef0123") == "Bearer " + r());
    CHECK(redact("\"mar_live_9f8e7d6c5b\"") == "\"" + r() + "\"");
    CHECK(redact("token ghp_"
                 "aBcD1234eFgH5678iJkL9012mNoP3456qRsT") == "token " + r());
    CHECK(redact("github_pat_"
                 "11ABCDEFG0123456789_abcdefghijklmnop") == r());
    CHECK(redact("a\n-----BEGIN OPENSSH PRIVATE"
                 " KEY-----\nb3BlbnNzaC1rZXk\n-----END OPENSSH "
                 "PRIVATE KEY-----\nz") == "a\n" + r() + "\nz");
    // An unterminated private key is redacted to the end.
    CHECK(redact("x -----BEGIN RSA PRIVATE"
                 " KEY-----\nMIIEow") == "x " + r());
}

TEST_CASE("scrub: no configured key survives any input (property)", "[config][scrub]") {
    std::mt19937_64 rng{20261214};
    const std::string alphabet = "abcdefghijklmnopqrstuvwxyzABCDEF0123456789-_ \n\"'=:/.";
    const auto random_text = [&](std::size_t max) {
        std::string out(rng() % max, ' ');
        for (char& c : out) {
            c = alphabet[rng() % alphabet.size()];
        }
        return out;
    };
    for (int round = 0; round < 300; ++round) {
        std::vector<std::string> secrets;
        for (int k = 0; k < 1 + static_cast<int>(rng() % 5); ++k) {
            // At least 9 letters: too long to hide inside the 8-letter word of «redacted».
            std::string secret = random_text(24);
            for (int i = 0; i < 9; ++i) {
                secret += static_cast<char>('a' + (rng() % 26));
            }
            secrets.push_back(std::move(secret));
        }
        std::string text;
        for (int part = 0; part < 6; ++part) {
            text += random_text(40);
            text += secrets[rng() % secrets.size()];
        }
        const Scrubber scrubber{secrets};
        const auto out = scrubber.scrub(text);

        // Streamed in random chunks, the result is just as clean.
        ScrubStream stream{scrubber};
        std::string streamed;
        for (std::size_t at = 0; at < text.size();) {
            const std::size_t n = std::min<std::size_t>(1 + (rng() % 9), text.size() - at);
            streamed += stream.push(std::string_view{text}.substr(at, n));
            at += n;
        }
        streamed += stream.finish();

        for (const auto& secret : secrets) {
            INFO("secret: " << secret);
            CHECK(out.find(secret) == std::string::npos);
            CHECK(streamed.find(secret) == std::string::npos);
        }
    }
}

TEST_CASE("scrub: a stream catches a key split across chunks", "[config][scrub]") {
    const std::vector<std::string> secrets{"supersecretvalue"};
    const Scrubber scrubber{secrets};
    ScrubStream stream{scrubber};
    std::string out = stream.push("hello super");
    out += stream.push("secret");
    out += stream.push("value and sk-ant-0123");
    out += stream.push("456789abcdefXYZ done");
    out += stream.finish();
    CHECK(out == "hello " + r() + " and " + r() + " done");
}

TEST_CASE("scrub: a stream passes plain text through with a bounded delay", "[config][scrub]") {
    const Scrubber scrubber{std::vector<std::string>{}};
    ScrubStream stream{scrubber};
    const std::string text(200, 'x');
    const auto first = stream.push(text);
    CHECK(first.size() >= text.size() - scrubber.longest_pattern());
    CHECK(first + stream.finish() == text);
}
