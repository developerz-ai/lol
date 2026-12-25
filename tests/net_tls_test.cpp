// The TLS servers there are, against the OpenSSL lol ships: ci/triplets leaves features out of it.
#include "lol/net/https_client.hpp"

#include "support/net_fakes.hpp"
#include "support/temp_dir.hpp"
#include <openssl/evp.h>
#include <openssl/ssl.h>

#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cstddef>
#include <memory>
#include <string>
#include <utility>

namespace {

namespace detail = lol::test::net::detail;
using lol::net::ClientOptions;
using lol::net::Code;
using lol::net::HttpsClient;
using lol::test::TempDir;
using lol::test::net::FakeServer;
using lol::test::net::http_response;
using lol::test::net::Received;
using lol::test::net::run;
using lol::test::net::Script;
using lol::test::net::Send;
using lol::test::net::TestCa;

enum class Key { p256, p384, rsa };

detail::Pkey make_key(Key kind) {
    detail::Pkey key(
        kind == Key::rsa
            ? EVP_PKEY_Q_keygen(nullptr, nullptr, "RSA", std::size_t{2048})
            : EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", kind == Key::p256 ? "P-256" : "P-384"));
    detail::check(key != nullptr, "keygen");
    return key;
}

// A CA and a server certificate for 127.0.0.1, both with keys of `kind`.
TestCa certificates(Key kind) {
    const auto ca_key = make_key(kind);
    const auto ca =
        detail::make_cert(ca_key.get(), "lol test CA", nullptr, ca_key.get(), 1, nullptr);
    const auto key = make_key(kind);
    const auto leaf =
        detail::make_cert(key.get(), "localhost", ca.get(), ca_key.get(), 2, "IP:127.0.0.1");
    return {.ca_pem = detail::to_pem(ca.get()),
            .leaf_pem = detail::to_pem(leaf.get()),
            .leaf_key_pem = detail::to_pem(key.get())};
}

Script answer(const Received& /*request*/) {
    return {Send{http_response(200, "secure")}};
}

} // namespace

TEST_CASE("client: a server of one TLS version, with any key a CA signs today",
          "[net][client][tls]") {
    const auto version = GENERATE(TLS1_2_VERSION, TLS1_3_VERSION);
    const auto kind = GENERATE(Key::p256, Key::p384, Key::rsa);
    CAPTURE(version, std::to_underlying(kind));
    const auto ca = certificates(kind);
    const FakeServer server(answer, &ca, version);
    const TempDir dir;
    boost::asio::io_context ioc;

    SECTION("is refused when no CA vouches for it") {
        const auto other = certificates(kind);
        HttpsClient client(ClientOptions{.ca_file = other.write_ca(dir.path())});
        const auto res = run(ioc, client.request({.url = server.url()}));
        REQUIRE_FALSE(res.has_value());
        CHECK(res.error().code == Code::tls);
    }
    SECTION("answers when one does") {
        HttpsClient client(ClientOptions{.ca_file = ca.write_ca(dir.path())});
        const auto res = run(ioc, client.request({.url = server.url()}));
        REQUIRE(res.has_value());
        CHECK(res->body == "secure");
    }
}

TEST_CASE("the OpenSSL lol ships has every algorithm a server or `lol update` asks of it",
          "[net][client][tls]") {
    // A server may allow one of them alone: ChaCha20 where the CPU has no AES instructions.
    for (const char* name : {"AES-128-GCM", "AES-256-GCM", "ChaCha20-Poly1305"}) {
        CAPTURE(name);
        const std::unique_ptr<EVP_CIPHER, decltype(&EVP_CIPHER_free)> cipher(
            EVP_CIPHER_fetch(nullptr, name, nullptr), &EVP_CIPHER_free);
        CHECK(cipher != nullptr);
    }
    // SHA-1: the certificate directory's file names and git's blobs.
    for (const char* name : {"SHA1", "SHA2-256", "SHA2-384", "SHA2-512"}) {
        CAPTURE(name);
        const std::unique_ptr<EVP_MD, decltype(&EVP_MD_free)> digest(
            EVP_MD_fetch(nullptr, name, nullptr), &EVP_MD_free);
        CHECK(digest != nullptr);
    }
    const std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)> tls(SSL_CTX_new(TLS_client_method()),
                                                                &SSL_CTX_free);
    REQUIRE(tls != nullptr);
    for (const char* group : {"X25519MLKEM768", "X25519", "P-256", "P-384"}) {
        CAPTURE(group);
        CHECK(SSL_CTX_set1_groups_list(tls.get(), group) == 1);
    }
    for (const char* scheme : {"ecdsa_secp256r1_sha256",
                               "ecdsa_secp384r1_sha384",
                               "ed25519",
                               "rsa_pss_rsae_sha256",
                               "rsa_pkcs1_sha256"}) {
        CAPTURE(scheme);
        CHECK(SSL_CTX_set1_sigalgs_list(tls.get(), scheme) == 1);
    }
}
