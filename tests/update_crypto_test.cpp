#include "lol/update/crypto.hpp"
#include "lol/update/pubkey.hpp"

#include "support/update_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace lol::update;

TEST_CASE("ed25519 rejects a wrong key, a tampered message and a bad signature", "[update]") {
    const test::TestSigner signer;
    const test::TestSigner other;
    const std::string message = "abc  lol-linux-x86_64.gz\n";
    const auto sig = signer.sign(message);

    CHECK(!ed25519_verify(other.public_key(), message, sig));
    CHECK(!ed25519_verify(signer.public_key(), message + " ", sig));
    auto flipped = sig;
    flipped[0] = static_cast<char>(flipped[0] ^ 1);
    CHECK(!ed25519_verify(signer.public_key(), message, flipped));
    CHECK(!ed25519_verify(signer.public_key(), message, sig.substr(0, 63)));
    CHECK(!ed25519_verify(signer.public_key(), message, ""));
    CHECK(!ed25519_verify(kReleaseKeys.front(), message, sig));
}

TEST_CASE("ed25519 accepts a valid signature", "[update]") {
    const test::TestSigner signer;
    const std::string message = "abc  lol-linux-x86_64.gz\n";
    CHECK(ed25519_verify(signer.public_key(), message, signer.sign(message)));
}

TEST_CASE("sha256 matches the FIPS 180-2 vectors", "[update]") {
    CHECK(sha256_hex("").value() ==
          "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(sha256_hex("abc").value() ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}
