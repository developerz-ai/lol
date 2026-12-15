// install.sh end to end, hermetic: a release laid out on disk, served to curl over file://.
#include "lol/update/pubkey.hpp"
#include "lol/update/release.hpp"

#include "support/update_fakes.hpp"
#include <fcntl.h>
#include <openssl/pem.h>
#include <spawn.h>
#include <sys/wait.h>

#include <catch2/catch_test_macros.hpp>

#include <cerrno>
#include <format>
#include <stdexcept>
#include <utility>
#include <vector>

using namespace lol::update;
using test::TempDir;

namespace {

constexpr std::string_view kPemBegin = "-----BEGIN PUBLIC KEY-----";
constexpr std::string_view kPemEnd = "-----END PUBLIC KEY-----";

// The [begin, end) span of the PEM public key block in install.sh's text.
std::pair<std::size_t, std::size_t> pem_span(std::string_view script) {
    const auto begin = script.find(kPemBegin);
    const auto end = script.find(kPemEnd, begin);
    REQUIRE(begin != std::string_view::npos);
    REQUIRE(end != std::string_view::npos);
    return {begin, end + kPemEnd.size()};
}

std::filesystem::path install_sh() {
    return std::filesystem::path{LOL_SOURCE_DIR} / "install.sh";
}

// Owns posix_spawn_file_actions_t.
class FileActions {
public:
    FileActions() {
        if (::posix_spawn_file_actions_init(&actions_) != 0) {
            throw std::runtime_error("posix_spawn_file_actions_init failed");
        }
    }

    FileActions(const FileActions&) = delete;
    FileActions& operator=(const FileActions&) = delete;
    FileActions(FileActions&&) = delete;
    FileActions& operator=(FileActions&&) = delete;

    ~FileActions() { ::posix_spawn_file_actions_destroy(&actions_); }

    posix_spawn_file_actions_t* get() { return &actions_; }

private:
    posix_spawn_file_actions_t actions_{};
};

// Runs `argv` with no shell in between and exactly `env`; stdin is /dev/null, stdout and stderr
// go to `log`. Returns the exit code (-1 when killed by a signal).
int spawn(std::vector<std::string> argv,
          std::vector<std::string> env,
          const std::filesystem::path& log) {
    FileActions actions;
    if (::posix_spawn_file_actions_addopen(actions.get(), 0, "/dev/null", O_RDONLY, 0) != 0 ||
        ::posix_spawn_file_actions_addopen(
            actions.get(), 1, log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644) != 0 ||
        ::posix_spawn_file_actions_adddup2(actions.get(), 1, 2) != 0) {
        throw std::runtime_error("posix_spawn file actions failed");
    }
    const auto pointers = [](std::vector<std::string>& strings) {
        std::vector<char*> out;
        out.reserve(strings.size() + 1);
        for (auto& s : strings) {
            out.push_back(s.data());
        }
        out.push_back(nullptr);
        return out;
    };
    auto args = pointers(argv);
    auto envp = pointers(env);
    pid_t pid = 0;
    if (const int rc =
            ::posix_spawn(&pid, args[0], actions.get(), nullptr, args.data(), envp.data());
        rc != 0) {
        throw std::runtime_error(std::format("posix_spawn {}: {}", argv[0], rc));
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            throw std::runtime_error("waitpid failed");
        }
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// install.sh with the release key swapped for a test key, plus a release at <root>/download/<tag>.
struct Fixture {
    TempDir tmp;
    test::TestSigner signer;
    std::filesystem::path script = tmp.path() / "install.sh";
    std::filesystem::path assets = tmp.path() / "releases" / "download" / "v0.2.0";
    std::filesystem::path home = tmp.path() / "home";
    std::filesystem::path bin = home / ".local" / "bin";
    std::filesystem::path log = tmp.path() / "install.log";

    Fixture() {
        auto key = signer.public_pem();
        while (key.ends_with('\n')) {
            key.pop_back();
        }
        auto text = test::read_file(install_sh());
        const auto [begin, end] = pem_span(text);
        text.replace(begin, end - begin, key);
        test::write_file(script, text, 0644);
        std::filesystem::create_directories(assets);
        std::filesystem::create_directories(home);
        publish(test::fake_binary("0.2.0"));
    }

    void publish(std::string_view binary) const {
        const auto name = binary_asset_name(kTarget);
        const auto gz = test::gzip(binary, crc32(binary));
        const auto sums = std::format("{}  {}\n", test::FakeRelease::sha256(gz), name);
        test::write_file(assets / name, gz, 0644);
        test::write_file(assets / "SHA256SUMS", sums, 0644);
        test::write_file(assets / "SHA256SUMS.sig", signer.sign(sums), 0644);
    }

    [[nodiscard]] int run() const {
        return spawn({"/bin/sh", script.string()},
                     {"PATH=/usr/bin:/bin",
                      "HOME=" + home.string(),
                      "SHELL=/bin/bash",
                      "LOL_VERSION=v0.2.0",
                      "LOL_RELEASES_URL=file://" + (tmp.path() / "releases").string()},
                     log);
    }

    [[nodiscard]] std::string output() const { return test::read_file(log); }
};

// install.sh runs with PATH=/usr/bin:/bin.
bool have(std::string_view tool) {
    return std::filesystem::exists(std::filesystem::path{"/usr/bin"} / tool) ||
           std::filesystem::exists(std::filesystem::path{"/bin"} / tool);
}

} // namespace

TEST_CASE("install.sh refuses a tampered release and installs nothing", "[update][slow]") {
    if (!have("curl") || !have("openssl")) {
        SKIP("needs curl and openssl");
    }
    const Fixture f;
    SECTION("sums edited after signing") {
        test::write_file(
            f.assets / "SHA256SUMS", test::read_file(f.assets / "SHA256SUMS") + "\n", 0644);
        CHECK(f.run() == 1);
        CHECK(f.output().find("not signed by the lol release key") != std::string::npos);
    }
    SECTION("binary swapped, sums intact") {
        const auto evil = test::fake_binary("6.6.6");
        test::write_file(
            f.assets / binary_asset_name(kTarget), test::gzip(evil, crc32(evil)), 0644);
        CHECK(f.run() == 1);
        CHECK(f.output().find("checksum mismatch") != std::string::npos);
    }
    SECTION("binary does not run") {
        f.publish("#!/bin/sh\nexit 1\n");
        CHECK(f.run() == 1);
        CHECK(f.output().find("does not run on this machine") != std::string::npos);
    }
    SECTION("an older signed release replayed for the pinned tag") {
        f.publish(test::fake_binary("0.1.0"));
        CHECK(f.run() == 1);
        CHECK(f.output().find("want 'lol 0.2.0'") != std::string::npos);
    }
    SECTION("binary hangs") {
        f.publish("#!/bin/sh\ntrap '' TERM\nwhile :; do sleep 1; done\n"); // ignores SIGTERM
        CHECK(f.run() == 1);
        CHECK(f.output().find("does not run on this machine") != std::string::npos);
    }
    SECTION("asset missing") {
        std::filesystem::remove(f.assets / binary_asset_name(kTarget));
        CHECK(f.run() == 1);
        CHECK(f.output().find("download failed") != std::string::npos);
    }
    INFO(f.output());
    CHECK(!std::filesystem::exists(f.bin / "lol"));
}

TEST_CASE("install.sh installs a signed release and puts it on PATH once", "[update][slow]") {
    if (!have("curl") || !have("openssl")) {
        SKIP("needs curl and openssl");
    }
    const Fixture f;
    REQUIRE(f.run() == 0);
    INFO(f.output());
    CHECK(f.output().find("signature ok") != std::string::npos);
    CHECK(test::read_file(f.bin / "lol") == test::fake_binary("0.2.0"));
    CHECK(test::listing(f.bin) == std::vector<std::string>{"lol"});
    const auto line = std::format("export PATH=\"{}:$PATH\"", f.bin.string());
    CHECK(test::read_file(f.home / ".bashrc") == "\n" + line + "\n");

    // Re-running upgrades in place and does not add the PATH line twice.
    f.publish(test::fake_binary("0.2.0") + "# v2\n");
    REQUIRE(f.run() == 0);
    CHECK(test::read_file(f.bin / "lol").ends_with("# v2\n"));
    CHECK(test::read_file(f.home / ".bashrc") == "\n" + line + "\n");
}

TEST_CASE("install.sh ships the same release key as the binary", "[update]") {
    const auto script = test::read_file(install_sh());
    const auto [begin, end] = pem_span(script);
    const auto pem = script.substr(begin, end - begin) + "\n";
    const std::unique_ptr<BIO, decltype(&BIO_free)> bio{
        BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size())), &BIO_free};
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key{
        PEM_read_bio_PUBKEY(bio.get(), nullptr, nullptr, nullptr), &EVP_PKEY_free};
    REQUIRE(key);
    std::array<unsigned char, 32> raw{};
    std::size_t len = raw.size();
    REQUIRE(EVP_PKEY_get_raw_public_key(key.get(), raw.data(), &len) == 1);
    CHECK(len == 32);
    CHECK(raw == kReleasePublicKey);
}
