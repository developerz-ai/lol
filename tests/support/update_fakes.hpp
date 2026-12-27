#pragma once
// Test doubles for src/lol/update: a scripted HTTP fake, an in-memory kv, a throwaway Ed25519
// release key, a gzip writer and a fake release that serves a shell-script "binary".

#include "lol/update/crypto.hpp"
#include "lol/update/error.hpp"
#include "lol/update/gunzip.hpp"
#include "lol/update/release.hpp"
#include "lol/update/self_update.hpp"

#include "support/temp_dir.hpp"
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <sys/stat.h>

#include <boost/beast/zlib/deflate_stream.hpp>
#include <boost/json/serialize.hpp>
#include <boost/json/value.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace lol::update::test {

using lol::test::TempDir;

// Makes a directory read-only (0500) for its lifetime, writable again on any exit so TempDir can
// remove it even when an assertion throws.
class ReadOnlyDir {
public:
    explicit ReadOnlyDir(std::filesystem::path dir) : dir_(std::move(dir)) {
        std::filesystem::permissions(
            dir_, std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec);
    }

    ReadOnlyDir(const ReadOnlyDir&) = delete;
    ReadOnlyDir& operator=(const ReadOnlyDir&) = delete;
    ReadOnlyDir(ReadOnlyDir&&) = delete;
    ReadOnlyDir& operator=(ReadOnlyDir&&) = delete;

    ~ReadOnlyDir() {
        std::error_code ignored; // a destructor cannot report; TempDir's removal is the backstop
        std::filesystem::permissions(dir_, std::filesystem::perms::owner_all, ignored);
    }

private:
    std::filesystem::path dir_;
};

// The whole file; throws (failing the test) when it cannot be read.
inline std::string read_file(const std::filesystem::path& path) {
    std::string out(std::filesystem::file_size(path), '\0');
    std::ifstream in(path, std::ios::binary);
    if (!in.read(out.data(), static_cast<std::streamsize>(out.size()))) {
        throw std::runtime_error("cannot read " + path.string());
    }
    return out;
}

inline void
write_file(const std::filesystem::path& path, std::string_view contents, unsigned mode) {
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    }
    std::filesystem::permissions(path, static_cast<std::filesystem::perms>(mode));
}

// Every file name in `dir`, sorted: proves no temp file was left behind.
inline std::vector<std::string> listing(const std::filesystem::path& dir) {
    std::vector<std::string> names;
    for (const auto& e : std::filesystem::directory_iterator(dir)) {
        names.push_back(e.path().filename().string());
    }
    std::ranges::sort(names);
    return names;
}

// A "lol" binary for the smoke test: a script printing `lol <version>`.
inline std::string fake_binary(std::string_view version) {
    return std::format("#!/bin/sh\necho 'lol {}'\n", version);
}

// Wraps raw deflate (Beast's zlib port) in a gzip header and CRC-32/size trailer.
inline std::string gzip(std::string_view data, std::uint32_t crc) {
    namespace zlib = boost::beast::zlib;
    zlib::deflate_stream deflater;
    deflater.reset(6, 15, 8, zlib::Strategy::normal);
    std::string body(deflater.upper_bound(data.size()) + 64, '\0');
    zlib::z_params zs;
    zs.next_in = data.data();
    zs.avail_in = data.size();
    zs.next_out = body.data();
    zs.avail_out = body.size();
    boost::system::error_code ec;
    deflater.write(zs, zlib::Flush::finish, ec);
    if (ec && ec != zlib::error::end_of_stream) {
        throw std::runtime_error("deflate: " + ec.message());
    }
    body.resize(zs.total_out);
    std::string out{"\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\x03", 10};
    out += body;
    const auto size = static_cast<std::uint32_t>(data.size());
    for (const std::uint32_t v : {crc, size}) {
        for (unsigned shift = 0; shift < 32; shift += 8) {
            out += static_cast<char>((v >> shift) & 0xffU);
        }
    }
    return out;
}

// A throwaway Ed25519 key standing in for the release key.
class TestSigner {
public:
    TestSigner() {
        EVP_PKEY* raw = nullptr;
        const std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> ctx{
            EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr), &EVP_PKEY_CTX_free};
        if (!ctx || EVP_PKEY_keygen_init(ctx.get()) != 1 || EVP_PKEY_keygen(ctx.get(), &raw) != 1) {
            throw std::runtime_error("ed25519 keygen failed");
        }
        key_.reset(raw);
        std::size_t len = public_key_.size();
        if (EVP_PKEY_get_raw_public_key(key_.get(), public_key_.data(), &len) != 1 || len != 32) {
            throw std::runtime_error("ed25519 raw public key failed");
        }
    }

    [[nodiscard]] const std::array<unsigned char, 32>& public_key() const { return public_key_; }

    // The public key as PEM (what install.sh embeds).
    [[nodiscard]] std::string public_pem() const {
        const std::unique_ptr<BIO, decltype(&BIO_free)> bio{BIO_new(BIO_s_mem()), &BIO_free};
        if (!bio || PEM_write_bio_PUBKEY(bio.get(), key_.get()) != 1) {
            throw std::runtime_error("PEM_write_bio_PUBKEY failed");
        }
        char* data = nullptr;
        const long n = BIO_get_mem_data(bio.get(), &data);
        return {data, static_cast<std::size_t>(n)};
    }

    [[nodiscard]] std::string sign(std::string_view message) const {
        const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx{EVP_MD_CTX_new(),
                                                                          &EVP_MD_CTX_free};
        std::string sig(64, '\0');
        std::size_t len = sig.size();
        if (!ctx || EVP_DigestSignInit(ctx.get(), nullptr, nullptr, nullptr, key_.get()) != 1 ||
            EVP_DigestSign(ctx.get(),
                           reinterpret_cast<unsigned char*>(sig.data()),
                           &len,
                           reinterpret_cast<const unsigned char*>(message.data()),
                           message.size()) != 1) {
            throw std::runtime_error("ed25519 sign failed");
        }
        return sig;
    }

    // The public key as OpenSSH writes it: `ssh-ed25519 AAAA…`.
    [[nodiscard]] std::string public_ssh() const { return "ssh-ed25519 " + base64(ssh_key()); }

    // What `ssh-keygen -Y sign -n <space>` makes of `message` with this key (PROTOCOL.sshsig).
    [[nodiscard]] std::string ssh_sign(std::string_view message, std::string_view space) const {
        std::array<unsigned char, 64> hash{};
        if (EVP_Digest(
                message.data(), message.size(), hash.data(), nullptr, EVP_sha512(), nullptr) != 1) {
            throw std::runtime_error("sha512 failed");
        }
        const std::string context = ssh_string(space) + ssh_string("") + ssh_string("sha512");
        const auto signature =
            sign("SSHSIG" + context +
                 ssh_string({reinterpret_cast<const char*>(hash.data()), hash.size()}));
        return std::format("-----BEGIN SSH SIGNATURE-----\n{}\n-----END SSH SIGNATURE-----\n",
                           base64(std::string("SSHSIG\0\0\0\1", 10) + ssh_string(ssh_key()) +
                                  context +
                                  ssh_string(ssh_string("ssh-ed25519") + ssh_string(signature))));
    }

private:
    // A length in four bytes, then the bytes.
    static std::string ssh_string(std::string_view bytes) {
        std::string out;
        for (const int shift : {24, 16, 8, 0}) {
            out.push_back(
                static_cast<char>((bytes.size() >> static_cast<unsigned>(shift)) & 0xffU));
        }
        return out.append(bytes);
    }

    static std::string base64(std::string_view bytes) {
        std::string out(((bytes.size() + 2) / 3 * 4) + 1, '\0');
        const int n = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(out.data()),
                                      reinterpret_cast<const unsigned char*>(bytes.data()),
                                      static_cast<int>(bytes.size()));
        out.resize(static_cast<std::size_t>(n));
        return out;
    }

    [[nodiscard]] std::string ssh_key() const {
        return ssh_string("ssh-ed25519") +
               ssh_string({reinterpret_cast<const char*>(public_key_.data()), public_key_.size()});
    }

    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key_{nullptr, &EVP_PKEY_free};
    std::array<unsigned char, 32> public_key_{};
};

// Scripted HTTP: URL → body or error. Unknown URLs fail like a 404. Records every request.
class FakeHttp final : public Http {
public:
    void serve(std::string url, std::string body) { routes_[std::move(url)] = std::move(body); }

    void fail(std::string url, Error error) {
        errors_.insert_or_assign(std::move(url), std::move(error));
    }

    [[nodiscard]] std::expected<std::string, Error> get(const std::string& url,
                                                        std::size_t max_bytes) override {
        requests_.push_back(url);
        if (const auto it = errors_.find(url); it != errors_.end()) {
            return std::unexpected(it->second);
        }
        const auto it = routes_.find(url);
        if (it == routes_.end()) {
            return std::unexpected(
                Error{.code = Code::network, .message = "HTTP 404 " + url, .fix = {}});
        }
        if (it->second.size() > max_bytes) {
            return std::unexpected(
                Error{.code = Code::network, .message = "body over the limit", .fix = {}});
        }
        return it->second;
    }

    [[nodiscard]] const std::vector<std::string>& requests() const { return requests_; }

private:
    std::vector<std::string> requests_;
    std::map<std::string, std::string, std::less<>> routes_;
    std::map<std::string, Error, std::less<>> errors_;
};

class MemoryKv final : public Kv {
public:
    [[nodiscard]] std::expected<std::optional<std::string>, Error>
    get(std::string_view key) override {
        if (const auto it = values_.find(key); it != values_.end()) {
            return it->second;
        }
        return std::nullopt;
    }

    [[nodiscard]] std::expected<void, Error> set(std::string_view key,
                                                 std::string_view value) override {
        if (const auto now = std::exchange(meanwhile_, {})) {
            now();
        }
        if (key == refused_) {
            return std::unexpected(
                Error{.code = Code::io, .message = "database is locked", .fix = {}});
        }
        values_.insert_or_assign(std::string{key}, std::string{value});
        return {};
    }

    [[nodiscard]] std::expected<bool, Error> replace_if(std::string_view key,
                                                        const std::optional<std::string>& expected,
                                                        std::string_view value) override {
        if (const auto now = std::exchange(meanwhile_, {})) {
            now();
        }
        const auto it = values_.find(key);
        if ((it == values_.end() ? std::nullopt : std::optional{it->second}) != expected) {
            return false;
        }
        return set(key, value).transform([] { return true; });
    }

    // From now on `key` cannot be written.
    void refuse(std::string_view key) { refused_ = key; }

    // What another lol does right before the next write: after whatever was read for it.
    void meanwhile(std::function<void()> other) { meanwhile_ = std::move(other); }

    [[nodiscard]] const std::map<std::string, std::string, std::less<>>& values() const {
        return values_;
    }

private:
    std::string refused_;
    std::function<void()> meanwhile_;
    std::map<std::string, std::string, std::less<>> values_;
};

inline constexpr std::string_view kApi = "https://api.test/repos/o/lol";

// A published release on the fake API: a signed SHA256SUMS over a gzipped fake binary.
struct FakeRelease {
    std::string version; // "0.2.0"
    std::string binary;  // what the .gz decompresses to
    std::string target = std::string{kTarget};
    bool prerelease = false;
    std::string notes = "## What's changed\n\n* feat: faster\n";

    // Serves the release JSON at `<api>/releases/latest` and every asset at its URL.
    // `tamper` mutates the served assets after signing (to model attacks and corruption).
    template <class Tamper>
    void publish(FakeHttp& http, const TestSigner& signer, Tamper&& tamper) const {
        std::map<std::string, std::string> assets;
        const auto gz_name = binary_asset_name(target);
        assets[gz_name] = gzip(binary, crc32_of(binary));
        std::string sums;
        for (const auto& [name, body] : assets) {
            sums += std::format("{}  {}\n", sha256(body), name);
        }
        assets[std::string{kSumsAsset}] = sums;
        assets[std::string{kSignatureAsset}] = signer.sign(sums);
        std::forward<Tamper>(tamper)(assets);

        boost::json::array list;
        for (const auto& [name, body] : assets) {
            const auto url = std::format("https://cdn.test/v{}/{}", version, name);
            http.serve(url, body);
            list.push_back(boost::json::object{{"name", name}, {"browser_download_url", url}});
        }
        const boost::json::object release{{"tag_name", "v" + version},
                                          {"draft", false},
                                          {"prerelease", prerelease},
                                          {"body", notes},
                                          {"assets", list}};
        http.serve(std::format("{}/releases/latest", kApi), boost::json::serialize(release));
    }

    void publish(FakeHttp& http, const TestSigner& signer) const {
        publish(http, signer, [](auto&) {});
    }

    static std::uint32_t crc32_of(std::string_view data) { return crc32(data); }

    static std::string sha256(std::string_view data) { return sha256_hex(data).value(); }
};

} // namespace lol::update::test
