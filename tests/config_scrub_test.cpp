#include "lol/config/scrub.hpp"
#include "lol/simd/simd.hpp"

#include "support/simd_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <numeric>
#include <random>
#include <string>
#include <string_view>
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
    CHECK(redact("abcdefghijkl", {"abcdefgh", "efghijkl"}) == r());
    CHECK(redact("abcdefghij", {"abcdefghij", "bcdefghi"}) == r());
}

TEST_CASE("scrub: a configured value shorter than 8 characters is not a secret",
          "[config][scrub]") {
    // A value like "x" (a placeholder key) would otherwise redact every "x" in all output.
    const std::vector<std::string> secrets{"x", "abc", "1234567", "k8-value"};
    const Scrubber scrubber{secrets};
    CHECK(scrubber.scrub("extra 1234567 abc text") == "extra 1234567 abc text");
    // Exactly 8 characters is still a secret, whole or split across stream chunks.
    CHECK(scrubber.scrub("key=k8-value.") == "key=" + r() + ".");
    ScrubStream stream{scrubber};
    std::string out = stream.push("x key=k8-");
    out += stream.push("va");
    out += stream.push("lue x");
    out += stream.finish();
    CHECK(out == "x key=" + r() + " x");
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

TEST_CASE("scrub: ordinary URLs and what looks like a signature stay as they are",
          "[config][scrub]") {
    const std::string digits(40, '7'); // an id, however long, is not the 64 hex digits of S3
    const std::vector<std::string> ordinary{
        "https://github.com/o/r/pull/12/files?w=1&diff=split#r1234567890",
        "https://example.com/search?q=sig&page=2&token=abc&signature=none",
        "https://docs.example.com/api?sig=short1&Signature=RS256&jwt=eyJ0",
        "https://www.example.com/search?q=a&sig2=0123456789abcdefABCDEF0123456789abcdefABCDEF",
        "https://s3.example.com/b/k?X-Amz-Algorithm=AWS4-HMAC-SHA256&X-Amz-Expires=300",
        "https://s3.example.com/b/k?X-Amz-Date=20260101T000000Z&X-Amz-SignedHeaders=host",
        "?X-Amz-Signature=<signature>&X-Amz-Signature={sig}&sig=$SIG",
        "?sig=" + digits + "&Signature=" + digits,
        "?X-Amz-Signature=" + std::string(65, 'a'),
        // Not a parameter: a header, a config line, code.
        "Signature=0123456789abcdef0123456789abcdef; design=0123456789abcdef0123456789abcdef",
        "sig=0123456789abcdef0123456789abcdef0123456789abcdef",
        "https://cdn.example.com/app.js?v=0123456789abcdef0123456789abcdef01234567",
        "https://raw.githubusercontent.com/o/r/main/README.md?token=main",
    };
    for (const auto& text : ordinary) {
        CHECK(redact(text) == text);
    }
}

TEST_CASE("scrub: the signature of a signed URL goes, the rest of the URL stays",
          "[config][scrub]") {
    const std::string hex = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    const std::string base64 = "aB3%2Bcd4EF%2Fgh56ij78KL90mnopQRstuvWX12yz34ABc%3D";

    struct Case {
        std::string url;
        std::string clean;
    };

    const std::vector<Case> cases{
        {"GET https://b.s3.amazonaws.com/k.zip?X-Amz-Expires=300&X-Amz-Security-Token=IQoJb3%2F" +
             hex + "&X-Amz-Signature=" + hex + "&x-id=GetObject 200",
         "GET https://b.s3.amazonaws.com/k.zip?X-Amz-Expires=300&X-Amz-Security-Token=" + r() +
             "&X-Amz-Signature=" + r() + "&x-id=GetObject 200"},
        {"/k?x-amz-signature=" + hex, "/k?x-amz-signature=" + r()},
        {"/k?X-Amz-Signature=" + std::string(64, '7') + "&a=1",
         "/k?X-Amz-Signature=" + r() + "&a=1"},
        {"/k?X-Amz-Signature=" + std::string(64, 'f'), "/k?X-Amz-Signature=" + r()},
        {"\"https://storage.googleapis.com/b/o?X-Goog-Signature=" + hex + hex + "\"",
         "\"https://storage.googleapis.com/b/o?X-Goog-Signature=" + r() + "\""},
        {"https://acct.blob.core.windows.net/c/log.txt?sv=2025-01-05&se=2026-01-01&sig=" + base64 +
             "&sp=r",
         "https://acct.blob.core.windows.net/c/log.txt?sv=2025-01-05&se=2026-01-01&sig=" + r() +
             "&sp=r"},
        {"https://d1.cloudfront.net/v.mp4?Expires=1700000000&Signature=Abc1~" + hex +
             "__&Key-Pair-Id=K2",
         "https://d1.cloudfront.net/v.mp4?Expires=1700000000&Signature=" + r() + "&Key-Pair-Id=K2"},
        {"<https://raw.githubusercontent.com/o/r/main/a.md?token=GHSAT0AAAAAAB1C2D3E4F5G6H7J8K9>",
         "<https://raw.githubusercontent.com/o/r/main/a.md?token=" + r() + ">"},
        {"https://private-user-images.githubusercontent.com/1/2.png?jwt=eyJhbGciOi.eyJpc3Mi." + hex,
         "https://private-user-images.githubusercontent.com/1/2.png?jwt=" + r()},
        // As HTML and as JSON write the separator.
        {"href=\"/k?a=1&amp;sig=" + base64 + "\"", "href=\"/k?a=1&amp;sig=" + r() + "\""},
        {R"({"url":"https:\/\/x\/k?sig=aB3\/)" + base64 + "\"}",
         R"({"url":"https:\/\/x\/k?sig=)" + r() + "\"}"},
        {R"({"url":"https://x/k?a=1\u0026X-Amz-Signature=)" + hex + "\"}",
         R"({"url":"https://x/k?a=1\u0026X-Amz-Signature=)" + r() + "\"}"},
    };
    const Scrubber scrubber{std::vector<std::string>{}};
    for (const auto& c : cases) {
        CHECK(scrubber.scrub(c.url) == c.clean);
        // However a stream cuts it.
        for (const std::size_t chunk : {1UZ, 7UZ, 31UZ}) {
            ScrubStream stream{scrubber};
            std::string out;
            for (std::size_t at = 0; at < c.url.size(); at += chunk) {
                out += stream.push(std::string_view{c.url}.substr(at, chunk));
            }
            out += stream.finish();
            CHECK(out == c.clean);
        }
    }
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

TEST_CASE("scrub: a dropped key tail never shows the start of a configured key before it",
          "[config][scrub]") {
    // A configured key that begins before a key shape ("pfx=sk-…") and is longer than the hold:
    // when the shape's tail is dropped unseen, "pfx=" must not be shown either. A complete long
    // key in front moves the cut back, which forces that drop while the key is half matched.
    std::string tail;
    for (std::size_t i = 0; tail.size() < 70'000; ++i) {
        tail += static_cast<char>(i % 2 == 0 ? 'a' + (i / 2) % 26 : '0' + (i / 2) % 10);
    }
    const std::string shape = std::string{"sk-"} + "ant-";
    const std::string partial = "pfx=" + shape + tail;
    const std::string front(8'000, 'y');
    const std::vector<std::string> secrets{partial, front};
    const Scrubber scrubber{secrets};
    ScrubStream stream{scrubber};
    std::string out = stream.push(front + " " + partial.substr(0, 66'000));
    out += stream.push(partial.substr(66'000) + " done");
    out += stream.finish();
    CHECK(out.find("pfx") == std::string::npos);
    CHECK(out == r() + " " + r() + " done");
}

TEST_CASE("scrub: a PEM header never shows the start of a configured key before it",
          "[config][scrub]") {
    const std::string pem = std::string{"-----BEGIN RSA PRIVATE"} + " KEY-----\n";
    const std::vector<std::string> secrets{"pfx=" + pem + "c2VjcmV0"};
    const Scrubber scrubber{secrets};
    ScrubStream stream{scrubber};
    std::string out = stream.push("see pfx=" + pem + "c2Vj");
    out += stream.push(std::string{"cmV0\n-----END RSA PRIVATE"} + " KEY-----\nafter");
    out += stream.finish();
    CHECK(out.find("pfx") == std::string::npos);
    CHECK(out == "see " + r() + "\nafter");
}

TEST_CASE("scrub: shapes overlapping a PEM header still redact the key body", "[config][scrub]") {
    const std::string text = "sk-ant-"
                             "0123456789abcdefXYZ-----BEGIN RSA PRIVATE"
                             " KEY-----\n"
                             "c2VjcmV0Ym9keQ\n-----END RSA PRIVATE"
                             " KEY-----\nafter";
    const auto out = redact(text);
    CHECK(out.find("c2VjcmV0Ym9keQ") == std::string::npos);
    CHECK(out == r() + "\nafter");
}

TEST_CASE("scrub: GitHub tokens are redacted without a digit", "[config][scrub]") {
    CHECK(redact("t=ghp_"
                 "abcdefghijklmnopqrstuvwxyzABCDEFGHIJ") == "t=" + r());
}

TEST_CASE("scrub: pathological inputs stay linear", "[config][scrub]") {
    std::vector<std::string> nested;
    for (std::size_t n = 1; n <= 64; ++n) {
        nested.emplace_back(n, 'a');
    }
    const std::string as(std::size_t{256} * 1024, 'a');
    CHECK(Scrubber{nested}.scrub(as) == r());

    std::string prefixes;
    for (int i = 0; i < 50'000; ++i) {
        prefixes += "sk-";
    }
    CHECK(redact(prefixes) == prefixes); // no digit: not a key, and no quadratic rescan
}

TEST_CASE("scrub: a stream drops a long PEM body without holding it", "[config][scrub]") {
    const Scrubber scrubber{std::vector<std::string>{}};
    ScrubStream stream{scrubber};
    std::string out = stream.push("before -----BEGIN OPENSSH PRIVATE");
    out += stream.push(" KEY-----\n");
    const std::string body(1024, 'Q');
    for (int i = 0; i < 1100; ++i) { // over 1 MiB of key body
        out += stream.push(body);
    }
    out += stream.finish();
    CHECK(out == "before " + r());

    ScrubStream closed{scrubber};
    out = closed.push("a -----BEGIN EC PRIVATE"
                      " KEY-----\nQQQQ\n-----END EC PRIV");
    out += closed.push("ATE KEY-----\nb");
    out += closed.finish();
    CHECK(out == "a " + r() + "\nb");
}

TEST_CASE("scrub: a stream never emits part of a long configured key", "[config][scrub]") {
    std::string key(std::size_t{70} * 1024, 'k');
    key += "-end";
    const std::vector<std::string> secrets{key};
    const Scrubber scrubber{secrets};
    ScrubStream stream{scrubber};
    std::string out = stream.push("x " + key.substr(0, std::size_t{66} * 1024));
    out += stream.push(key.substr(std::size_t{66} * 1024) + " y");
    out += stream.finish();
    CHECK(out == "x " + r() + " y");
}

TEST_CASE("scrub: a PEM header right after an overlong key tail is still caught",
          "[config][scrub]") {
    const Scrubber scrubber{std::vector<std::string>{}};
    ScrubStream stream{scrubber};
    std::string out = stream.push("sk-" + std::string(std::size_t{70} * 1024, 'a') + "1");
    out += stream.push("--");
    out += stream.push("---BEGIN RSA PRIVATE"
                       " KEY-----\nSECRETBODY\n");
    out += stream.push("-----END RSA PRIVATE"
                       " KEY-----\nz");
    out += stream.finish();
    CHECK(out.find("SECRETBODY") == std::string::npos);
    CHECK(out.ends_with("\nz"));
}

TEST_CASE("scrub: dashes inside an overlong key tail do not end it", "[config][scrub]") {
    const Scrubber scrubber{std::vector<std::string>{}};
    ScrubStream stream{scrubber};
    std::string out = stream.push("sk-" + std::string(std::size_t{70} * 1024, 'a') + "1");
    out += stream.push("-----moresecretXYZ123 end");
    out += stream.finish();
    CHECK(out.find("moresecretXYZ123") == std::string::npos);
    CHECK(out.ends_with(" end"));
}

TEST_CASE("scrub: a never-closing PEM footer is not retained", "[config][scrub]") {
    const Scrubber scrubber{std::vector<std::string>{}};
    ScrubStream stream{scrubber};
    std::string out = stream.push("-----BEGIN RSA PRIVATE"
                                  " KEY-----\nQQ\n-----END ");
    const std::string junk(1024, 'Q');
    for (int i = 0; i < 2048; ++i) { // 2 MiB that never closes the footer
        out += stream.push(junk);
    }
    out += stream.push("\n-----END RSA PRIVATE"
                       " KEY-----\nafter");
    out += stream.finish();
    CHECK(out == r() + "\nafter");
}

TEST_CASE("scrub: a stream keeps word boundaries across chunks", "[config][scrub]") {
    const Scrubber scrubber{std::vector<std::string>{}};
    ScrubStream stream{scrubber};
    // The hold keeps the last longest_pattern() - 1 bytes, so "ta" is emitted by the first push
    // and "sk-" starts the next drain: the emitted 'a' must still count as the word before it.
    const std::string head = "ta";
    const std::string held = "sk-management-system-v2-ov";
    REQUIRE(held.size() == scrubber.longest_pattern() - 1);
    std::string out = stream.push(head + held);
    CHECK(out == head);
    out += stream.push("erview-0123456789");
    out += stream.finish();
    CHECK(out == "task-management-system-v2-overview-0123456789");
}

TEST_CASE("scrub: a stream passes plain text through with a bounded delay", "[config][scrub]") {
    const Scrubber scrubber{std::vector<std::string>{}};
    ScrubStream stream{scrubber};
    const std::string text(200, 'x');
    const auto first = stream.push(text);
    CHECK(first.size() >= text.size() - scrubber.longest_pattern());
    CHECK(first + stream.finish() == text);
}

TEST_CASE("scrub: every SIMD implementation of the start prefilter scrubs like scalar",
          "[config][scrub]") {
    // Text dense in near-misses ("sk", "gh", "--", key prefixes cut short), shapes, PEM headers and
    // configured keys, scrubbed whole and streamed, must come out byte-identical on every
    // implementation: the prefilter only skips bytes where no pattern can start.
    std::mt19937_64 rng{20261215};
    const std::vector<std::string> secrets{"Zq9wErTy7uIo", "mixedKey12345678"};
    // Built by concatenation: a key-shaped literal in the tree would trip the public-tree scan.
    const std::string token = std::string{"ghp_"} + "0123456789abcdefghijABCDEFGHIJ012345";
    const std::string pem = std::string{"-----BEGIN RSA PRIVATE"} + " KEY-----\nAAAA\n" +
                            "-----END RSA PRIVATE" + " KEY-----";
    const std::vector<std::string_view> pieces{"plain words ",
                                               "ask ",
                                               "sk-",
                                               "sk-proj-a1b2c3d4e5f6g7h8i9j0",
                                               "light ",
                                               "ghp_",
                                               token,
                                               "github_pat_",
                                               "-----",
                                               "-----BEGIN ",
                                               pem,
                                               "Zq9wEr",
                                               "Zq9wErTy7uIo",
                                               "mixedKey12345678",
                                               "mar_live_ab12cd34",
                                               "\n",
                                               "日本"};
    std::vector<std::string> inputs;
    for (int round = 0; round < 80; ++round) {
        std::string text;
        for (std::size_t n = rng() % 120; n > 0; --n) {
            text += pieces[rng() % pieces.size()];
        }
        inputs.push_back(std::move(text));
    }
    const Scrubber scrubber{secrets};
    const auto run = [&] {
        std::vector<std::string> out;
        for (const auto& text : inputs) {
            out.push_back(scrubber.scrub(text));
            ScrubStream stream{scrubber};
            std::string streamed;
            for (std::size_t at = 0; at < text.size(); at += 7) {
                streamed += stream.push(std::string_view{text}.substr(at, 7));
            }
            out.push_back(streamed + stream.finish());
        }
        return out;
    };
    std::vector<std::string> want;
    {
        const lol::test::ScopedImplementation scalar("scalar");
        want = run();
    }
    for (const auto& name : lol::simd::implementations()) {
        INFO(name);
        const lol::test::ScopedImplementation use(name);
        CHECK(run() == want);
    }
}

namespace {

// Nothing but whole UTF-8 characters, for text that has no broken bytes to begin with.
bool whole_characters(std::string_view text) {
    for (std::size_t i = 0; i < text.size();) {
        const auto lead = static_cast<unsigned char>(text[i]);
        const std::size_t length = lead >= 0xF0U ? 4 : lead >= 0xE0U ? 3 : lead >= 0xC0U ? 2 : 1;
        if ((lead & 0xC0U) == 0x80U || i + length > text.size()) {
            return false;
        }
        for (std::size_t k = 1; k < length; ++k) {
            if ((static_cast<unsigned char>(text[i + k]) & 0xC0U) != 0x80U) {
                return false;
            }
        }
        i += length;
    }
    return true;
}

} // namespace

TEST_CASE("scrub stream: every chunk is whole characters, wherever the text is split",
          "[config][scrub]") {
    const std::string key = "Zq9wErTy7uIoPa5s";
    const std::string wide = "пароль-日本-🔑";
    const std::string shape = std::string{"ghp_"} + "abcdefghijklmnopqrstuvwxyz0123456789";
    const std::vector<std::string> secrets{key, wide};
    const Scrubber scrubber{secrets};
    const std::vector<std::string> texts{
        "calc.py → 2 functions — `mean` and `clamp` → done — nothing else → ✓",
        "→" + key + "—" + key + "🙂",
        "é" + wide + "é→" + wide,
        "—" + shape + " → " + shape + "—日本",
        std::string{"→ -----BEGIN RSA "} +
            "PRIVATE KEY-----\nMIIé\n-----END RSA PRIVATE KEY----- → —",
        "🙂🙂🙂🙂🙂🙂🙂🙂🙂🙂🙂🙂🙂🙂🙂🙂🙂🙂 ghp_🙂 sk-→ " + key.substr(0, 9) + "→",
    };
    const auto check = [&](const std::string& text, const std::vector<std::size_t>& cuts) {
        ScrubStream stream{scrubber};
        std::string all;
        std::size_t from = 0;
        for (const auto cut : cuts) {
            const auto out = stream.push(std::string_view{text}.substr(from, cut - from));
            from = cut;
            INFO(text << " split at " << cut << " gave [" << out << "]");
            REQUIRE(whole_characters(out));
            all += out;
        }
        all += stream.push(std::string_view{text}.substr(from));
        REQUIRE(whole_characters(all));
        all += stream.finish();
        CHECK(all == scrubber.scrub(text));
        for (const auto& secret : {key, wide, shape}) {
            CHECK_FALSE(all.contains(secret));
        }
    };
    for (const auto& text : texts) {
        for (std::size_t a = 0; a <= text.size(); ++a) {
            for (std::size_t b = a; b <= text.size(); ++b) {
                check(text, {a, b});
            }
        }
        std::vector<std::size_t> bytes(text.size());
        std::ranges::iota(bytes, std::size_t{1});
        check(text, bytes); // byte by byte
    }
}

TEST_CASE("scrub stream: broken UTF-8 is passed on, never held for good", "[config][scrub]") {
    const Scrubber scrubber{std::vector<std::string>{"Zq9wErTy7uIoPa5s"}};
    for (const std::string_view broken : {"\x92", "\xe2", "\xe2\x86", "\xff"}) {
        std::string text;
        while (text.size() < 4096) {
            text += broken;
        }
        ScrubStream stream{scrubber};
        std::size_t out = 0;
        for (std::size_t at = 0; at < text.size(); at += 16) {
            out += stream.push(std::string_view{text}.substr(at, 16)).size();
        }
        CHECK(text.size() - out < 256);
        CHECK(out + stream.finish().size() == text.size());
    }
}
