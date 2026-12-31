#pragma once

// Private keys of each kind with the structure of a real one, around any seed: all zeros, one byte
// over and over, or a published test vector. Nobody has a lock for them.

#include <array>
#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace lol::test {

struct DerKey {
    std::string_view label;   // in front of `PRIVATE KEY`
    std::string_view kind;    // for a test's messages
    std::string letters = {}; // its body in base64, without the padding

    [[nodiscard]] std::string begin() const { return line("BEGIN"); }

    [[nodiscard]] std::string end() const { return line("END"); }

private:
    [[nodiscard]] std::string line(std::string_view word) const {
        return std::string("-----").append(word).append(" ").append(label).append(
            "PRIVATE KEY-----");
    }
};

inline std::string bytes_of(std::initializer_list<unsigned char> bytes) {
    return {bytes.begin(), bytes.end()};
}

// `size` bytes of the seed, over and over.
inline std::string filled(std::string_view seed, std::size_t size) {
    std::string out;
    while (out.size() < size) {
        out += seed;
    }
    return out.substr(0, size);
}

// A value of ASN.1's distinguished encoding: its tag, its length in one to three bytes, itself.
inline std::string der(unsigned char tag, std::string_view value) {
    const auto low = static_cast<unsigned char>(value.size() & 0xFFU);
    const auto high = static_cast<unsigned char>(value.size() >> 8U);
    auto out = value.size() < 0x80    ? bytes_of({tag, low})
               : value.size() < 0x100 ? bytes_of({tag, 0x81, low})
                                      : bytes_of({tag, 0x82, high, low});
    return out.append(value);
}

inline std::string base64_letters(std::string_view bytes) {
    constexpr std::string_view kLetters =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    unsigned held = 0;
    unsigned bits = 0;
    for (const char byte : bytes) {
        held = (held << 8U | static_cast<unsigned char>(byte)) & 0xFFFFU;
        for (bits += 8; bits >= 6; bits -= 6) {
            out += kLetters[held >> (bits - 6) & 0x3FU];
        }
    }
    if (bits > 0) {
        out += kLetters[held << (6 - bits) & 0x3FU];
    }
    return out;
}

inline std::vector<DerKey> der_keys(std::string_view seed) {
    constexpr unsigned char kNumber = 0x02;
    constexpr unsigned char kBytes = 0x04;
    constexpr unsigned char kSequence = 0x30;
    const auto secret = filled(seed, 32);
    const auto zero = der(kNumber, bytes_of({0}));
    const auto ed25519 = der(kSequence, bytes_of({0x06, 0x03, 0x2B, 0x65, 0x70}));
    const auto p256 = bytes_of({0x06, 0x08, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07});
    const auto one = der(kNumber, bytes_of({1})) + der(kBytes, secret);
    const auto curve = der(kSequence, one + der(0xA0, p256));
    const auto with_public =
        der(kSequence, one + der(0xA1, der(0x03, bytes_of({0, 4}) + filled(seed, 64))));
    const auto any_curve =
        der(kSequence, bytes_of({0x06, 0x07, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01}) + p256);
    auto rsa = zero + der(kNumber, bytes_of({0}) + filled(seed, 256)) +
               der(kNumber, bytes_of({1, 0, 1})) + der(kNumber, filled(seed, 256));
    for (int i = 0; i < 5; ++i) {
        rsa += der(kNumber, bytes_of({0}) + filled(seed, 128));
    }
    const auto sealed = der(kSequence, der(kSequence, der(kBytes, filled(seed, 16)))) +
                        der(kBytes, filled(seed, 64));
    const auto text = [](std::string_view value) { // of OpenSSH's format: a length of four bytes
        return bytes_of({0, 0, 0, static_cast<unsigned char>(value.size())}).append(value);
    };
    const auto open = text("ssh-ed25519") + text(secret);
    const auto openssh = std::string("openssh-key-v1").append(1, '\0') + text("none") +
                         text("none") + text("") + bytes_of({0, 0, 0, 1}) + text(open) +
                         text(filled(seed, 8) + open + text(secret + secret) + text("web"));
    return {
        {"",
         "PKCS#8, Ed25519",
         base64_letters(der(kSequence, zero + ed25519 + der(kBytes, der(kBytes, secret))))},
        {"",
         "PKCS#8, P-256",
         base64_letters(der(kSequence, zero + any_curve + der(kBytes, with_public)))},
        {"EC ", "SEC1", base64_letters(curve)},
        {"RSA ", "PKCS#1", base64_letters(der(kSequence, rsa))},
        {"ENCRYPTED ", "PKCS#8, encrypted", base64_letters(der(kSequence, sealed))},
        {"OPENSSH ", "OpenSSH", base64_letters(openssh)},
    };
}

// The keys of one to three lines, each kind as OpenSSL writes it: the first line is mostly what the
// format says, so it has few small letters, and the last may have any number of letters.
inline std::vector<DerKey> short_der_keys(std::string_view seed) {
    constexpr unsigned char kNumber = 0x02;
    constexpr unsigned char kBytes = 0x04;
    constexpr unsigned char kSequence = 0x30;
    const auto zero = der(kNumber, bytes_of({0}));
    const auto edwards = [&](unsigned char name, std::size_t size) {
        return base64_letters(der(kSequence,
                                  zero + der(kSequence, bytes_of({0x06, 0x03, 0x2B, 0x65, name})) +
                                      der(kBytes, der(kBytes, filled(seed, size)))));
    };
    const auto p256 = bytes_of({0x06, 0x08, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07});
    const auto curve =
        der(kSequence, bytes_of({0x06, 0x07, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01}) + p256);
    const auto secret = der(kNumber, bytes_of({1})) + der(kBytes, filled(seed, 32));
    const auto point = der(0xA1, der(0x03, bytes_of({0, 4}) + filled(seed, 64)));
    const auto pkcs8 = [&](const std::string& key) {
        return base64_letters(der(kSequence, zero + curve + der(kBytes, der(kSequence, key))));
    };
    return {
        {"", "Ed25519", edwards(0x70, 32)},
        {"", "X25519", edwards(0x6E, 32)},
        {"", "Ed448", edwards(0x71, 57)},
        {"", "P-256, PKCS#8", pkcs8(secret + point)},
        {"", "P-256, PKCS#8, no public part", pkcs8(secret)},
        {"EC ", "P-256, SEC1", base64_letters(der(kSequence, secret + der(0xA0, p256) + point))},
        {"EC ",
         "P-256, SEC1, no public part",
         base64_letters(der(kSequence, secret + der(0xA0, p256)))},
    };
}

// Seeds as no random one is, and the secret keys of RFC 8032's first test vectors (§ 7.1).
inline std::vector<std::string> der_seeds() {
    return {
        bytes_of({0}),
        bytes_of({0xFF}),
        bytes_of({'A'}),
        bytes_of({0x55}),
        bytes_of({0x12, 0x34}),
        bytes_of({0xFB, 0xEF, 0xBE}), // `++++`
        bytes_of({0xFB, 0xFF, 0xFE, 0xFF}),
        bytes_of({0x9D, 0x61, 0xB1, 0x9D, 0xEF, 0xFD, 0x5A, 0x60, 0xBA, 0x84, 0x4A,
                  0xF4, 0x92, 0xEC, 0x2C, 0xC4, 0x44, 0x49, 0xC5, 0x69, 0x7B, 0x32,
                  0x69, 0x19, 0x70, 0x3B, 0xAC, 0x03, 0x1C, 0xAE, 0x7F, 0x60}),
        bytes_of({0x4C, 0xCD, 0x08, 0x9B, 0x28, 0xFF, 0x96, 0xDA, 0x9D, 0xB6, 0xC3,
                  0x46, 0xEC, 0x11, 0x4E, 0x0F, 0x5B, 0x8A, 0x31, 0x9F, 0x35, 0xAB,
                  0xA6, 0x24, 0xDA, 0x8C, 0xF6, 0xED, 0x4F, 0xB8, 0xA6, 0xFB}),
    };
}

} // namespace lol::test
