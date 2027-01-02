#include "lol/config/said.hpp"
#include "lol/config/scrub.hpp"
#include "lol/simd/simd.hpp"

#include "support/der_key.hpp"
#include "support/fake_key.hpp"
#include "support/simd_fakes.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <format>
#include <iterator>
#include <map>
#include <numeric>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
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

// The letters in the strings of a source, on one line: raw ones, whose name is `pem`, and among
// them others with no rule, so that nothing but the strings tells the key.
std::string in_mixed_strings(std::string_view letters, std::size_t width) {
    std::string out;
    for (std::size_t at = 0, n = 0; at < letters.size(); at += width, ++n) {
        const auto piece = letters.substr(at, width);
        out += n % 3 == 1 || n % 7 == 2 ? std::format(" \"{}\"", piece)
                                        : std::format(" R\"pem({})pem\"", piece);
    }
    return out;
}

// As JSON has a text between its quotes.
std::string in_json(std::string_view text) {
    std::string out;
    for (const char c : text) {
        out += c == '\n'               ? "\\n"
               : c == '\t'             ? "\\t"
               : c == '"' || c == '\\' ? std::string{'\\', c}
                                       : std::string(1, c);
    }
    return out;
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

TEST_CASE("scrub: a key starts behind a break as JSON and source write it", "[config][scrub]") {
    // Failure first: the `n` of `\n` was a letter in front of the key, which so was the end of a
    // word: a call's arguments, with a key at the start of a line in them, went to the judge whole.
    const std::string token = std::string("ghp_") + "abcdefghijklmnopqrstuvwxyzABCDEFGHIJ";
    for (const auto* const br :
         {R"(\n)", R"(\r)", R"(\t)", R"(\r\n)", R"(\n\n\t)", R"(\\n)", R"(\\\\t)"}) {
        CAPTURE(br);
        CHECK(redact(std::format(R"({{"content":"a{0}{1}{0}b"}})", br, token)) ==
              std::format(R"({{"content":"a{0}{1}{0}b"}})", br, r()));
        CHECK(redact(br + token) == br + r());
    }
    CHECK(redact(R"(C:\new\)" + token) == R"(C:\new\)" + r());
    // Not behind any other letter, and a word that only starts like a break is none of a key's.
    for (const std::string text : {R"(\nested-token-0123456789abcdef)",
                                   R"(\ntask-0123456789abcdefghij)",
                                   R"(\desk-0123456789abcdefghij)",
                                   R"(\nsk-learn-is-a-python-library-name)",
                                   "nsk-0123456789abcdefghij",
                                   "n\\ask-0123456789abcdefghij"}) {
        CHECK(redact(text) == text);
    }
    // Nor does the break get lost where only a part of the text is read for a cut: a key as long as
    // that part starts at its edge.
    const auto longest = R"(x\nghp_)" + std::string(17'000, 'a');
    CHECK(lol::config::first_bytes(longest, 3 + lol::config::kLongestSecret, nullptr) == R"(x\n)");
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
        // JSON in JSON, and what comes behind it there.
        {R"("{\"u\":\"https:\\/\\/x\\/k?a=1\\u0026sig=aB3\\/)" + base64 + R"(\\nb\"}")",
         R"("{\"u\":\"https:\\/\\/x\\/k?a=1\\u0026sig=)" + r() + R"(\\nb\"}")"},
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

namespace {

// `text` cut at every place, for its first and its last bytes: one inside its only secret,
// text[begin, end), moves before it or behind it, and any other stays where it was.
void cut_everywhere(const std::string& text,
                    std::size_t begin,
                    std::size_t end,
                    const Scrubber* known) {
    CAPTURE(text, begin, end);
    std::vector<std::size_t> wrong;
    for (std::size_t at = 0; at <= text.size(); ++at) {
        const auto first = lol::config::first_bytes(text, at, known);
        const auto last = lol::config::last_bytes(text, text.size() - at, known);
        if (first != std::string_view(text).substr(0, at > begin && at < end ? begin : at) ||
            last != std::string_view(text).substr(at > begin && at < end ? end : at)) {
            wrong.push_back(at);
        }
    }
    CHECK(wrong == std::vector<std::size_t>{});
}

// `lines` lines of a private key's body, each ended by `eol`, behind `prefix`.
std::string key_body(int lines, std::string_view eol = "\n", std::string_view prefix = "") {
    std::string out;
    for (int i = 0; i < lines; ++i) {
        out += std::string(prefix) +
               "MIIEvQIBADANBgkqhkiG9w0BAQEFAASCBKcwggSjAgEAAoIBAQDf/0+aBcDeFgHi" +
               std::string(eol);
    }
    return out + std::string(prefix) + "q8Zt1w==" + std::string(eol);
}

constexpr std::string_view kBegin = "-----BEGIN PRIVATE"
                                    " KEY-----";
constexpr std::string_view kEnd = "-----END PRIVATE KEY-----";

} // namespace

TEST_CASE("cut: no cut goes through a key, and any other stays where it was", "[config][scrub]") {
    const std::vector<std::string> secrets{"correct-horse-battery"};
    const Scrubber known{secrets};
    const auto within = [&](std::string_view secret, const Scrubber* scrubber = nullptr) {
        // No blank anywhere: a cut that goes back to the end of a word finds none.
        const auto text = std::format("https://h.example/a/{}/b/c.html?d", secret);
        const auto at = text.find(secret);
        cut_everywhere(text, at, at + secret.size(), scrubber);
        cut_everywhere(std::string(secret), 0, secret.size(), scrubber);
    };
    within(secrets.front(), &known);
    within("sk-ant-"
           "api03-abcDEF123456ghiJKL7890"); // unknown: the shapes go all the same
    within("ghp_"
           "abcdefghijklmnopqrstuvwxyzABCDEFGHIJ");
    within("AKIA"
           "IOSFODNN7EXAMPLE");
}

TEST_CASE("cut: no cut goes through a signed parameter, nor between its name and its value",
          "[config][scrub]") {
    // Failure first: a cut in the value moved to its start, and one in the name stayed. The page
    // that began there had the value, and nothing that says what it is.
    const std::string value(64, 'a');
    const auto text = std::format("GET https://b.example/x?e=60&X-Amz-Signature={}&y=1 200", value);
    cut_everywhere(text, text.find("&X-Amz"), text.find(value) + value.size(), nullptr);
}

TEST_CASE("cut: no cut goes through a key that ends inside a signed parameter's name",
          "[config][scrub]") {
    // Failure first: a cut in the value went back to the parameter, so into the key, and one in the
    // key went behind it, so into the name. A stream let the first part of the key out.
    const std::vector<std::string> secrets{"correct-horse&X-Amz-Sig"};
    const Scrubber known{secrets};
    const auto secret = std::format("{}nature={}", secrets.front(), std::string(64, 'a'));
    const auto text = std::format("GET https://b.example/x?e=60{}&y=1 200", secret);
    cut_everywhere(text, text.find(secret), text.find(secret) + secret.size(), &known);

    const auto longer = text + std::string(200, '.');
    for (std::size_t size = 1; size <= longer.size(); ++size) {
        CAPTURE(size);
        ScrubStream stream{known};
        std::string out;
        for (std::size_t at = 0; at < longer.size(); at += size) {
            out += stream.push(std::string_view(longer).substr(at, size));
        }
        out += stream.finish();
        CHECK_FALSE(out.contains("horse"));
        CHECK_FALSE(out.contains("aaaa"));
    }
}

TEST_CASE("cut: no cut goes through a private key, however a text quotes it", "[config][scrub]") {
    const auto within = [](const std::string& key) {
        const auto text = std::format("cat key.pem\n{}\nDone.\nAll is well.\n", key);
        const auto at = text.find(kBegin);
        cut_everywhere(text, at, text.rfind('-') + 1, nullptr);
    };
    within(std::format("{}\n{}{}", kBegin, key_body(4), kEnd));
    within(std::format("{}\\n{}{}", kBegin, key_body(4, "\\n"), kEnd)); // in JSON
    within(std::format("{}\nProc-Type: 4,ENCRYPTED\nDEK-Info: AES-128-CBC,0A1B\n\n{}{}",
                       kBegin,
                       key_body(3),
                       kEnd));
}

TEST_CASE("cut: a private key without its END line ends with its body", "[config][scrub]") {
    // Cut short by who wrote it (`head -20 key.pem`), or its END line is further on than is read.
    const auto within =
        [](std::string_view header, const std::string& body, std::string_view next) {
            const auto text = std::format("cat key.pem\n{}{}{}", header, body, next);
            cut_everywhere(text, text.find(kBegin), text.size() - next.size() - 1, nullptr);
        };
    const auto header = std::string(kBegin) + "\n";
    within(header, key_body(5), "exit=0 (12 ms)\n");
    within("1: " + header, key_body(5, "\n", "2: "), "grep: no more\n"); // as `read` shows it
    within("k.pem:1:" + header, key_body(5, "\n", "k.pem-2-"), "a.cpp:1: x\n"); // and `grep -A`
    within("+" + header, key_body(5, "\n", "+"), "diff --git a/x b/x\n");
    within(header + "Proc-Type: 4,ENCRYPTED\nDEK-Info: AES-128-CBC,0A1B\n\n",
           key_body(3),
           "exit=0 (12 ms)\n");
    // Nothing behind it: all of it to the end is the key's.
    const auto text = std::format("cat key.pem\n{}{}", header, key_body(5));
    const auto cut = text.size() - 100;
    CHECK(lol::config::first_bytes(text, cut, nullptr) == "cat key.pem\n");
    CHECK(lol::config::last_bytes(text, text.size() - cut, nullptr) == "\n");
}

TEST_CASE("cut: a text that names the header of a private key keeps its cut", "[config][scrub]") {
    // Failure first: from the header on all was a key's, as for the scrubber, and the end of what
    // a `grep` for it printed was gone.
    std::string text;
    for (int i = 0; i < 8; ++i) {
        text +=
            std::format("src/a{}.cpp:{}:  if (text.contains(\"{}\")) {{ // key\n", i, i, kBegin);
        text += std::format("src/b{}.pem:1:{}\n", i, kBegin);
    }
    cut_everywhere(text, text.size(), text.size(), nullptr);

    // Another key among them is found all the same.
    const std::vector<std::string> secrets{"correct-horse-battery"};
    const Scrubber known{secrets};
    const auto at = text.size() / 2;
    text.insert(at, "\n" + secrets.front() + "\n");
    cut_everywhere(text, at + 1, at + 1 + secrets.front().size(), &known);
}

TEST_CASE("cut: a private key is one at whatever width it was wrapped", "[config][scrub]") {
    // Failure first: a line of fewer than 48 letters was none of a key's, so a cut went through the
    // key, and behind the header alone nothing was taken out.
    using lol::test::pem_body;
    constexpr std::size_t kSize = 768;
    const auto body = GENERATE(values<std::string>({
        pem_body(kSize),
        pem_body(kSize, 76, "", "\r\n"),
        pem_body(kSize, 32),
        pem_body(kSize, 16),
        pem_body(kSize, 64, "", " "),            // a variable of the environment has it on one line
        pem_body(kSize, 64, "", "\\n"),          // in JSON
        pem_body(kSize, 40, "    \"", "\" +\n"), // in a source file
        pem_body(kSize, 64, "+"),
        pem_body(kSize, 64, "> > "),
        pem_body(kSize, 64, "2030-01-02T03:04:05Z web-1 | "),
        pem_body(kSize, 64, "deploy/a/b/c/d/e/f/g/keys/web.pem-17-"),
    }));
    const auto text =
        std::format("cat key.pem\n{}\n{}exit=0 (12 ms)\nAll is well.\n", kBegin, body);
    std::vector<std::size_t> wrong;
    for (std::size_t at = 0; at <= text.size(); at += 5) {
        const auto first =
            lol::config::scrubbed(lol::config::first_bytes(text, at, nullptr), nullptr);
        const auto last = lol::config::scrubbed(
            lol::config::last_bytes(text, text.size() - at, nullptr), nullptr);
        if (lol::test::holds_part_of_pem(first) || lol::test::holds_part_of_pem(last) ||
            (at < text.size() - 30 && !last.ends_with("(12 ms)\nAll is well.\n"))) {
            wrong.push_back(at);
        }
    }
    CAPTURE(text, lol::config::scrubbed(text, nullptr));
    CHECK(wrong == std::vector<std::size_t>{});
}

TEST_CASE("scrub: by its body, a header takes no text with it that is no key", "[config][scrub]") {
    // Failure first: what the judge read ended at the first header that a page only named.
    const auto clean = [](std::string_view text) { return lol::config::scrubbed(text, nullptr); };
    const auto source =
        std::format("if (text.contains(\"{}\")) {{\n", kBegin) +
        "    const auto at = X509_check(certificate_store_of_session, 0x1F);\n"
        "    return find_certificate(at).transform(&Certificate::sha256_digest);\n"
        "/srv/Work/App2/builds/src/Crypto/Reader9/private/keys/of/this/module/a.cpp\n"
        "commit 3f1a9b0c7d2e4f5a6b7c8d9e0f1a2b3c4d5e6f70\n"
        " a.cpp | 60 +++++++++++++++++++++++++++++++++++++++++++++++++++++++-----\n"
        "============================ 3 passed in 0.12s ============================\n";
    const auto marked = [](std::string text) {
        return text.replace(text.find(kBegin), kBegin.size(), "«the header of a private key»");
    };
    CHECK(clean(source) == marked(source));
    CHECK(redact(source) == "if (text.contains(\"" + r()); // as ever
    // So that it is no start of one when this text is a part of another that is scrubbed again.
    CHECK(clean(marked(source) + key_body(5)) == marked(source) + key_body(5));
    // The END line of another text further on, in another file of a diff, does not make it one, nor
    // does that of anything else but such a key.
    const auto far = source + std::string(17'000, '.') + "\n" + std::string(kEnd) + "\n";
    CHECK(clean(far) == marked(far));
    for (const auto* const other : {"CERTIFICATE", "RSA PRIVATE KEY", "PRIVATE KEY BLOCK"}) {
        const auto closed = std::format("{}-----END {}-----\n", source, other);
        CHECK(clean(closed) == marked(closed));
        cut_everywhere(closed, closed.size(), closed.size(), nullptr); // no cut moves, either
    }
    const std::string rsa = "-----BEGIN RSA PRIVATE"
                            " KEY-----";
    CHECK(clean(std::format(
              "{0}\n{1}\n{2}{1}\n-----END RSA PRIVATE KEY-----\n{1}", rsa, kEnd, key_body(1))) ==
          std::format("{}\n{}", r(), kEnd));
    // One that is a key goes, with all that stands between its lines, and what follows stays.
    const auto broken = std::format("{}\n{}exit=0 (12 ms)\n", kBegin, key_body(5));
    CHECK(clean("a\n" + broken) == "a\n" + r() + "\nexit=0 (12 ms)\n");
    const auto apart = source + std::string(600, '.') + "\n";
    CHECK(clean(apart + broken) == marked(apart) + r() + "\nexit=0 (12 ms)\n");
    CHECK(clean(rsa + "\n" + broken) ==
          "«the header of a private key»\n" + r() + "\nexit=0 (12 ms)\n");
}

TEST_CASE("scrub: a header and an END line without a key between them hide nothing",
          "[config][scrub]") {
    // Failure first: all from the one to the other was gone, as from a source that defines both.
    const auto clean = [](std::string_view text) { return lol::config::scrubbed(text, nullptr); };
    const std::string mark = "«the header of a private key»";
    for (const auto* const between :
         {"\"\nPEM_END = \"",
          "\nanything at all\n",
          "\\n...\\nKh9NV...\\n...\\n",
          "\n[your key]\n",
          "\");\n    return x509.ParsePKCS8PrivateKey(der, \"",
          "\", keys.test_toOpenSSHEd25519, \"",
          "\"\nDIR = \"/srv/Work/App2/builds/Reader9/keys/of/a\"\nE = \"",
          "\",\n  \"PKCS8\",\n  \"a\",\n  \"",
          " and an END line, as OpenSSL 3 writes it in PKCS8 form: ",
          "\"\nimport os\nDIR = \"/srv/Work/App2\"\nWIDTH = 64\ndef Wrap(key):\n    # RFC 7468\n   "
          " out = []\n"
          "    while key:\n        out.append(key[:64])\n    return out\n\nNAMES = [\n    "
          "\"PKCS8\",\n"
          "    \"SEC1\",\n    \"OpenSSH\",\n]\nE = \"",
          ""}) {
        const auto text = std::format("a = \"{}{}{}\"\nb = 2\n", kBegin, between, kEnd);
        CAPTURE(text);
        CHECK(clean(text) == std::format("a = \"{}{}{}\"\nb = 2\n", mark, between, kEnd));
        cut_everywhere(text, text.size(), text.size(), nullptr); // no cut moves for it
        // What is stored loses it as ever: there a mark too many costs nothing.
        CHECK(redact(text) == "a = \"" + r() + "\"\nb = 2\n");
    }
    // A key right behind it is one, whatever stood before.
    const auto key = std::format("{}\n{}{}", kBegin, key_body(1), kEnd);
    CHECK(clean(std::format("{}\n{}\n{}\nb", kBegin, kEnd, key)) ==
          std::format("{}\n{}\n{}\nb", mark, kEnd, r()));
}

TEST_CASE("scrub: a name of any length behind a header is no key", "[config][scrub]") {
    // Failure first: 48 letters in a row were taken for a line of a key, so `read` hid the source
    // between a header and the next test with a long name.
    const auto clean = [](std::string_view text) { return lol::config::scrubbed(text, nullptr); };
    const std::string mark = "«the header of a private key»";
    for (const std::string_view source :
         {"func TestParsePrivateKeyReturnsAnErrorWhenTheHeaderIsTruncated(t *testing.T) {",
          "func TestEd25519PrivateKeyIsRejectedWhenTheHeaderIsMissing1(t *testing.T) {",
          "void Sha256WithRsa2048AndAes128CbcAndPbkdf2With4096RoundsIsRead() {",
          "def test_ThatParsingAPrivateKeyFailsWhenItsHeaderIsNotClosed_rsa():",
          "def test_ThatParsingAnEd25519KeyFailsWhenItsHeaderIsNotClosedAtAll_():",
          "class PrivateKeyWithoutAnEndLineIsNotAcceptedByTheReaderException {",
          "use(\"LLVMOrcCAPIDefinitionGeneratorTryToGenerateFunction\")", // 29 % of it capitals
          "--- FAIL: TestParsePrivateKeyReturnsAnErrorWhenTheHeaderIsTruncated"}) {
        const auto text =
            std::format("if (s.contains(\"{}\")) {{\n    parse(s);\n}}\n{}\nend\n", kBegin, source);
        CAPTURE(source);
        CHECK(clean(text) == std::format("if (s.contains(\"{}\")) {{\n    parse(s);\n}}\n{}\nend\n",
                                         mark,
                                         source));
        cut_everywhere(text, text.size(), text.size(), nullptr); // no cut moves for it
    }
    // A line of a key beside a `_` has numbers all over.
    const auto line = lol::test::pem_letters(64);
    CHECK(clean(std::format("{}_{}_x",
                            kBegin,
                            "MIIEvQIBADANBgkqhkiG9w0BAQEFAASCBKcwggSjAgEAAoIBAQDf")) == r() + "_x");
    CHECK_FALSE(clean(std::format("{}\n{}", kBegin, line)).contains(line.substr(0, 12)));
}

TEST_CASE("scrub: a line of a private key without a digit is one", "[config][scrub]") {
    // Failure first: all that a cut had left of a key was such a line, and it was shown.
    const std::string line = "MIIEvQIBADANBgkqhkiGqZyXwVuTsRqPoNmLkJiHgFeDcBaAbCdEfGhIjKlMnOpQ";
    const std::string letters = [&line] {
        std::string out;
        std::ranges::copy_if(
            line, std::back_inserter(out), [](char c) { return c < '0' || c > '9'; });
        return out;
    }();
    REQUIRE(letters.size() == 64);
    for (const auto size : {48UZ, 56UZ, 64UZ}) {
        for (const std::string between : {"\n", "\r\n", "\\n", " ", "_", "\n7: "}) {
            CAPTURE(size, between);
            const auto text = std::format("{}{}{}", kBegin, between, letters.substr(0, size));
            CHECK(lol::config::scrubbed(text, nullptr) == r());
            CHECK(lol::config::scrubbed(text + "\nPASS\n", nullptr) == r() + "\nPASS\n");
        }
    }
}

TEST_CASE("scrub: a line of a private key without a digit is one with a sign in it, too",
          "[config][scrub]") {
    // Failure first: a `+` or `/` ends a piece, and neither half of the line was long enough.
    const auto clean = [](std::string_view text) { return lol::config::scrubbed(text, nullptr); };
    const std::string line = "xewHXJBiQzzicaQUaUUxhuwGZk/TXeQNaxSvzAUzmmHdbXDgumOyzzDMYWEQuzot";
    for (const std::size_t at : {0UZ, 1UZ, 26UZ, 40UZ, 63UZ}) {
        for (const char sign : {'+', '/'}) {
            auto one = line;
            one[26] = 'k';
            one[at] = sign;
            CAPTURE(one);

            struct Form {
                std::string before;
                std::string after;
            };

            for (const auto& [before, after] : std::vector<Form>{{"\n", ""},
                                                                 {"\n", "\nPASS"},
                                                                 {"\r\n", "\r\nb"},
                                                                 {"\\n", "\\n\", 1"},
                                                                 {"\n7: ", "\n8: b"},
                                                                 {"\nk.pem-8-", "\nb"},
                                                                 {"\nweb-1 | ", "\nweb-1 | b"},
                                                                 {"\n  \"", "\\n\" +\n"},
                                                                 {"\n    ", "==\nb"},
                                                                 {" ", ""},
                                                                 {"_", ""}}) {
                CAPTURE(before, after);
                const auto rest = after.starts_with("==") ? after.substr(2) : after;
                CHECK(clean(std::string(kBegin) + before + one + after) == r() + rest);
            }
        }
    }
    // Paths have as many capitals, but something else on their line, or are called.
    const std::string mark = "«the header of a private key»";
    for (const std::string_view source :
         {" * [MDN](https://developer.example.org/docs/Web/API/GPUPipelineError/GPUPipelineError)",
          "[MDN](https://example.org/en-US/docs/Web/API/GPUPipelineError/GPUPipelineError)",
          "import x from \"@types/docs/Web/API/GPUPipelineError/GPUPipelineError\";",
          "see docs/Web/API/GPUPipelineError/GPUPipelineError/XMLHttpRequest/ABC",
          "LLVMOrc/CAPIDefinitionGenerator/TryToGenerateDEFINITIONS/GPU(x);"}) {
        CAPTURE(source);
        CHECK(clean(std::format("{}\n{}\nend\n", kBegin, source)) ==
              std::format("{}\n{}\nend\n", mark, source));
    }
}

TEST_CASE("scrub: keys are counted in a text as they are in the keys themselves",
          "[config][scrub]") {
    using lol::config::holds_each;
    using Counts = std::map<std::string, std::size_t>;
    CHECK(holds_each("", Counts{}));
    CHECK(holds_each("abcdefghijklmnop\nabcdefghijkl\n",
                     Counts{{"abcdefghijkl", 1}, {"ijklmnop", 1}}));
    CHECK_FALSE(holds_each("abcdefghijklmnop", Counts{{"abcdefghijkl", 2}}));
    // One that is a part of another: the file has it twice then, by itself and in there.
    CHECK_FALSE(holds_each("long-one-more", Counts{{"long-one", 1}, {"long-one-more", 1}}));
    CHECK(holds_each("long-one-more long-one", Counts{{"long-one", 1}, {"long-one-more", 1}}));
    // Failure first: two settings with the same key were found in one value that has it twice only
    // with shared letters.
    CHECK_FALSE(holds_each("A=abc123abc123abc\nB=\n", Counts{{"abc123abc", 2}}));
    CHECK(holds_each("A=abc123abc123abc\nB=abc123abc", Counts{{"abc123abc", 2}}));
    CHECK(holds_each("abc123abcabc123abc", Counts{{"abc123abc", 2}}));

    // Against the most places that do not overlap, whichever they are.
    const auto count = [](std::string_view text, std::string_view key) {
        std::vector<std::size_t> most(text.size() + 1); // in the first `end` letters
        for (std::size_t end = 1; end <= text.size(); ++end) {
            most[end] = most[end - 1];
            if (text.substr(0, end).ends_with(key)) {
                most[end] = std::max(most[end], most[end - key.size()] + 1);
            }
        }
        return most.back();
    };
    std::minstd_rand next(5); // NOLINT(bugprone-random-generator-seed): the same ones each time
    const auto random = [&next](std::size_t n) { return (next() >> 8U) % n; };
    const auto letters = [&random](std::size_t size, std::size_t kinds) {
        std::string out;
        while (out.size() < size) {
            out += std::string_view("ab\n").at(random(kinds));
        }
        return out;
    };
    std::size_t held = 0;
    for (int i = 0; i < 4000; ++i) {
        const auto kinds = 1 + random(3);
        const auto text = letters(random(40), kinds);
        Counts keys;
        for (std::size_t n = random(5); n > 0; --n) {
            const auto from = random(text.size() + 1);
            const auto key =
                random(4) == 0 ? letters(1 + random(5), kinds) : text.substr(from, 1 + random(6));
            if (!key.empty()) {
                ++keys[key];
            }
        }
        const bool want = std::ranges::all_of(keys, [&](const auto& one) {
            std::size_t needed = 0;
            for (const auto& [key, times] : keys) {
                needed += times * count(key, one.first);
            }
            return count(text, one.first) >= needed;
        });
        CAPTURE(text, i);
        CHECK(holds_each(text, keys) == want);
        held += want ? 1U : 0U;
    }
    CHECK(held > 500); // and as many are refused
    CHECK(held < 3500);
}

TEST_CASE("scrub: keys that end in one another cost no more than the root of what they hold",
          "[config][scrub]") {
    std::map<std::string, std::size_t> keys;
    std::size_t held = 0;
    for (std::size_t size = 8; size < 72; ++size) { // all 64 of them end at each place
        keys[std::string(size, 'a')] = 1;
        held += size;
    }
    const std::string text(100'000, 'a');
    const auto before = lol::config::bytes_searched();
    CHECK(lol::config::holds_each(text, keys));
    const auto steps = lol::config::bytes_searched() - before;
    CHECK(steps > 64 * text.size());
    CHECK(steps * steps < 4 * held * (text.size() + held) * (text.size() + held));
}

TEST_CASE("scrub: a list of names between a header and an END line is no key", "[config][scrub]") {
    // Failure first: 40 letters with a capital, a small one and a digit were a key, in whatever
    // lines they stood, so `read` hid the list and `write` refused any text without it.
    const auto clean = [](std::string_view text) { return lol::config::scrubbed(text, nullptr); };
    using Names = std::vector<std::string_view>;
    const std::vector<Names> lists{
        {"P256", "P384", "Secp256k1", "BrainpoolP256r1", "BrainpoolP384r1", "BrainpoolP512r1"},
        {"KindEd25519", "KindX25519", "KindEcdsaP256", "KindEcdsaP384", "KindRsa2048"},
        {"sign2", "verify2", "KeyObject", "createHmac", "X509Certificate", "generateKeyPair"},
        {"Aes128Cbc", "Aes192Cbc", "Aes256Cbc", "Aes128Gcm", "Aes256Gcm"},      // of one width
        {"NonZeroI8", "NonZeroI16", "NonZeroI32", "NonZeroI64", "NonZeroI128"}, // many capitals
        {"0x68B5", "0x68A0", "0x68BA", "0x690F", "0x688D", "0x687E", "0x6890", "0x68FD"},
        {"K7QF", "W2ND", "B8RT", "M4XZ", "T9LC", "H3VG", "P6SJ", "D5YU", "N1EA", "C0WK"},
        {"k7qf", "w2nd", "b8rt", "m4xz", "t9lc", "h3vg", "p6sj", "d5yu", "n1ea", "c0wk"},
        {"Alpha", "Gimel", "Delta", "Omega", "Theta", "Sigma", "Kappa", "Zebra", "Quoin"},
        // Its first letters are a SEQUENCE of 62 bytes, and all of them that long.
        {"MD5",
         "SHA1",
         "SHA224",
         "SHA256",
         "SHA384",
         "SHA512",
         "RIPEMD160",
         "Whirlpool",
         "Blake2b",
         "Blake2s",
         "Keccak256",
         "SM3",
         "Streebog",
         "MD4"},
        // Seven letters are the middle width, and enough for a key, but of a few lines only.
        {"Ed25519",
         "Rsa",
         "Argon2id",
         "Blake2b",
         "X448",
         "Secp256k1",
         "Serpent",
         "Md5",
         "Twofish",
         "Camellia",
         "Sha3",
         "HkdfSha256",
         "Whirlpl",
         "Falcon512",
         "ChaCha8",
         "Idea",
         "Rabbit",
         "Bcrypt"},
    };

    struct Source {
        std::string_view text; // {0}: the header, {1}: the list, {2}: the END line
        std::string_view line;
        std::string_view between = "\n";
    };

    const std::vector<Source> sources{
        {"PEM_BEGIN = \"{0}\"\nCURVES = [\n{1}\n]\nPEM_END = \"{2}\"\n", "    \"{}\","},
        {"const begin = \"{0}\"\nconst (\n{1}\n)\nconst end = \"{2}\"\n", "\t{}"},
        {"const b = '{0}';\nconst {{\n{1}\n}} = crypto;\nconst e = '{2}';\n", "  {},"},
        {"Starts with `{0}`:\n\n{1}\n\nand ends with `{2}`.\n", "- `{}`"},
        {"`{0}`\n{1}\n`{2}`\n", "* {}"},
        {"B = \"{0}\"; N = [{1}]; E = \"{2}\"\n", "\"{}\"", ", "},
    };
    for (const auto& names : lists) {
        for (const auto& source : sources) {
            std::string list;
            for (const auto name : names) {
                list += list.empty() ? "" : source.between;
                list += std::vformat(source.line, std::make_format_args(name));
            }
            const auto with = [&](std::string_view header) {
                return std::vformat(source.text, std::make_format_args(header, list, kEnd));
            };
            CHECK(clean(with(kBegin)) == with("«the header of a private key»"));
        }
    }
}

TEST_CASE("scrub: the end of a long line is not near a header", "[config][scrub]") {
    // Failure first: the hash that ends a lock file of one line was a line of the key whose header
    // stands in the line above, so all between them was hidden: `sha512-` reads as `k.pem-8-`.
    for (const std::size_t packages : {50UZ, 1500UZ}) {
        std::string line = "{\"packages\":[";
        for (std::size_t i = 0; i < packages; ++i) {
            line += "{\"name\":\"left-pad\",\"version\":\"1.3.0\"},";
        }
        line += "{\"integrity\":\"sha512-" + lol::test::pem_letters(86) + "==\"}]}\n";
        CAPTURE(line.size());
        CHECK(lol::config::scrubbed(std::format("starts with {}\n{}", kBegin, line), nullptr) ==
              "starts with «the header of a private key»\n" + line);
    }
}

TEST_CASE("scrub: a header that is named hides nothing in front of the next key",
          "[config][scrub]") {
    // The END line of the first one stands behind a key of another label.
    const std::string rsa = std::string("-----BEGIN RSA PRIVATE") + " KEY-----";
    for (const std::size_t width : {5UZ, 12UZ, 64UZ}) {
        CAPTURE(width);
        const auto text = std::format("{}\nname = web\n{}\n{}-----END RSA PRIVATE KEY-----\n{}\n",
                                      kBegin,
                                      rsa,
                                      lol::test::pem_body(400, width),
                                      kEnd);
        CHECK(lol::config::scrubbed(text, nullptr) ==
              std::format("«the header of a private key»\nname = web\n{}\n{}\n", r(), kEnd));
    }
}

TEST_CASE("scrub: a private key is no list for a few letters that are the same",
          "[config][scrub]") {
    // Failure first: the last line of a short key has a few letters, and one was the letter above
    // it. This one, which is made up, has no structure, as one that is encrypted or not whole. By
    // its case and the runs of its letters that long line is none of a key: the END line tells.
    const std::string line =
        std::string("QDECAQEEIAr7+KQzRWC/CMX4vnT9SLb+") + "WDYe2HUPFJa/3GoKI8TNq+VBXZcMRAwQ";
    REQUIRE(line.size() == 64);
    REQUIRE(lol::config::scrubbed(std::format("{}\n{}\n", kBegin, line), nullptr).contains(line));
    // Or the key has that one line, as an Ed25519 key does.
    for (const auto* last : {"", "\nzQcH", "\nQQcH", "\nzDcH==", "\nQDcH", "\nQDEH", "\nQDEC=="}) {
        CAPTURE(last);
        CHECK(lol::config::scrubbed(std::format("a\n{}\n{}{}\n{}\nb\n", kBegin, line, last, kEnd),
                                    nullptr) == "a\n" + r() + "\nb\n");
    }
}

TEST_CASE("scrub: a narrow private key in a diff, a comment or JSON with escaped slashes",
          "[config][scrub]") {
    const auto clean = [](std::string_view text) { return lol::config::scrubbed(text, nullptr); };
    for (const std::size_t width : {1UZ, 2UZ, 3UZ, 5UZ, 8UZ, 12UZ, 15UZ}) {
        for (const std::string_view front : {"+", "//", "-", "// "}) { // on each line of it
            CAPTURE(width, front);
            const auto text = std::format("a\n{0}{1}\n{2}{0}{3}\nb\n",
                                          front,
                                          kBegin,
                                          lol::test::pem_body(64, width, front, "\n"),
                                          kEnd);
            CHECK(clean(text) == std::format("a\n{}{}\nb\n", front, r()));
        }
        auto letters = lol::test::pem_letters(64); // of an Ed25519 key, whose lines are few
        for (std::size_t i = 3; i < letters.size(); i += 7) {
            letters.at(i) = '/';
        }
        std::string body;
        for (std::size_t i = 0; i < letters.size(); ++i) {
            body += letters.at(i) == '/' ? "\\/" : std::string(1, letters.at(i));
            body += i % width == width - 1 ? "\\n" : "";
        }
        CHECK(clean(std::format("{{\"key\":\"{}\\n{}\\n{}\"}}", kBegin, body, kEnd)) ==
              std::format("{{\"key\":\"{}\"}}", r()));
    }
}

TEST_CASE("scrub: a private key is known up to the longest one, its header and END line with it",
          "[config][scrub]") {
    // Whoever searches a part of a file has that much on either side, and no more.
    const auto between = lol::config::kLongestSecret - kBegin.size() - kEnd.size() - 1;
    const auto body = lol::test::pem_body(between, 1).substr(0, between);
    const auto text = std::format("{}\n{}{}\n", kBegin, body, kEnd);
    REQUIRE(text.size() == lol::config::kLongestSecret + 1);
    CHECK(lol::config::scrubbed(text, nullptr) == r() + "\n");
    const auto longer = std::format("{}\n\n{}{}\n", kBegin, body, kEnd);
    CHECK(lol::config::scrubbed(longer, nullptr).starts_with("«the header of a private key»"));
}

TEST_CASE("scrub: a private key between its header and its END line is one at any width",
          "[config][scrub]") {
    // Failure first: a piece of 16 letters was asked for, so one that was wrapped at fewer was
    // taken for a header that a source names, and `read` showed all of it.
    const auto clean = [](std::string_view text) { return lol::config::scrubbed(text, nullptr); };

    struct Form {
        std::string before; // of each line, the header's and the END line's too
        std::string after;
    };

    const auto form = GENERATE(values<Form>({
        {"", "\n"},
        {"", "\r\n"},
        {"", "\\n"},        // in JSON
        {"", "\\\\n"},      // and in JSON in JSON
        {"        ", "\n"}, // a YAML block
        {"\t", "\r\n"},
        {"    \"", "\\n\" +\n"}, // in a source file
        {"  '", "',\n"},
        {"> > ", "\n"},
        {"# ", "\n"},
        {"web-1  | ", "\n"},
        {"", " "}, // folded into one line
        {"", "_"}, // or its line breaks lost in a name
    }));
    for (const auto width : {1UZ, 2UZ, 3UZ, 7UZ, 8UZ, 12UZ, 15UZ, 16UZ, 40UZ, 64UZ, 76UZ}) {
        for (const std::size_t size : {64UZ, 1624UZ}) { // an ed25519 key, and RSA of 2048 bits
            CAPTURE(form.before, form.after, width, size);
            const auto text =
                std::format("a: 1\n{0}{2}{1}{3}{0}-----END PRIVATE KEY-----\nb: 2\n",
                            form.before,
                            form.after,
                            kBegin,
                            lol::test::pem_body(size, width, form.before, form.after));
            if (text.size() > lol::config::kLongestSecret) {
                continue; // further apart than a key is long: the END line is not looked for there
            }
            CHECK(clean(text) == std::format("a: 1\n{}{}\nb: 2\n", form.before, r()));
        }
    }
}

TEST_CASE("scrub: a private key is known by its structure, whatever its seed and its lines are",
          "[config][scrub][slow]") {
    // Failure first: an Ed25519 key with a seed of one byte over and over, wrapped at four letters.
    // Its lines are as alike as those of a list, and `read` showed them.
    struct Form {
        std::string before; // of each line, the header's and the END line's too
        std::string after;
    };

    const auto form = GENERATE(values<Form>({
        {"", "\n"},
        {"", "\r\n"},
        {"", "\\n"},             // in JSON
        {"    \"", "\\n\" +\n"}, // in a source file
        {"  '", "',\n"},
        {"+", "\n"},
        {"// ", "\n"},
        {"12:00 INFO ", "\n"},
        {"", " "}, // folded into one line
    }));
    for (const auto& seed : lol::test::der_seeds()) {
        for (const auto& key : lol::test::der_keys(seed)) {
            for (const std::size_t width : {1UZ,
                                            2UZ,
                                            3UZ,
                                            4UZ,
                                            5UZ,
                                            6UZ,
                                            7UZ,
                                            8UZ,
                                            9UZ,
                                            10UZ,
                                            11UZ,
                                            12UZ,
                                            13UZ,
                                            14UZ,
                                            15UZ,
                                            64UZ}) {
                for (const bool uneven : {false, true}) {
                    std::string text = form.before + key.begin() + form.after;
                    for (std::size_t at = 0, n = 0; at < key.letters.size(); ++n) {
                        const auto size = uneven ? width - n * 5 % width : width;
                        text += form.before + key.letters.substr(at, size) + form.after;
                        at += size;
                    }
                    text += form.before + key.end();
                    if (text.size() > lol::config::kLongestSecret) {
                        continue; // further apart than a key is long
                    }
                    CAPTURE(key.kind, seed, width, uneven, form.before, form.after);
                    CHECK(lol::config::scrubbed("a: 1\n" + text + "\nb: 2\n", nullptr) ==
                          std::format("a: 1\n{}{}\nb: 2\n", form.before, r()));
                }
            }
        }
    }
}

TEST_CASE("scrub: the structure of a private key is found beside what is none of it",
          "[config][scrub]") {
    for (const auto& seed : lol::test::der_seeds()) {
        for (const auto& key : lol::test::der_keys(seed)) {
            for (const std::size_t width : {3UZ, 4UZ, 8UZ, 15UZ}) {
                CAPTURE(key.kind, seed, width);
                std::string comments = key.begin() + "\n";
                std::string levels = "0:01 INFO " + key.begin() + "\n";
                std::string joined = "\"" + key.begin() + "\" + "; // in one line of a source
                for (std::size_t at = 0, n = 0; at < key.letters.size(); at += width, ++n) {
                    const auto line = key.letters.substr(at, width);
                    comments += line + (n % 4 == 1 ? "\nComment: web\n" : "\n");
                    joined += "\"" + line + "\" + ";
                    levels += std::format("0:01 {} {}\n", n % 3 == 0 ? "WARN" : "INFO", line);
                }
                comments += key.end();
                levels += "0:02 INFO " + key.end();
                joined += "\"" + key.end() + "\"";
                if (levels.size() > lol::config::kLongestSecret) {
                    continue;
                }
                CHECK(lol::config::scrubbed(comments, nullptr) == r());
                CHECK(lol::config::scrubbed(joined, nullptr) == "\"" + r() + "\"");
                CHECK(lol::config::scrubbed(levels, nullptr) == "0:01 INFO " + r());
            }
        }
    }
}

TEST_CASE("scrub: a private key in the strings of a source is known, however they are joined",
          "[config][scrub][slow]") {
    // Failure first: a string of one `+` was taken for the sign that joins two of them, and that
    // sign for a letter where a tab stood in front of it, so the key was not as long as it says.
    struct Language {
        std::string quote;
        std::string joiner;
        std::string comment;
        std::string after = {}; // the comment
        std::string end = {};   // of a string, where that is not the quote again
    };

    const auto language = GENERATE(values<Language>({
        {"\"", "+", "//"},                             // Java, JavaScript, C#, Go
        {"'", "+", "#"},                               // Python
        {"`", "+", "/*", " */"},                       // JavaScript
        {"'", ".", "#"},                               // PHP, Perl
        {"\"", "..", "--"},                            // Lua
        {"\"", "<<", "//"},                            // C++
        {"'", "||", "--"},                             // SQL
        {"'", "||", "/* isn't */ --"},                 // and with both of its comments
        {"\"", "&", "'"},                              // Visual Basic
        {"b'", "+", "#", "", "'"},                     // Python, whose `'` stands behind a letter
        {"\"", "", "//"},                              // C
        {"'", "", "#"},                                // Python
        {"\"", ",", "//"},                             // an array
        {"\"", ",", ";"},                              // an assembler
        {"'", ").append(", "//"},                      // a call for each
        {"\"", "\\", ""},                              // a shell
        {"u8R\"(", "", "/*", " */", ")\""},            // the raw strings of C++
        {"R\"pem(", "", "//", "", ")pem\""},           // which may have a name
        {"LR\"x\"y(", "\"\\n\"", "//", "", ")x\"y\""}, // with a quote in it
        {"UR\"R\"MC(", ",", "/*", " */", ")R\"MC\""},
        {"R\"0123456789abcdef(", "", "//", "", ")0123456789abcdef\""}, // the longest one
        {"R\"", "+s(\"\")+", "#", "", "\""}, // of Python, which looks like it: R"MC4C"+s(
        {"r#\"", ",", "//", "", "\"#"},      // of Rust
        {"#\"", "+", "//", "", "\"#"},       // of Swift
        {"R\"", "", "#", "", "\""},          // of Python, and its long ones
        {"rb\"\"\"", "+", "#", "", "\"\"\""},
        {"@\"", "+", "//", "", "\""}, // of C#
    }));
    const auto end = language.end.empty() ? language.quote : language.end;
    std::vector<lol::test::DerKey> keys;
    for (const auto& seed : lol::test::der_seeds()) {
        for (auto& key : lol::test::der_keys(seed)) {
            if (key.letters.size() < 1000) { // not RSA: the longer ones take their time
                keys.push_back(std::move(key));
            }
        }
    }
    std::size_t turn = 0;
    for (std::size_t width = 1; width <= 15; ++width) {
        for (const std::string blank : {"", " ", "\t", " \t "}) {
            for (const std::string line_end : {"", "\n    ", "\r\n\t"}) {
                for (const bool commented : {false, true}) {
                    for (int i = 0; i < 5; ++i) {
                        const auto& key = keys.at(turn++ % keys.size());
                        if (commented && (line_end.empty() || language.comment.empty())) {
                            continue;
                        }
                        const auto between =
                            end + blank + language.joiner + blank +
                            (commented ? " " + language.comment + " the \"web\" key, it's" +
                                             language.after
                                       : "") +
                            line_end + language.quote;
                        std::string text = "k = " + language.quote + key.begin();
                        for (std::size_t at = 0; at < key.letters.size(); at += width) {
                            text += between + key.letters.substr(at, width);
                        }
                        text += between + key.end() + end;
                        if (text.size() > lol::config::kLongestSecret) {
                            continue; // further apart than a key is long
                        }
                        CAPTURE(key.kind, width, text);
                        CHECK(lol::config::scrubbed(text, nullptr) ==
                              "k = " + language.quote + r() + end);
                    }
                }
            }
        }
    }
}

TEST_CASE("scrub: a private key in raw strings of C++, whose names are no letters of it",
          "[config][scrub]") {
    const auto raw = [](std::string_view name, std::string_view text) {
        return std::format("R\"{0}({1}){0}\"", name, text);
    };
    for (const auto& seed : lol::test::der_seeds()) {
        const auto key = lol::test::der_keys(seed).front();
        std::vector<std::string> four;
        for (std::size_t at = 0; at < key.letters.size(); at += 4) {
            four.push_back(key.letters.substr(at, 4));
        }
        const auto rest = [&four](std::size_t from, const auto& literal) {
            std::string out;
            for (std::size_t i = from; i < four.size(); ++i) {
                out += literal(four.at(i), i) + " ";
            }
            return out;
        };
        const auto plain = [](std::string_view text, std::size_t) {
            return std::format("\"{}\"", text);
        };
        for (const std::string name :
             {"pem", "x\"y", "", "\"", "MC4C", "R\"", "R\"R\"x", "//", "'"}) {
            const auto named = [&](std::string_view text, std::size_t) { return raw(name, text); };
            const auto own = [&](std::string_view text, std::size_t i) {
                return raw(std::format("{}{}", i, name), text);
            };
            const auto head = raw(name, key.begin());
            const auto with_first =
                raw(name, "s = R\"y(web)y\"; " + key.begin() + "\n" + four.front());
            const auto foot = raw(name, key.end());
            // Failure first, each of them: the name was taken for letters of the key, a quote in it
            // for the end of the string, and the closer of the header's own string was guessed.
            for (const std::string& source : {
                     head + rest(0, named) + foot,
                     head + " " + rest(0, own) + foot,
                     with_first + " " + rest(1, plain) + "\"" + key.end() + "\"",
                     with_first + "\"\\n\"" + rest(1, plain) + foot,
                     with_first + "\"\\n\"" + rest(1, named) + foot,
                     with_first + "\n" + rest(1, own) + foot,
                     "\"" + key.begin() + "\\n\" /* )" + name + "\" */ " + rest(0, named) + foot,
                 }) {
                auto text = "auto a = R\"x(web)x\", k = " + source + ";\n";
                for (int depth = 0; depth < 3; ++depth) {
                    CAPTURE(name, depth, text);
                    const auto clean = lol::config::scrubbed(text, nullptr);
                    CHECK(clean.contains(r()));
                    CHECK_FALSE(clean.contains("the header"));
                    text = in_json(text);
                }
            }
        }
    }
}

TEST_CASE("scrub: a private key in a source with other quotes and openers around its strings",
          "[config][scrub]") {
    // All in one line, as one piece a line is found by its letters, too.
    for (const auto& seed : lol::test::der_seeds()) {
        const auto key = lol::test::der_keys(seed).front();
        const auto pieces = [&key](std::string_view before, std::string_view after) {
            std::string out;
            for (std::size_t at = 0, n = 2; at < key.letters.size(); at += 8, ++n) {
                out += std::vformat(before, std::make_format_args(n)) + "\"" +
                       key.letters.substr(at, 8) + "\"" + std::string(after);
            }
            return out;
        };
        // Failure first: the last opener in front of the header was taken for that of its string,
        // also one that is only named in there, or in a comment above.
        const auto decoys = [&](std::string_view above, std::string_view inside) {
            return std::format("{}k = R\"pem(as in {} here\n{})pem\" \"\\n\" {}\"\\n{}\";",
                               above,
                               inside,
                               key.begin(),
                               pieces("", " "),
                               key.end());
        };
        // Failure first: the `'` of a number opened a string, which had the next piece outside.
        const auto among = [&](std::string_view before, std::string_view after) {
            const int one = 1;
            const int last = 10;
            return std::format("k = {}\"{}\\n\"{}{}{}\"\\n{}\"{};",
                               std::vformat(before, std::make_format_args(one)),
                               key.begin(),
                               after,
                               pieces(before, after),
                               std::vformat(before, std::make_format_args(last)),
                               key.end(),
                               after);
        };
        // Each with a closer, too, behind that of the header's string.
        auto closed = decoys("// R\"1( R\"2( R\"3( R\"4( R\"5( R\"6( R\"7( R\"8( R\"9(\n", "");
        closed.insert(closed.rfind("\"\\n-----END"),
                      "/* )1\" )2\" )3\" )4\" )5\" )6\" )7\" )8\" )9\" */ ");
        for (const std::string& text : {
                 closed,
                 decoys("", "R\"x("),
                 decoys("// R\"y(\n", "R\"x("),
                 decoys("// R\"y(\n", "LR\"a\"b( R\"( R\"R\"c("),
                 decoys("", "R\"1( R\"2( R\"3( R\"4( R\"5( R\"6( R\"7( R\"8( R\"9( R\"a("),
                 among("{{{}'000, ", "}, "),
                 among("{{0x{}F'FF'00, ", "}, "),
                 among("{{'\"', {}'000, ", "}, "),
                 among("{{'\\\"', 'x', {}, ", "}, "),
                 among("({}, ", " as &'static str), "),
                 among("(x' {} <> ", " <> f'), "),
             }) {
            CAPTURE(text);
            const auto clean = lol::config::scrubbed(text, nullptr);
            CHECK(clean.contains(r()));
            CHECK_FALSE(clean.contains("the header"));
        }
    }
}

TEST_CASE("scrub: a raw string is known by its name whatever others are named around it",
          "[config][scrub]") {
    // Failure first: a few of them were tried, the last ones or those that are closed first. Here
    // each has its closer, in front of the right one or behind it, and there may be many.
    const std::string signs = "_-.:;,!?#%&*<>[]{}|~^";
    std::vector<std::string> names; // none has a letter of a key in it
    for (const char a : signs) {
        for (const char b : signs) {
            names.push_back({a, b});
        }
    }
    for (const auto& key : lol::test::der_keys(lol::test::der_seeds().back())) {
        for (const std::size_t many : {8UZ, 9UZ, 40UZ}) {
            const auto list = [&](std::string_view before, std::string_view after) {
                std::string out;
                for (const auto& name : std::span(names).first(many)) {
                    out.append(before).append(name).append(after);
                }
                return out;
            };
            const auto open = list("R\"", "(");
            const auto close = list(")", "\"");
            std::string pieces;
            for (std::size_t at = 4; at < key.letters.size(); at += 8) {
                pieces += std::format(" R\"pem({})pem\"", key.letters.substr(at, 8));
            }
            const auto text =
                [&](std::string_view above, std::string_view in, std::string_view on) {
                    return std::format("{}k = R\"pem({}{} {}\n{})pem\"{}{};\n",
                                       above,
                                       in,
                                       key.begin(),
                                       on,
                                       key.letters.substr(0, 4),
                                       pieces,
                                       " \"" + key.end() + "\"");
                };
            CAPTURE(key.kind, many);
            CHECK(lol::config::scrubbed(text("// " + open + "\n", "", close), nullptr) ==
                  "// " + open + "\nk = R\"pem(" + r() + "\";\n");
            CHECK(lol::config::scrubbed(text("", open, close), nullptr) ==
                  "k = R\"pem(" + open + r() + "\";\n");
        }
    }
}

TEST_CASE("scrub: a cut in front of a private key takes nothing that does not belong to it",
          "[config][scrub][cut]") {
    // Failure first: any `R"` above was taken for the start of the string that the header is in.
    const auto key = lol::test::der_keys(lol::test::der_seeds().back()).front();
    std::string narrow = key.begin() + "\n";
    for (std::size_t at = 0; at < key.letters.size(); at += 4) {
        narrow += key.letters.substr(at, 4) + "\n";
    }
    narrow += key.end();
    // With a word behind each, only the strings are the key.
    std::string noted;
    for (std::size_t at = 0; at < key.letters.size(); at += 4) {
        noted += " \"" + key.letters.substr(at, 4) + "\" // web\n";
    }
    noted += " \"" + key.end() + "\";";
    for (const std::string above : {"name = \"R\"\n", "// see R\"pem(\n", "k = R\"x(1)x\";\n"}) {
        for (const auto& [before, source] :
             {std::pair{above, narrow}, {above + "k = \"", key.begin() + "\"" + noted}}) {
            CAPTURE(before);
            const auto text = before + source;
            REQUIRE(lol::config::scrubbed(text, nullptr).starts_with(before + r()));
            for (const auto at : {0UZ, 1UZ, 40UZ}) {
                CHECK(lol::config::first_bytes(text, before.size() + at, nullptr) == before);
            }
        }
    }
    // Of two with the name the last one is enough to know the key by, in JSON as well.
    for (const bool json : {false, true}) {
        const auto as = [json](std::string text) { return json ? in_json(text) : text; };
        const auto front = as("// R\"pem(\nk = ");
        const auto twice = front + as("R\"pem(" + key.begin() + ")pem\"" +
                                      in_mixed_strings(key.letters, 4) + " \"" + key.end() + "\";");
        CHECK(lol::config::first_bytes(twice, front.size() + 20, nullptr) == front);
        CHECK(lol::config::scrubbed(
                  lol::config::last_bytes(twice, twice.size() - front.size(), nullptr), nullptr) ==
              as("R\"pem(") + r() + as("\";"));
    }
}

TEST_CASE("scrub: a private key in raw strings may be as long as any, and is cut with its opener",
          "[config][scrub][cut]") {
    // Failure first: what stands in front of the header, and says how its string is closed, counted
    // against the 16 KiB. And a cut between the two left a key that nobody knew any more.
    const auto key = lol::test::der_keys(lol::test::der_seeds().front()).at(3);
    REQUIRE(key.kind == "PKCS#1");
    const auto pieces = in_mixed_strings(key.letters, 8);
    for (const std::size_t in_front : {6UZ, 100UZ, 256UZ}) { // from the opener to the header
        for (const std::size_t size : {lol::config::kLongestSecret, 10'000UZ}) {
            const auto opener = "R\"pem(" + std::string(in_front - 6, '#');
            auto span = key.begin() + ")pem\"" + pieces;
            const auto foot = " R\"pem(" + key.end();
            span += std::string(size - span.size() - foot.size(), ' ') + foot;
            const auto before = std::string(20'000, '.') + "\nk = ";
            const auto text =
                std::format("{}{}{})pem\";\n{}", before, opener, span, std::string(20'000, '-'));
            const auto whole = lol::config::scrubbed(text, nullptr);
            CAPTURE(in_front, size);
            CHECK(whole ==
                  std::format("{}{}{})pem\";\n{}", before, opener, r(), std::string(20'000, '-')));
            const auto header = before.size() + opener.size();
            for (const auto at : {before.size() + 1,
                                  before.size() + 5,
                                  header,
                                  header + 1,
                                  header + (size / 2),
                                  header + size - 1}) {
                CAPTURE(at);
                CHECK(lol::config::first_bytes(text, at, nullptr) == before);
                CHECK(lol::config::last_bytes(text, text.size() - at, nullptr) ==
                      std::string_view(text).substr(header + size));
            }
            CHECK(whole.ends_with(lol::config::scrubbed(
                lol::config::last_bytes(text, text.size() - before.size(), nullptr), nullptr)));
        }
    }
}

TEST_CASE("scrub: wherever a source with a private key is cut, no part shows any of it",
          "[config][scrub][cut][slow]") {
    // A part of a text is scrubbed later by whoever stores or sends it, so it has to have the key
    // with all that says what it is, or nothing of it: it is then a part of the scrubbed whole.
    std::minstd_rand next(11); // NOLINT(bugprone-random-generator-seed): the same texts each time
    const auto any = [&next](std::size_t n) { return (next() >> 4U) % n; };
    const std::vector<std::string> names{"", "pem", "x\"y", "MC4C", "R\"", "0123456789abcdef"};
    const std::vector<std::string> gaps{
        " ", "\n  ", "\t\"\\n\" ", " // it's R\"x(\n", " /* \"web\" */ "};
    const auto seeds = lol::test::der_seeds();
    for (int n = 0; n < 60; ++n) {
        const auto keys = lol::test::der_keys(seeds.at(any(seeds.size())));
        const auto& key = keys.at(any(3)); // the short ones
        const auto shared = names.at(any(names.size()));
        const auto kind = any(4); // plain strings, raw ones, each with its own name, any of them
        const auto literal = [&](const std::string& text) {
            if (kind == 0 || (kind == 3 && any(2) == 0)) {
                return "\"" + text + "\"";
            }
            const auto name = kind == 2 ? names.at(any(names.size())) : shared;
            return std::format("R\"{0}({1}){0}\"", name, text);
        };
        const auto width = 4 + any(12);
        auto text = std::string(any(2) * any(600), '.') +
                    "\nk = " + literal((any(3) == 0 ? "as in R\"y( here " : "") + key.begin());
        for (std::size_t at = 0; at < key.letters.size(); at += width) {
            text += gaps.at(any(gaps.size())) + literal(key.letters.substr(at, width));
        }
        text += " " + literal(key.end()) + ";\nport = 1\n";
        if (any(3) == 0) { // in JSON
            text = "{\"source\": \"" + in_json(text) + "\"}\n";
        }
        CAPTURE(text);
        const auto whole = lol::config::scrubbed(text, nullptr);
        REQUIRE(whole.contains(r()));
        REQUIRE_FALSE(whole.contains("the header"));
        for (auto at = 1 + any(5); at < text.size(); at += 1 + any(9)) {
            CAPTURE(at);
            const auto start = lol::config::first_bytes(text, at, nullptr);
            CHECK(whole.starts_with(lol::config::scrubbed(start, nullptr)));
            const auto end = lol::config::last_bytes(text, text.size() - at, nullptr);
            const auto end_clean = lol::config::scrubbed(end, nullptr);
            CHECK(whole.ends_with(end_clean));
            const auto middle = lol::config::first_bytes(end, end.size() / 2, nullptr);
            CHECK(end_clean.starts_with(lol::config::scrubbed(middle, nullptr)));
        }
    }
}

TEST_CASE("scrub: the strings of a source that has a private key may stand in other text",
          "[config][scrub]") {
    const auto lines =
        [](const lol::test::DerKey& key, std::string_view before, std::string_view after) {
            std::string out;
            for (std::size_t at = 0; at < key.letters.size(); at += 7) {
                out += std::string(before) + key.letters.substr(at, 7) + std::string(after);
            }
            return out;
        };
    for (const auto& seed : lol::test::der_seeds()) {
        const auto key = lol::test::der_keys(seed).front();
        CAPTURE(seed);
        // Quotes of both kinds, blanks and breaks inside, a word in front of the header.
        CHECK(lol::config::scrubbed("k = 'web: " + key.begin() + "\\n' + \"" +
                                        lines(key, " ", "\\n\" + '' + \"") + key.end() + "\"",
                                    nullptr) == "k = 'web: " + r() + "\"");
        // A tab, which is no letter, and letters by their number.
        std::string numbered;
        for (const char c : lines(key, "'\\t", "\\n' + ")) {
            numbered += c == 'A' ? "\\x41" : std::string(1, c);
        }
        CHECK(
            lol::config::scrubbed("k = '" + key.begin() + "' + " + numbered + "'" + key.end() + "'",
                                  nullptr) == "k = '" + r() + "'");
        // All of it in one raw string of C++, whose end may have a name.
        for (const std::size_t width : {4UZ, 15UZ, 16UZ, 64UZ}) {
            std::string pem = key.begin() + "\n";
            for (std::size_t at = 0; at < key.letters.size(); at += width) {
                pem += key.letters.substr(at, width) + "\n";
            }
            CHECK(lol::config::scrubbed("k = R\"pem(" + pem + key.end() + "\n)pem\";", nullptr) ==
                  "k = R\"pem(" + r() + "\n)pem\";");
        }
        // The header is in a comment, or all of the source is one.
        CHECK(lol::config::scrubbed("# " + key.begin() + "\nk = (" + lines(key, "'", "' # it's\n") +
                                        ")\n# " + key.end(),
                                    nullptr) == "# " + r());
        CHECK(lol::config::scrubbed("// \"" + key.begin() + "\" <<\n" +
                                        lines(key, "// \"", "\" <<\n") + "// \"" + key.end() + "\"",
                                    nullptr) == "// \"" + r() + "\"");
        // A notebook has a source in JSON, and a log may have that in JSON again.
        auto source = "\"" + key.begin() + "\" + // it's\n" + lines(key, "\"", "\" + // it's\n") +
                      "\"" + key.end() + "\"";
        for (int depth = 1; depth <= 4; ++depth) {
            source = "\"" + in_json(source) + "\"";
            CAPTURE(depth, source);
            const auto clean = lol::config::scrubbed(source, nullptr);
            CHECK(clean.contains(r()));
            CHECK_FALSE(clean.contains(key.letters.substr(0, 7)));
        }
        // JSON as some write it.
        std::string body;
        for (const char c : lines(key, "", "\n")) {
            body += c == '+' ? "\\u002B" : c == '/' ? "\\/" : c == '\n' ? "\\n" : std::string(1, c);
        }
        CHECK(lol::config::scrubbed("{\"k\":\"" + key.begin() + "\\n" + body + key.end() + "\"}",
                                    nullptr) == "{\"k\":\"" + r() + "\"}");
    }
}

TEST_CASE("scrub: the name of OpenSSH's format alone is no key", "[config][scrub]") {
    // Failure first: whoever looks for one has that name between the two lines, in pieces or not.
    const auto text = [](std::string_view letters) {
        std::string out = "-----BEGIN OPENSSH PRIVATE"
                          " KEY-----\n";
        for (std::size_t at = 0; at < letters.size(); at += 8) {
            out += std::string(letters.substr(at, 8)) + "\n";
        }
        return out + "-----END OPENSSH PRIVATE KEY-----";
    };
    const std::string name = "b3BlbnNzaC1rZXktdjEA";
    for (const auto& letters : {name, name + "AAAA", name + "BBBBBB"}) {
        CAPTURE(letters);
        CHECK(lol::config::scrubbed(text(letters), nullptr)
                  .starts_with("«the header of a private key»\nb3BlbnNz\n"));
    }
    CHECK(lol::config::scrubbed(text(name + "AAAABG5v"), nullptr) == r());
}

TEST_CASE("scrub: a private key that is not whole is known by its letters", "[config][scrub]") {
    // The structure says to the byte how long it is. Without it the letters of a random seed are
    // still those of a key, and the ones of a seed of zeros could be anything.
    const auto text =
        [](const lol::test::DerKey& key, std::string_view letters, std::size_t width = 4) {
            std::string out = key.begin() + "\n";
            for (std::size_t at = 0; at < letters.size(); at += width) {
                out += std::string(letters.substr(at, width)) + "\n";
            }
            return out + key.end();
        };
    const auto zeros = lol::test::der_keys(lol::test::der_seeds().front()).front();
    const auto random = lol::test::der_keys(lol::test::der_seeds().back()).front();
    CHECK(lol::config::scrubbed(text(zeros, zeros.letters), nullptr) == r());
    for (const auto& letters :
         {zeros.letters.substr(0, zeros.letters.size() - 1), zeros.letters + "AAAA"}) {
        CAPTURE(letters);
        CHECK(lol::config::scrubbed(text(zeros, letters), nullptr)
                  .starts_with("«the header of a private key»\nMC4C\n"));
    }
    // All of it, and a line of something else behind it; or all but its last line, or but two.
    REQUIRE(zeros.letters.size() == 64);
    CHECK(lol::config::scrubbed(text(zeros, zeros.letters.substr(0, 60), 12), nullptr) == r());
    CHECK(lol::config::scrubbed(text(zeros, zeros.letters.substr(0, 48), 12), nullptr) != r());
    CHECK(lol::config::scrubbed(text(zeros, zeros.letters + "AA"), nullptr) == r());
    CHECK(lol::config::scrubbed(text(random, random.letters), nullptr) == r());
    std::string joined = "\"" + random.begin() + "\""; // in one line of a source
    for (std::size_t at = 0; at + 4 < random.letters.size(); at += 4) {
        joined += "\t+ \"" + random.letters.substr(at, 4) + "\"";
    }
    CHECK(lol::config::scrubbed(joined + " + \"" + random.end() + "\"", nullptr) ==
          "\"" + r() + "\"");
    for (const auto& letters :
         {random.letters.substr(0, random.letters.size() - 1), random.letters + "AA"}) {
        CAPTURE(letters);
        CHECK(lol::config::scrubbed(text(random, letters), nullptr) == r());
    }
}

TEST_CASE(
    "scrub: a private key whose lines are numbered or uneven, between its header and END line",
    "[config][scrub]") {
    const auto clean = [](std::string_view text) { return lol::config::scrubbed(text, nullptr); };
    const auto letters = lol::test::pem_letters(400);
    std::string numbered;
    std::string uneven;
    std::string sealed = "1: Proc-Type: 4,ENCRYPTED\n2: DEK-Info: AES-128-CBC,0A1B2C3D\n3: \n";
    for (std::size_t at = 0, n = 1; at < letters.size(); ++n) {
        const auto width = 5 + (n * 7 % 9);
        const auto line = std::string_view(letters).substr(at, width);
        numbered += std::format("k.pem-{}-{}\n", n + 8, line);
        uneven += std::format("{}{}\n", std::string(n % 3, ' '), line);
        sealed += std::format("{}: {}\n", n + 3, line);
        at += width;
    }
    for (const auto& body :
         {numbered + "k.pem-99-", uneven, uneven + "Zm9v==", sealed + "98: ==\n99: "}) {
        CAPTURE(body);
        CHECK(clean(std::format("a\n{}\n{}{}\nb\n", kBegin, body, kEnd)) ==
              std::format("a\n{}\nb\n", r()));
    }
    // One of 32 bytes without its public part (`openssl ec -no_public`), whose `+` and `/` leave no
    // piece with a digit, and one that is broken off, its line breaks lost in a name.
    const std::string ec = "MDICAQEEIabcdefghijkl+nopqrstuvwxyzabcdef/hijklmnopqrstu+wxyzoAoG";
    CHECK(clean(std::format("{}\n{}\nCCqG\n{}\nb", kBegin, ec, kEnd)) == r() + "\nb");
    CHECK(clean(std::format("{}_{}", kBegin, lol::test::pem_body(256, 64, "", "_"))) == r() + "_");
}

TEST_CASE("scrub: a line that is none of a private key's, between its lines, hides none of them",
          "[config][scrub]") {
    // Failure first: one line with something else in front was enough to take the header for one
    // that a source names, and `read` showed the body.
    const auto clean = [](std::string_view text) { return lol::config::scrubbed(text, nullptr); };
    const auto letters = lol::test::pem_letters(400);
    for (std::size_t width = 1; width <= 16; ++width) {
        std::string log; // of a program that names the level in front
        for (std::size_t at = 0, n = 0; at < letters.size(); at += width, ++n) {
            log += std::format("12:00:{} {} web: {}\n",
                               n,
                               n % 3 == 0 ? "WARN" : "INFO",
                               std::string_view(letters).substr(at, width));
        }
        CAPTURE(width);
        CHECK(clean(std::format("{}\n{}12:01:00 INFO web: {}\nb\n", kBegin, log, kEnd)) ==
              r() + "\nb\n");
        for (const std::string_view other :
             {"# the key of web-1", "Comment: web", "web", "a b/c"}) {
            for (const std::size_t place : {0UZ, 1UZ, 3UZ}) { // the first line, or behind some
                CAPTURE(other, place);
                std::string body;
                for (std::size_t at = 0, n = 0; at < letters.size(); at += width, ++n) {
                    body += n == place ? std::format("{}\n", other) : "";
                    body += std::format("{}\n", std::string_view(letters).substr(at, width));
                }
                CHECK(clean(std::format("a\n{}\n{}{}\nb\n", kBegin, body, kEnd)) ==
                      std::format("a\n{}\nb\n", r()));
            }
        }
    }
}

TEST_CASE("scrub: a configured key that ends in a return is known by what stands before it",
          "[config][scrub]") {
    // Failure first: a value of eight bytes was seven without the return, so it was no key at all.
    const Scrubber known{std::vector<std::string>{"hunter2\r"}};
    for (const std::string_view behind :
         {"\rand more", "\r\nb", "\nb", "\r", "", " b", "\r\r\nb"}) {
        const auto text = std::format("key=hunter2{}", behind);
        const auto want = std::format("key={}{}", r(), behind);
        CAPTURE(text);
        CHECK(known.scrub(text) == want);
        CHECK(known.holds_literal(text));
        for (std::size_t size = 1; size < text.size(); ++size) {
            ScrubStream stream{known};
            std::string out;
            for (std::size_t from = 0; from < text.size(); from += size) {
                out += stream.push(std::string_view(text).substr(from, size));
            }
            CHECK(out + stream.finish() == want);
        }
    }
    // Any number of them, on either side, and one within the key that ends no line is a letter.
    CHECK(Scrubber{std::vector<std::string>{"hunter2\r\r"}}.scrub("a hunter2\r\rb") ==
          "a " + r() + "\r\rb");
    CHECK(Scrubber{std::vector<std::string>{"\rhunter2"}}.scrub("a \rhunter2b") ==
          "a \r" + r() + "b");
    for (const std::string key : {"hun\rter2", "hunter\r\r2"}) {
        CAPTURE(key);
        const Scrubber one{std::vector{key}};
        CHECK(one.scrub("a " + key + "b") == "a " + r() + "b");
        CHECK(one.scrub("a hunter2 b") == "a hunter2 b");
    }
    // One of seven is none, with the line end that a file gave it or without. Nor is one that has
    // eight bytes only by its line ends: any blank lines were a key.
    const Scrubber none{std::vector<std::string>{
        "hunter2", "short\r", "\r\n\r\n\r\n\r\n", "a\r\nb\r\nc\r\n", "\r\r\n\r\n\r\n\r"}};
    for (const std::string_view text :
         {"hunter2 short\r\n", "x\n\n\n\n\n\ny\n", "a\nb\nc\n", "\r\r\r\n"}) {
        CHECK(none.scrub(text) == text);
    }
}

TEST_CASE("scrub: the line ends around a configured key are none of it", "[config][scrub]") {
    // Failure first: one made with `echo` ended in a break. Without it, as in a request or in
    // quotes, it was no key, and with it one over several lines.
    for (const std::string configured :
         {"alpha-9876\n", "alpha-9876\r\n", "\nalpha-9876", "\r\n\nalpha-9876\n\r\n"}) {
        CAPTURE(configured);
        const Scrubber known{std::vector{configured}};
        CHECK(known.scrub("\"alpha-9876\" alpha-9876") == std::format("\"{0}\" {0}", r()));
        CHECK(known.scrub("x\r\nalpha-9876\r\ny") == "x\r\n" + r() + "\r\ny");
    }
    // They count as one letter, however many there are: a short word or blank lines are no key.
    const Scrubber none{
        std::vector<std::string>{"\n\n\n\n\n\n\n\n\n", "short\n\n\n\n", "a\nb\nc\n"}};
    CHECK(none.scrub("a\n\n\n\n\n\n\n\n\n\n\nshort\n\n\n\na\nb\nc\n") ==
          "a\n\n\n\n\n\n\n\n\n\n\nshort\n\n\n\na\nb\nc\n");
}

TEST_CASE("scrub: a stream finds a configured key with returns anywhere, cut at any place",
          "[config][scrub]") {
    // Failure first: a return at the end of a chunk may be that of a line end, so it was passed
    // over. Where it was the last letter of a long key, all of the key went out.
    const auto one_mark = [](std::string text) { // for keys side by side, as scrub() has it
        for (auto at = text.find(r() + r()); at != std::string::npos; at = text.find(r() + r())) {
            text.erase(at, r().size());
        }
        return text;
    };
    const auto same = [&one_mark](const std::string& key, const std::string& text) {
        const Scrubber known{std::vector{key}};
        const auto want = known.scrub(text);
        for (std::size_t cut = 0; cut <= text.size(); ++cut) {
            ScrubStream stream{known};
            auto out = stream.push(std::string_view(text).substr(0, cut));
            out += stream.push(std::string_view(text).substr(cut));
            out = one_mark(out + stream.finish());
            if (out != want) {
                CAPTURE(key, text, cut);
                CHECK(out == want);
                return;
            }
        }
        for (std::size_t size = 1; size < 6; ++size) {
            ScrubStream stream{known};
            std::string out;
            for (std::size_t from = 0; from < text.size(); from += size) {
                out += stream.push(std::string_view(text).substr(from, size));
            }
            CAPTURE(key, text, size);
            CHECK(one_mark(out + stream.finish()) == want);
        }
    };
    const std::string key = "correct-horse-battery-staple-0123456789-abcdef";
    CHECK(Scrubber{std::vector{key + "\r\r"}}.scrub("log: " + key + "\r\rand more") ==
          "log: " + r() + "\r\rand more");
    same(key + "\r\r", "log: " + key + "\r\rand more");
    // A text that was cut behind it, as a page or an excerpt is.
    CHECK(Scrubber{std::vector{key + "\r\r"}}.scrub("log: " + key + "\r") == "log: " + r() + "\r");
    std::minstd_rand next(11); // NOLINT(bugprone-random-generator-seed): the same ones each time
    const auto random = [&next](std::size_t n) { return (next() >> 8U) % n; };
    const auto letters = [&random](std::size_t size) {
        std::string out;
        while (out.size() < size) {
            out += std::string_view("abcdef\r\r\n").at(random(9));
        }
        return out;
    };
    for (int i = 0; i < 100; ++i) {
        const auto one = letters(8 + random(60));
        std::string text = letters(random(20));
        for (int part = 0; part < 4; ++part) {
            const auto cut = random(one.size());
            std::string dos; // it with the line ends of another system
            for (const char c : one) {
                dos += c == '\n' ? "\r\n" : std::string(1, c);
            }
            text += std::array{one, one.substr(0, cut), one.substr(cut), dos}.at(random(4));
            text += letters(random(8));
        }
        same(one, text);
        // Nor does a page or an excerpt end inside one, whatever is scrubbed later.
        const Scrubber known{std::vector{one}};
        const auto rest = [&known](std::string_view part) { // what is no key
            auto out = known.scrub(part);
            for (auto at = out.find(r()); at != std::string::npos; at = out.find(r())) {
                out.erase(at, r().size());
            }
            return out;
        };
        for (std::size_t max = 0; max <= text.size(); ++max) {
            const bool first =
                rest(text).starts_with(rest(lol::config::first_bytes(text, max, &known)));
            const bool last =
                rest(text).ends_with(rest(lol::config::last_bytes(text, max, &known)));
            if (!first || !last) {
                CAPTURE(one, text, max);
                CHECK(first);
                CHECK(last);
                break;
            }
        }
    }
}

TEST_CASE("scrub: a configured key is found whatever line ends it or the text has",
          "[config][scrub]") {
    // Failure first: one of `\n` was none in a file of `\r\n`, nor the other way round.
    const std::string lf = "alpha-1111\nbravo-2222\ncharlie-3333";
    const std::string crlf = "alpha-1111\r\nbravo-2222\r\ncharlie-3333";
    const std::string mixed = "alpha-1111\r\nbravo-2222\ncharlie-3333";
    for (const auto& configured : {lf, crlf, mixed, crlf + "\r"}) {
        const Scrubber known{std::vector{configured}};
        for (const auto& written : {lf, crlf, mixed}) {
            CAPTURE(configured, written);
            const auto text = std::format("a\r\nkey = {} # mine\r\nb\r\n", written);
            const auto want = std::format("a\r\nkey = {} # mine\r\nb\r\n", r());
            CHECK(known.scrub(text) == want);
            CHECK(lol::config::scrubbed(text, &known) == want);
            CHECK(known.holds_literal(text));
            const auto at = text.find("alpha");
            cut_everywhere(text, at, at + written.size(), &known);
            for (std::size_t size = 1; size < 20; ++size) {
                ScrubStream stream{known};
                std::string out;
                for (std::size_t from = 0; from < text.size(); from += size) {
                    out += stream.push(std::string_view(text).substr(from, size));
                }
                CHECK(out + stream.finish() == want);
            }
            // The start of one at the end of a text that goes on is held back whole.
            for (std::size_t end = at + 1; end < at + written.size(); ++end) {
                CHECK(lol::config::first_bytes(text.substr(0, end), 400, &known, true) ==
                      text.substr(0, at));
            }
        }
    }
    // One that starts with the break, and a return that ends no line is a letter as any other.
    const Scrubber known{std::vector<std::string>{"\nalpha-1111", "a\nbravo-2222", "delta\r4444"}};
    CHECK(known.scrub("x\r\nalpha-1111.") == "x\r\n" + r() + "."); // it is none of the key
    CHECK(known.scrub("a\r\nbravo-2222.") == r() + ".");
    CHECK(known.scrub("delta\r4444 delta4444") == r() + " delta4444");
}

TEST_CASE("scrub: what follows a broken-off private key is not taken for its last line",
          "[config][scrub]") {
    // Failure first: any one word was, so a judge read a test's output without its `PASS`.
    const auto clean = [](std::string_view text) { return lol::config::scrubbed(text, nullptr); };
    const std::string line = "MIIEvQIBADANBgkqhkiG9w0BAQEFAASCBKcwggSjAgEAAoIBAQDf/0+aBcDeFgHi\n";
    const auto broken = std::format("{}\n{}{}", kBegin, line, line);
    for (const std::string_view next : {"PASS",
                                        "FAIL",
                                        "ok",
                                        "Done.",
                                        "exit=0",
                                        "12",
                                        "  | PASS",
                                        "+PASS",
                                        "==============",
                                        "BUILDSUCCESSFULWITHOUTWARNINGS",
                                        "FAIL src/a_test.go:12",
                                        "=== RUN"}) {
        CAPTURE(next);
        CHECK(clean(std::format("{}{}\nb\n", broken, next)) ==
              std::format("{}\n{}\nb\n", r(), next));
        CHECK(clean(std::format("{}{}", broken, next)) == std::format("{}\n{}", r(), next));
    }
    // One that can be its last line is, behind a number or a name, too.
    for (const std::string_view last :
         {"q8Zt1wA", "qZtw+A", "qZ/tw", "qZtwAA==", "  | qZtw=", "k.pem-3-q8Zt"}) {
        CAPTURE(last);
        CHECK(clean(std::format("{}{}\nPASS\n", broken, last)) == r() + "\nPASS\n");
    }
}

TEST_CASE("scrub: a header that is only named is none of the key's behind it", "[config][scrub]") {
    // Failure first: the END line of the key closed the header that a text only named before it,
    // and all that stood between the two was gone.
    const auto clean = [](std::string_view text) { return lol::config::scrubbed(text, nullptr); };
    const std::string mark = "«the header of a private key»";
    const std::string prose = "a.go:3: this is what the parser looks for\nFAIL TestParse (0.02s)\n";
    const auto key = std::format("{}\n{}{}", kBegin, key_body(5), kEnd);
    CHECK(clean(std::format("looks for {}\n{}{}\nb\n", kBegin, prose, key)) ==
          std::format("looks for {}\n{}{}\nb\n", mark, prose, r()));
    // Not one that is broken off, either, and each of them is looked at by itself.
    CHECK(
        clean(std::format("{0}\n{1}{0}\n{1}{0}\n{2}{1}{3}\nb", kBegin, prose, key_body(5), key)) ==
        std::format("{0}\n{1}{0}\n{1}{2}\n{1}{2}\nb", mark, prose, r()));
    // So it is for a cut: only one that goes through the key moves.
    const auto text = std::format("{}\n{}{}\nb\n", kBegin, prose, key);
    cut_everywhere(text, text.rfind(kBegin), text.rfind(kEnd) + kEnd.size(), nullptr);
}

TEST_CASE("cut: it is the same far inside a long text", "[config][scrub]") {
    const std::string secret = "sk-ant-"
                               "api03-abcDEF123456ghiJKL7890";
    std::string text(300'000, '.');
    const std::size_t at = 150'000;
    text.replace(at, secret.size(), secret);
    CHECK(lol::config::first_bytes(text, at + 9, nullptr).size() == at);
    CHECK(lol::config::last_bytes(text, text.size() - at - 9, nullptr).size() ==
          text.size() - at - secret.size());
    CHECK(lol::config::first_bytes(text, at + secret.size(), nullptr).size() == at + secret.size());

    const auto key = std::format("{}\n{}{}", kBegin, key_body(190), kEnd); // 12.5 KB
    text.replace(at, key.size(), key);
    CHECK(lol::config::first_bytes(text, at + 12'000, nullptr).size() == at);
    CHECK(lol::config::last_bytes(text, text.size() - at - 100, nullptr).size() ==
          text.size() - at - key.size());
}

TEST_CASE("cut: the start of a longer text ends before what may be a key's", "[config][scrub]") {
    const std::vector<std::string> secrets{"correct-horse-battery"};
    const Scrubber known{secrets};
    const auto part = [&known](std::string_view text) {
        return lol::config::first_bytes(text, text.size(), &known, /*more=*/true);
    };
    CHECK(part("a=correct-hor") == "a=");
    CHECK(part("a=correct-horse-battery b") == "a=correct-horse-battery b");
    CHECK(part("a=sk-ant-api0") == "a="); // too short yet
    CHECK(part("a=ghp_"
               "abcdefghijklmnopqrstuvwxyzABCDEFGHIJ") == "a="); // it may go on
    CHECK(part(std::format("k: {}\\n{}", kBegin, key_body(1, "\\n").substr(0, 70))) == "k: ");
    CHECK(part(std::format("k: {}\n{}", kBegin, key_body(1).substr(0, 65))) ==
          "k: "); // a whole line
    CHECK(part("nothing here") == "nothing here");
}

TEST_CASE("cut: never inside a character", "[config][scrub]") {
    const std::string text = "a€€sk-ant-"
                             "api03-abcDEF123456ghiJKL7890€b";
    const auto key = text.find("sk-");
    CHECK(lol::config::first_bytes(text, 3, nullptr) == "a");
    CHECK(lol::config::first_bytes(text, key + 4, nullptr) == "a€€");
    CHECK(lol::config::first_bytes(text, text.size() - 2, nullptr).ends_with("7890"));
    CHECK(lol::config::last_bytes(text, 3, nullptr) == "b");
    CHECK(lol::config::last_bytes(text, text.size() - key - 4, nullptr) == "€b");
    CHECK(lol::config::last_bytes(text, text.size() - 2, nullptr) == text.substr(4));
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

    // One line with a private key broken off in it over and over: failure first, for each of them
    // the end of the line was looked for, and half of this took a minute.
    std::string line;
    while (line.size() < std::size_t{6} * 1024 * 1024) {
        line += std::format("{} MIIEvQIBADANBgkqhkiG9w0B{} ", kBegin, std::string(600, '.'));
    }
    CHECK_FALSE(lol::config::scrubbed(line, nullptr).contains("MIIEvQ"));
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

TEST_CASE("scrub: a secret as short as its owner says is one", "[config][scrub]") {
    // An MCP server's own, in what that prints: with the returns of a text, too.
    const std::vector<std::string> secrets{"a-1\nb-2", "k-9z", "abc", "ab\n\n"};
    const Scrubber scrubber{secrets, 4};
    CHECK(scrubber.scrub("x a-1\r\nb-2 k-9z y") == std::format("x {0} {0} y", r()));
    CHECK(scrubber.scrub("abc ab\n\n") == "abc ab\n\n");
    CHECK(Scrubber{secrets}.scrub("x a-1\nb-2 k-9z y") == "x a-1\nb-2 k-9z y");
}

TEST_CASE("scrub: what a program said is asked as it was and shown without its keys",
          "[config][scrub]") {
    const Scrubber known{std::vector<std::string>{"rate limit", "one-1111-of-it\ntwo-2222-of-it"}};
    lol::config::Said said(
        "one-1111-of-it\ntwo-2222-of-it\nHTTP 403: Rate limit, rate limit", 64, &known);
    CHECK(said.contains("rate limit"));
    CHECK_FALSE(said.contains("http 403"));
    CHECK(said.lower().contains("http 403: rate limit"));
    CHECK(said.shown() == std::format("{}\nHTTP 403: Rate limit, {}", r(), r()));
    said.add(" (waited)");
    CHECK(said.contains("limit (waited)"));
    CHECK(said.shown().ends_with(" (waited)"));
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
                                               "\\n",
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
        R"(→\n)" + shape + R"(\\t)" + shape + R"(\r\n)" + key,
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

TEST_CASE("scrub: of what may only be a private key the ends of its lines go",
          "[config][scrub][cut]") {
    // Failure first: a header that is only named had the names of tests behind it for a key, and
    // all that stood between those went, the failures too.
    using lol::config::scrubbed_lines;
    const std::string named{lol::config::kHeaderNamed};
    const std::string header{lol::test::kPemBegin};
    const auto tests = scrubbed_lines(lol::test::log_of_pem_tests(), nullptr);
    for (const auto line : lol::test::kPemFailures) {
        CHECK(tests.contains(std::string(line) + "\n"));
    }
    CHECK(tests.contains("starts with \"" + named + "\"\n"));
    CHECK(tests.contains("=== RUN   " + r() + "\n"));
    CHECK(scrubbed_lines(lol::test::log_of_requests(900), nullptr) ==
          "no block that starts with " + named +
              lol::test::log_of_requests(900).substr(26 + header.size()));
    // A line that ends in a piece of a key does not show it, whatever stands in front, nor the last
    // one, which is shorter.
    const auto a = lol::test::pem_letters(64);
    const auto b = lol::test::pem_letters(100).substr(64, 20);
    const auto body =
        std::format("{}\nerror: {}\nk.pem:7: \"{}\",\n{}=\nab/9x==\n", header, a, b, a);
    CHECK(scrubbed_lines(body + "error: no END line\n", nullptr) ==
          std::format(
              "{0}\nerror: {1}\nk.pem:7: \"{1}\",\n{1}\n{1}\nerror: no END line\n", named, r()));
    const auto quoted =
        std::format("{{\"log\":\"{}\\n{}\\nerror: {}\\nerror: no\"}}", header, a, a);
    CHECK(scrubbed_lines(quoted, nullptr) ==
          std::format("{{\"log\":\"{0}\\n{1}\\nerror: {1}\\nerror: no\"}}", named, r()));
    // One line has no digit, but the width of the others and the same in front.
    CHECK(scrubbed_lines(header + "\nerror: MIIEpQIBAAKCAQEARtTrUXrd\nerror: " + a.substr(0, 24) +
                             "\nerror: SomeOtherNameOfThatKind\n",
                         nullptr) ==
          named + "\nerror: " + r() + "\nerror: " + r() + "\nerror: SomeOtherNameOfThatKind\n");
    // Nor what stands alone on a line, however little mixed. No key is longer than 16 KiB.
    CHECK(scrubbed_lines(header + "\nabcdefghijklmnopqrst\nerror: " + a + "\n", nullptr) ==
          named + "\n" + r() + "\nerror: " + r() + "\n");
    std::string runs;
    for (int i = 0; i < 900; ++i) {
        runs += "=== RUN   TestParsePKCS8PrivateKey\n";
    }
    const auto many = scrubbed_lines(header + "\n" + runs, nullptr);
    CHECK(many.starts_with(named + "\n=== RUN   " + r() + "\n"));
    CHECK(many.ends_with("\n=== RUN   TestParsePKCS8PrivateKey\n"));
    // What is called is a name, and a piece in a name is none.
    CHECK(scrubbed_lines(header + "\nat parsePKCS8PrivateKey1()\nin test_parsePKCS8PrivateKey1\n" +
                             a + "\n",
                         nullptr) ==
          named + "\nat parsePKCS8PrivateKey1()\nin test_parsePKCS8PrivateKey1\n" + r() + "\n");
    // Up to an END line it is a key by its structure or its letters, or a guess all the same.
    const std::string end = "-----END PRIVATE"
                            " KEY-----";
    CHECK(scrubbed_lines(lol::test::log_of_pem_tests() + "want " + end + "\n", nullptr) ==
          tests + "want " + end + "\n");
    for (const auto& key : lol::test::der_keys(lol::test::der_seeds().back())) {
        const auto text =
            std::format("a\n{}\nerror: 1\n{}\n{}\nb\n", key.begin(), key.letters, key.end());
        CHECK(scrubbed_lines(text, nullptr) == "a\n" + r() + "\nb\n");
    }
}

TEST_CASE("scrub: a word between a private key's header and its END line is no key",
          "[config][scrub][cut]") {
    // Failure first: what stood alone there was taken for a key's last line, which is short, and
    // the failure went with the header.
    using lol::config::scrubbed_lines;
    const std::string header{lol::test::kPemBegin};
    const std::string named{lol::config::kHeaderNamed};
    const std::string end = "\n-----END PRIVATE"
                            " KEY-----\n";
    for (const std::string body : {"\nFAIL", "\n\n  FAIL\n", "\nok", "", "\n", "\nerror"}) {
        CAPTURE(body);
        CHECK(scrubbed_lines(header + body + end, nullptr) == named + body + end);
    }
    // With a line of a key in front it may be one.
    CHECK(scrubbed_lines(header + "\nabcdefghijklmnop\nFAIL" + end, nullptr) == r() + "\n");
}

TEST_CASE("scrub: a guess has a line's letters as far as a key is long, each read once",
          "[config][scrub][cut][slow]") {
    // Failure first: with each of them went a copy of all that stood in front, so 4 MB of them on
    // one line took more than 14 GB.
    constexpr std::size_t kSize = 4UZ * 1024 * 1024;
    const auto letters = lol::test::pem_letters(64);
    const std::string header = std::string(lol::test::kPemBegin) + "\n";

    struct Form {
        std::string_view before; // all of the line
        std::string_view open;
        std::string_view close;
    };

    for (const auto& form : {Form{"", "", " "},
                             Form{"web-1  | ", "", " "},
                             Form{"", "\"", "\","},
                             Form{"error: ", "", "= "}}) {
        CAPTURE(form.before, form.close);
        const auto field = std::format("{}{}{}", form.open, letters, form.close);
        std::string line(form.before);
        while (line.size() < kSize) {
            line += field;
        }
        for (const std::string& text : {header + line, header + line + "\n" + letters + "\n"}) {
            const auto before = lol::config::bytes_searched();
            const auto found = lol::config::secrets_in_lines(text, nullptr);
            CHECK(lol::config::bytes_searched() - before <=
                  text.size() + lol::config::kLongestSecret);
            const auto fields = (lol::config::kLongestSecret - form.before.size()) / field.size();
            CHECK(found.spans.size() >= fields);
            CHECK(found.spans.size() <= fields + 1);
        }
    }
}

TEST_CASE("scrub: a mark takes no header along of what stands behind it",
          "[config][scrub][cut][slow]") {
    // Failure first: a configured key that ends in the header of a private key, or in the name of a
    // signed parameter, went with the guess it shares letters with, and nothing told any more what
    // came behind it.
    const std::string header{lol::test::kPemBegin};
    const auto letters = lol::test::pem_letters(320);
    const auto line = [&letters](std::size_t n) { return letters.substr(n * 64, 64); };
    const std::string sign = "https://a.example/x?X-Amz-Signature=";
    std::string digest; // 64 hex digits, as it signs with
    for (std::size_t i = 0; i < 64; ++i) {
        digest += "0123456789abcdef"[(i * 7 + i / 16) % 16];
    }
    std::string many; // of a key that holds a header, one behind the other
    for (int i = 0; i < 450; ++i) {
        many += "password-of-prod\n" + header + "\n";
    }

    struct Case {
        std::string_view name;
        std::string text;
        std::vector<std::string> keys;
        std::string hidden;
        std::size_t step;
    };

    const std::vector<Case> cases{
        {"the header of another key",
         header + "\n" + line(0) + "\n" + header + "\n" + line(1) + "\n" + line(2) + "\nend\n",
         {line(0).substr(44) + "\n" + header},
         line(2).substr(0, 20),
         1},
        {"the name of a parameter",
         header + "\n" + line(0) + "\n" + sign + digest + "\nend\n",
         {line(0).substr(44) + "\n" + sign.substr(0, sign.size() - 8)},
         digest.substr(20, 20),
         1},
        {"keys over more than a secret is long",
         many + line(1) + "\n" + line(2) + "\nend\n",
         {"password-of-prod\n" + header + "\npassword", "password-of-prod\n" + header},
         line(2).substr(0, 20),
         7},
    };
    for (const auto& [name, text, keys, hidden, step] : cases) {
        const Scrubber known{keys};
        REQUIRE_FALSE(lol::config::scrubbed_lines(text, &known).contains(hidden));
        std::size_t shown = 0;
        for (std::size_t at = 1; at < text.size(); at += step) {
            const auto back = lol::config::last_lines(text, text.size() - at, &known);
            // A cut within the letters is one that nobody asked to hide them from.
            shown += lol::config::scrubbed(back.text, &known).contains(hidden) ? 1U : 0U;
            CHECK(back.text.ends_with("end\n") == (back.cut + 4 <= text.size()));
        }
        INFO(name);
        CHECK(shown == 0);
    }
}

TEST_CASE("scrub: a key that has letters of a guess goes with it, all of it",
          "[config][scrub][cut]") {
    // Failure first: a mark stood for the guess alone, and what that left of a configured key was
    // one to nobody any more. And the lines behind a cut kept their letters where the header was in
    // the key that the cut went through.
    const std::string header{lol::test::kPemBegin};
    std::vector<std::string> lines;
    for (const std::size_t at : {0UZ, 64UZ, 192UZ, 256UZ}) {
        lines.push_back(lol::test::pem_letters(320).substr(at, 64));
    }
    const auto text = std::format("first\n{}\nerror: db-pass-{}-of-prod was refused\n"
                                  "error: {} {} (line 3)\nerror: {} (line 4)\nlast\n",
                                  header,
                                  lines[0],
                                  lines[1],
                                  lines[2],
                                  lines[3]);

    struct Case {
        std::string_view name;
        std::vector<std::string> keys;
    };

    const std::vector<Case> cases{
        {"at its start", {"db-pass-" + lines[0].substr(0, 20)}},
        {"within it", {lines[0].substr(20, 20)}},
        {"at its end", {lines[0].substr(44) + "-of-prod"}},
        {"around it", {"pass-" + lines[0] + "-of"}},
        {"two, one at each end",
         {"db-pass-" + lines[0].substr(0, 9), lines[0].substr(50) + "-of-prod"}},
        {"two that share letters", {"db-pass-" + lines[0].substr(0, 9), "error: db-pass"}},
        {"over two guesses", {lines[1].substr(50) + " " + lines[2].substr(0, 14)}},
        {"over the end of a line",
         {lines[0].substr(50) + "-of-prod was refused\nerror: " + lines[1]}},
        {"up to a guess's line", {"-of-prod was refused\nerror: "}},
        {"with the header", {"first\n" + header + "\nerror: db-pass-" + lines[0]}},
    };
    for (const auto& [name, keys] : cases) {
        const Scrubber known{keys};
        // Nobody may see a line of the guess, nor eight characters of a key in a row.
        auto parts = lines;
        for (const auto& key : keys) {
            for (std::size_t i = 0; i + 8 <= key.size(); ++i) {
                parts.push_back(key.substr(i, 8));
            }
        }
        std::erase_if(parts, [&](const std::string& part) {
            return lol::config::scrubbed_lines(text, &known).contains(part);
        });
        REQUIRE(parts.size() > lines.size());
        const auto shows = [&](const std::string& shown) {
            return std::ranges::any_of(
                parts, [&](const std::string& part) { return shown.contains(part); });
        };
        for (std::size_t at = 1; at < text.size(); ++at) {
            CAPTURE(name, at);
            // As they are scrubbed once more when they are stored or sent.
            const auto front =
                lol::config::scrubbed(lol::config::first_lines(text, at, &known).text, &known);
            const auto back = lol::config::scrubbed(
                lol::config::last_lines(text, text.size() - at, &known).text, &known);
            CHECK_FALSE(shows(front));
            CHECK_FALSE(shows(back));
        }
        CHECK(lol::config::scrubbed_lines(text, &known).ends_with(" (line 4)\nlast\n"));
    }
    // Also one that is long and starts in the last guess there can be.
    auto far = header + "\n";
    while (far.size() < lol::config::kLongestSecret - 100) {
        far += "error: " + lines[1] + " (line 3)\n";
    }
    std::string more;
    while (more.size() < 2000) {
        more += "-of-prod";
    }
    const Scrubber long_one{std::vector<std::string>{lines[0].substr(44) + more}};
    far += "error: " + lines[0] + more + " was refused\n";
    CHECK(lol::config::last_lines(far, far.size() - header.size() - 1, &long_one)
              .text.ends_with(" (line 3)\nerror: " + r() + " was refused\n"));
    // One mark for both, and what stands around them stays.
    const Scrubber known{std::vector<std::string>{"db-pass-" + lines[0].substr(0, 20)}};
    CHECK(lol::config::scrubbed_lines(text, &known) ==
          std::format("first\n{0}\nerror: {1}-of-prod was refused\nerror: {1} {1} (line 3)\n"
                      "error: {1} (line 4)\nlast\n",
                      lol::config::kHeaderNamed,
                      r()));
}

TEST_CASE("scrub: a private key is known whatever else each of its lines has",
          "[config][scrub][cut]") {
    // Failure first: its structure was looked for in the ends of the lines alone. So up to an END
    // line, too, it was a guess, of which nothing went, and narrow it was not known at all.
    using lol::config::scrubbed;
    using lol::config::scrubbed_lines;

    struct Form {
        std::string_view before;
        std::string_view after;
    };

    const std::vector<Form> forms{
        {"{\"level\":\"error\",\"msg\":\"", "\",\"ts\":1700000}\n"},
        {"time=2026-12-31T02:10:00Z level=error msg=\"", "\" caller=main.go:7\n"},
        {"", "<br>\n"},
        {"", "<br/>"},
        {"", "&#10;"},
        {"<p>", "</p>\n"},
        {"error: ", " (line 3)\n"},
        {"| 1 | ", " | ok |\n"},
        {"", "  # of the web\n"},
    };
    const auto look = [](const std::string& text, const std::string& start, std::string_view end) {
        const auto clean = scrubbed_lines(text, nullptr);
        CHECK(clean == scrubbed(text, nullptr));
        CHECK(clean == start + r() + std::string(end));
    };
    for (const auto& form : forms) {
        for (const std::size_t width : {4UZ, 11UZ, 24UZ, 64UZ}) {
            CAPTURE(form.before, form.after, width);
            const auto laid = [&](const std::string& begin,
                                  std::string_view letters,
                                  const std::string& end) {
                auto text = std::format("{}{}{}", form.before, begin, form.after);
                for (std::size_t at = 0; at < letters.size(); at += width) {
                    text +=
                        std::format("{}{}{}", form.before, letters.substr(at, width), form.after);
                }
                return text + std::string(form.before) + end + std::string(form.after);
            };
            for (const auto& key : lol::test::der_keys(lol::test::der_seeds().back())) {
                CAPTURE(key.kind);
                const auto text = laid(key.begin(), key.letters + "=", key.end());
                if (in_json(text).size() > lol::config::kLongestSecret) {
                    continue;
                }
                const auto start = "a\n" + std::string(form.before);
                const auto end = std::string(form.after) + "b\n";
                look("a\n" + text + "b\n", start, end);
                look(in_json("a\n" + text + "b\n"), in_json(start), in_json(end));
            }
            if (width == 64) { // encrypted under its DEK-Info: only its letters tell
                const auto legacy = laid("-----BEGIN RSA PRIVATE"
                                         " KEY-----",
                                         lol::test::pem_letters(1600),
                                         "-----END RSA PRIVATE"
                                         " KEY-----");
                look(legacy, std::string(form.before), form.after);
            }
        }
    }
    // Other words on each, more of them on some: the longest is the key's.
    const auto key = lol::test::der_keys(lol::test::der_seeds().back()).at(3);
    std::string mixed = "web " + key.begin() + "\n";
    for (std::size_t at = 0; at < key.letters.size(); at += 32) {
        mixed += std::format("{}{} # {}\n",
                             at % 3 == 0 ? "api two " : "web ",
                             key.letters.substr(at, 32),
                             at % 5 == 0 ? "of the api" : "web");
    }
    look(mixed + key.end() + "\nb\n", "web ", "\nb\n");
    // Narrow, the longest is another word: only the count from the start of a line tells its
    // letters where what is behind them differs, and from its end where what is in front does.
    std::string behind = key.begin() + "\n";
    std::string in_front = key.begin() + "\n";
    for (std::size_t at = 0; at < key.letters.size(); at += 4) {
        const auto piece = key.letters.substr(at, 4);
        const std::string_view words = at % 12 == 0   ? "deployed"
                                       : at % 20 == 0 ? "deployed again today"
                                                      : "deployed twice";
        behind += std::format("{} {}\n", piece, words);
        in_front += std::format("{} {} on web\n", words, piece);
    }
    look(behind + key.end() + "\nb\n", "", "\nb\n");
    look(in_front + key.end() + "\nb\n", "", "\nb\n");
    // Failure first: with other lines of a log between them they were a guess again.
    std::string between = key.begin() + "  # web\n";
    for (std::size_t at = 0; at < key.letters.size(); at += 20) {
        between += key.letters.substr(at, 20) + "  # web\n" + (at % 60 == 0 ? "GET /a 200\n" : "");
    }
    look(between + "GET /b 200\n" + key.end() + "\nb\n", "", "\nb\n");
    // Hashes are no key, nor what each of these lines has twice.
    const std::string hash = "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08";
    const std::string letters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    for (const auto& same : {hash, letters}) {
        const auto list = std::format(
            "{}\nx {} y\nx {} y\nx {} y\n{}\n", key.begin(), same, same, same, key.end());
        CHECK(scrubbed_lines(list, nullptr).contains(lol::config::kHeaderNamed));
    }
}

TEST_CASE("scrub: of a guess the names stay, and what only a key can be goes",
          "[config][scrub][cut]") {
    using lol::config::scrubbed_lines;
    const std::string named{lol::config::kHeaderNamed};
    const std::string header{lol::test::kPemBegin};
    const auto wide = lol::test::pem_letters(256);
    // Failure first: the two of googletest's summary were one line without a name.
    const std::string names =
        "\n[  FAILED  ] Pem.ParsePKCS8PrivateKey\n"
        "[  FAILED  ] Pem.ParsePKCS1PrivateKey\n"
        "2) App\\Tests\\PemTest::testLoadsPKCS1PrivateKey\n"
        "3) App\\Tests\\ParsesPKCS1PrivateKeys\n"
        "sha256 9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08 is not it\n"
        "[  FAILED  ] Pem.ParsePKCS8PrivateKey\n";
    CHECK(scrubbed_lines(header + names, nullptr) == named + names);
    CHECK(scrubbed_lines(in_json(header + names), nullptr) == named + in_json(names));
    CHECK(scrubbed_lines(header + "\nerror:\t" + wide.substr(0, 20) + "\n", nullptr) ==
          named + "\nerror:\t" + r() + "\n");
    CHECK(scrubbed_lines(in_json(header + "\nerror\t" + wide.substr(0, 20) + "\n"), nullptr) ==
          named + "\\nerror\\" + r() + "\\n");
    // Failure first: with text behind it a line of a key was shown, where no END line came.
    std::string open = header + "\n";
    std::string shown = named + "\n";
    for (std::size_t at = 0; at < wide.size(); at += 64) {
        open += std::format("error: {} (line {})\nGET /a 200\n", wide.substr(at, 64), at);
        shown += std::format("error: {} (line {})\nGET /a 200\n", r(), at);
    }
    CHECK(scrubbed_lines(open, nullptr) == shown);
    // Failure first: a shell that lost the breaks, and a key that is cut short: only the end of the
    // line went. No text that only names a header has base64 right behind it.
    std::string flat = header;
    for (std::size_t at = 0; at < wide.size(); at += 64) {
        flat += " " + wide.substr(at, 64);
    }
    CHECK(scrubbed_lines("KEY " + flat + "\nerror: no\n", nullptr) ==
          "KEY " + r() + "\nerror: no\n");
    CHECK(scrubbed_lines(flat + " abC9\nerror: no\n", nullptr) == r() + "\nerror: no\n");
    CHECK(scrubbed_lines(flat + ", error: no\n", nullptr) == r() + ", error: no\n");
    CHECK(scrubbed_lines(header + " is not there\nerror: no\n", nullptr) ==
          named + " is not there\nerror: no\n");
}

TEST_CASE("scrub: no line of a short private key is shown without its END line",
          "[config][scrub][cut]") {
    // Failure first: `head -2 key.pem` showed half of all Ed25519 keys whole. The first line of a
    // short one is what its format says, so it is not as mixed as random letters are, and such a
    // long run was not asked whether it is all of its line.
    constexpr int kSeeds = 300;
    std::minstd_rand next(7); // NOLINT(bugprone-random-generator-seed): the same ones each time

    struct Form {
        std::string_view name;
        std::string_view before;
        std::string_view after;
    };

    const std::vector<Form> forms{
        {"bare", "", ""},
        {"numbered", "7: ", ""},
        {"prefix", "error: ", ""},
        {"JSON", R"({"level":"error","msg":")", R"(","ts":170})"},
        {"text behind", "error: ", " (line 3)"},
    };
    std::map<std::string, int> shown; // of the keys, by kind and form
    for (int n = 0; n < kSeeds; ++n) {
        std::string seed(64, '\0');
        std::ranges::generate(seed, [&] { return static_cast<char>((next() >> 4U) & 0xFFU); });
        if (n == 0) { // a first line without a digit, but for the few letters behind its `////`
            seed = std::string(29, '\0') + std::string(35, '\xFF');
        }
        for (const auto& key : lol::test::short_der_keys(seed)) {
            for (const auto& form : forms) {
                std::string text = "a\n";
                std::vector<std::string> lines;
                const auto add = [&](std::string_view line) {
                    text += std::format("{}{}{}\n", form.before, line, form.after);
                };
                add(key.begin());
                for (std::size_t at = 0; at < key.letters.size(); at += 64) {
                    const auto line = key.letters.substr(at, 64);
                    add(line);
                    if (line.size() >= 16) { // `AwEH` is the end of the curve's name
                        lines.push_back(line);
                    }
                }
                text += "error: no\n";
                const auto clean = lol::config::scrubbed_lines(text, nullptr);
                const auto copy = lol::config::scrubbed(text, nullptr); // the judge's
                CHECK(clean.ends_with("\nerror: no\n"));
                CHECK(copy.ends_with("\nerror: no\n"));
                shown[std::format("{}, {}", key.kind, form.name)] +=
                    std::ranges::any_of(lines, [&](const std::string& line) {
                        return clean.contains(line) || copy.contains(line);
                    });
            }
        }
    }
    for (const auto& [which, count] : shown) {
        INFO(which);
        CHECK(count == 0);
    }
    // What stands behind such a key is not its last line, be it as long as that is: a word where
    // that has fewer than 16 letters, a name that is too far away.
    const auto keys = lol::test::short_der_keys(lol::test::der_seeds().back());
    const auto shows =
        [](const lol::test::DerKey& key, std::string_view first, std::string_view rest) {
            const auto text = std::format("{}\nerror: {}{}", key.begin(), first, rest);
            const auto want = std::format("{}\nerror: {}{}", lol::config::kHeaderNamed, r(), rest);
            CHECK(lol::config::scrubbed_lines(text, nullptr) == want);
        };
    const auto& curve = keys.back();
    REQUIRE(curve.letters.size() == 68);
    shows(curve, curve.letters.substr(0, 64), "\nerror: step failed\n");
    const auto& longer = keys.at(4);
    REQUIRE(longer.letters.size() == 64 + std::string_view("ParsesTheKeyOfTheWebServer").size());
    shows(longer,
          longer.letters.substr(0, 64),
          "\n" + lol::test::plain_lines(600) + "error: ParsesTheKeyOfTheWebServer (line 3)\n");
    // The key's own last line is there: a name behind it that is as long is a name.
    const std::string_view told = "\nin ParsesTheKeyOfTheWebServer it failed\n";
    CHECK(lol::config::scrubbed(std::format("{}\n{}\n{}{}",
                                            longer.begin(),
                                            longer.letters.substr(0, 64),
                                            longer.letters.substr(64),
                                            told),
                                nullptr) == std::format("{}{}", r(), told));
    // With more letters right behind it a key is still one, and has no other line.
    shows(keys.front(),
          keys.front().letters + "AAAAAAAA",
          " (line 3)\nerror: 9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08 is "
          "not it\n");
    // Failure first: the line of a key that is encrypted under its DEK-Info has no structure, and
    // not always as many small letters as capitals.
    auto few = lol::test::pem_letters(64);
    for (std::size_t i = 0; i < few.size(); ++i) {
        few[i] = i % 8 == 0 ? few[i]
                            : static_cast<char>(std::toupper(static_cast<unsigned char>(few[i])));
    }
    shows(curve, few, "\nerror: no\n");
    CHECK(lol::config::scrubbed_lines(std::format("{}\n{}\nerror: no\n", curve.begin(), few),
                                      nullptr) ==
          std::format("{}\n{}\nerror: no\n", lol::config::kHeaderNamed, r()));
}

TEST_CASE("scrub: what two know of one text is marked at once", "[config][scrub]") {
    // Failure first: the mark of the one stood inside a key of the other, which nobody knew then.
    const Scrubber ours{std::vector<std::string>{"KEY-0123456789", "tail-of-ours"}};
    const std::string_view text = "a KEY-0123456789 b 0123 c tail-of-ours";
    auto found = ours.find_lines(text);
    std::vector<Scrubber::Span> theirs;
    for (auto at = text.find("0123"); at != std::string_view::npos;
         at = text.find("0123", at + 1)) {
        theirs.push_back({.begin = at, .end = at + 4, .from = at});
    }
    found.add(theirs);
    CHECK(Scrubber::without(text, found) == "a «redacted» b «redacted» c «redacted»");
    // From within one on: what is left of it is as much a part of it.
    CHECK(Scrubber::without(text, found, text.find("456")) ==
          "«redacted» b «redacted» c «redacted»");
    CHECK(Scrubber::without(text, found, text.find("ours")) == "«redacted»");
    CHECK(Scrubber::without(text, found, text.size()).empty());
    CHECK(Scrubber::without("plain", ours.find_lines("plain"), 2) == "ain");
}

TEST_CASE("scrub: a text that has its marks is cut through none of them", "[config][scrub][cut]") {
    const auto header = std::string(lol::config::kHeaderNamed);
    for (const std::string& mark : {r(), header}) {
        const auto text = "é " + mark + mark + " é";
        for (std::size_t max = 0; max <= text.size() + 1; ++max) {
            CAPTURE(mark, max);
            const std::string first(lol::config::first_marked(text, max));
            const std::string last(lol::config::last_marked(text, max));
            const std::vector<std::string> starts{
                "", "é", "é ", "é " + mark, "é " + mark + mark, "é " + mark + mark + " ", text};
            CHECK(std::ranges::contains(starts, first));
            CHECK(first.size() <= max);
            CHECK(std::ranges::any_of(starts, [&](const auto& s) { return s + last == text; }));
            CHECK(last.size() < max + mark.size());
        }
        CHECK(lol::config::first_marked(text, text.size()) == text);
        CHECK(lol::config::last_marked(text, 2) == "é");
    }
}

TEST_CASE("scrub: what a program said long ago is not why it failed", "[config][scrub]") {
    // Failure first: the phrase was looked for in all that was held, so a git with a broken index
    // that had warned of something else before was no repository.
    using lol::config::Said;
    const Said said(
        "not a git repository: x\n" + std::string(100, '.') + "\nfatal: broken\n", 100, nullptr);
    CHECK_FALSE(said.contains("not a git repository"));
    CHECK(said.contains("fatal: broken"));
    CHECK(said.shown().ends_with("\nfatal: broken\n"));
    // A buffer that was read into is no text of lol's: its words need their marks.
    STATIC_CHECK_FALSE(std::is_constructible_v<Said, char(&)[64]>); // NOLINT(*-avoid-c-arrays)
}

TEST_CASE("scrub: the first and the last lines of a text lose none to a guess",
          "[config][scrub][cut]") {
    // Failure first: a cut behind a header that is only named moved in front of it, or behind the
    // last name.
    const auto log = "a build\n" + lol::test::log_of_pem_tests() + "the end\n";
    const auto marked = [](std::string text) {
        for (const std::string name :
             {"RUN   TestParsePKCS1PrivateKey\n", "RUN   TestMarshalPKCS8PublicKey\n"}) {
            if (const auto at = text.find(name); at != std::string::npos) {
                text.replace(at + 6, name.size() - 7, r());
            }
        }
        return text;
    };
    const auto header = log.find(lol::test::kPemBegin);
    for (auto at = log.find('\n') + 1; at < log.size(); at = log.find('\n', at) + 1) {
        CAPTURE(at);
        CHECK(lol::config::first_lines(log, at, nullptr).text == log.substr(0, at));
        const auto rest = log.substr(at);
        CHECK(lol::config::last_lines(log, rest.size(), nullptr).text ==
              (at > header ? marked(rest) : rest));
    }
    // Within a line, that one is left out: the start of its end is known to nobody.
    const auto run = log.find("RUN   TestParsePKCS1");
    CHECK(lol::config::first_lines(log, run + 15, nullptr).text == log.substr(0, run - 4));
    CHECK(lol::config::first_lines(log, header + 3, nullptr).text == log.substr(0, header));
    CHECK(lol::config::first_lines(log, header + 28, nullptr).text == log.substr(0, header));
    // Failure first: the last lines in front of a cut were told from names by what came behind
    // them.
    const std::string piece = "FS8i+hzmwE1+JM5L";
    const auto two = std::string(lol::test::kPemBegin) +
                     "\nerror: AEcvDBVRgROGwX5h\nerror: no\nerror: " + piece +
                     "\nerror: 3XUMym1SsH0ARy8M\n";
    CHECK(lol::config::first_lines(two, two.size() - 24, nullptr).text ==
          two.substr(0, two.find(piece)) + r() + "\n");
    // A key with its END line is cut as before, and of one without it no end of a line is behind
    // the cut, wherever that is: also within a line, and never more than what was asked for.
    const auto body =
        std::string(lol::test::kPemBegin) + "\n" + lol::test::pem_body(300, 32, "error: ");
    const std::string end = "-----END PRIVATE"
                            " KEY-----\n";
    const auto whole = "a\n" + body + end + "b\n";
    const auto open = "a\n" + body + "b\n";
    const auto header_end = 2 + lol::test::kPemBegin.size();
    std::vector<std::string> hidden; // of what is known in the whole text
    for (std::size_t i = 0; i + 8 <= 300; ++i) {
        const auto part = lol::test::pem_letters(300).substr(i, 8);
        if (!lol::config::scrubbed(open, nullptr).contains(part) && open.contains(part)) {
            hidden.push_back(part);
        }
    }
    REQUIRE(hidden.size() > 150);
    for (std::size_t at = 3; at < open.size() - 1; ++at) {
        CAPTURE(at);
        const auto behind = lol::config::last_lines(open, open.size() - at, nullptr).text;
        CHECK(behind.size() <= open.size() - at);
        CHECK(behind.ends_with("b\n"));
        CHECK(std::ranges::none_of(hidden, [&](const std::string& part) {
            return at > header_end && behind.contains(part);
        }));
        CHECK(lol::config::last_lines(whole, whole.size() - at, nullptr).text == "b\n");
        CHECK(lol::config::first_lines(whole, at, nullptr).text == "a\n");
    }
}
