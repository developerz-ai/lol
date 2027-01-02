// install.sh end to end, hermetic: a release laid out on disk, served to curl over file://.
#include "lol/update/pubkey.hpp"
#include "lol/update/release.hpp"

#include "support/children.hpp"
#include "support/update_fakes.hpp"
#include <fcntl.h>
#include <openssl/pem.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <span>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

using namespace lol::update;
using test::TempDir;

namespace {

constexpr std::string_view kPemBegin = "-----BEGIN PUBLIC KEY-----";
constexpr std::string_view kPemEnd = "-----END PUBLIC KEY-----";

constexpr auto k0755 = std::filesystem::perms::owner_all | std::filesystem::perms::group_read |
                       std::filesystem::perms::group_exec | std::filesystem::perms::others_read |
                       std::filesystem::perms::others_exec;

// The [begin, end) span of the PEM public key block in install.sh's text.
std::pair<std::size_t, std::size_t> pem_span(std::string_view script) {
    const auto begin = script.find(kPemBegin);
    const auto end = script.find(kPemEnd, begin);
    REQUIRE(begin != std::string_view::npos);
    REQUIRE(end != std::string_view::npos);
    return {begin, end + kPemEnd.size()};
}

// The [begin, end) span of the same key as install.sh gives it to ssh-keygen.
std::pair<std::size_t, std::size_t> ssh_key_span(std::string_view script) {
    constexpr std::string_view kName = "\nssh_pubkey='";
    const auto at = script.find(kName);
    REQUIRE(at != std::string_view::npos);
    const auto end = script.find('\'', at + kName.size());
    REQUIRE(end != std::string_view::npos);
    return {at + kName.size(), end};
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
        const auto [ssh_begin, ssh_end] = ssh_key_span(text);
        text.replace(ssh_begin, ssh_end - ssh_begin, signer.public_ssh());
        test::write_file(script, text, 0644);
        std::filesystem::create_directories(assets);
        std::filesystem::create_directories(home);
        // Only the owner can write, whatever the umask: install.sh judges these dirs.
        std::filesystem::permissions(home, std::filesystem::perms::owner_all);
        publish(test::fake_binary("0.2.0"));
    }

    void publish(std::string_view binary) const {
        const auto name = binary_asset_name(kTarget);
        const auto gz = test::gzip(binary, crc32(binary));
        const auto sums = std::format("{}  {}\n", test::FakeRelease::sha256(gz), name);
        test::write_file(assets / name, gz, 0644);
        test::write_file(assets / "SHA256SUMS", sums, 0644);
        sign_with(signer);
    }

    // Both signatures of SHA256SUMS as it is: OpenSSL's and ssh-keygen's.
    void sign_with(const test::TestSigner& by) const {
        const auto sums = test::read_file(assets / "SHA256SUMS");
        test::write_file(assets / "SHA256SUMS.sig", by.sign(sums), 0644);
        test::write_file(assets / "SHA256SUMS.sshsig", by.ssh_sign(sums, "lol-release"), 0644);
    }

    // The startup file install.sh writes for bash: a Mac's Terminal opens login shells.
    [[nodiscard]] std::filesystem::path startup_file() const {
        return home / (kTarget.starts_with("macos") ? ".profile" : ".bashrc");
    }

    [[nodiscard]] int run(const std::string& path = "/usr/bin:/bin",
                          const std::vector<std::string>& extra = {}) const {
        std::vector<std::string> env{"PATH=" + path,
                                     "HOME=" + home.string(),
                                     "SHELL=/bin/bash",
                                     "LOL_VERSION=v0.2.0",
                                     "LOL_RELEASES_URL=file://" +
                                         (tmp.path() / "releases").string()};
        env.insert(env.end(), extra.begin(), extra.end());
        // umask 002, as on many distros: the dirs install.sh makes must still be the user's alone.
        return spawn({"/bin/sh", "-c", "umask 002 && exec /bin/sh \"$0\"", script.string()},
                     std::move(env),
                     log);
    }

    // Somebody who can replace the assets but has no release key: a changed binary that says it
    // ran, with a SHA256SUMS to match, and beside it the signatures that were there before.
    void forge() const {
        const auto sig = test::read_file(assets / "SHA256SUMS.sig");
        const auto sshsig = test::read_file(assets / "SHA256SUMS.sshsig");
        publish(std::format("#!/bin/sh\ntouch '{}'\necho 'lol 0.2.0'\n", payload_ran().string()));
        test::write_file(assets / "SHA256SUMS.sig", sig, 0644);
        test::write_file(assets / "SHA256SUMS.sshsig", sshsig, 0644);
    }

    [[nodiscard]] std::filesystem::path payload_ran() const { return tmp.path() / "payload-ran"; }

    // A PATH with what install.sh uses except openssl and ssh-keygen; `openssl` is what its version
    // command prints ("" = there is none), `package_manager` a command that only has to exist.
    [[nodiscard]] std::string box(std::string_view openssl,
                                  std::string_view package_manager) const {
        const auto dir = tmp.path() / "box";
        std::filesystem::create_directories(dir);
        for (const std::string_view tool :
             {"awk",   "cat", "chmod", "cp",    "curl",   "cut",     "dirname", "grep",
              "gzip",  "id",  "ls",    "mkdir", "mktemp", "mv",      "rm",      "sh",
              "sleep", "tr",  "touch", "uname", "sysctl", "sw_vers", "shasum",  "sha256sum"}) {
            for (const std::filesystem::path at : {"/usr/bin", "/bin", "/usr/sbin", "/sbin"}) {
                if (std::filesystem::exists(at / tool)) {
                    std::filesystem::create_symlink(at / tool, dir / tool);
                    break;
                }
            }
        }
        if (!openssl.empty()) {
            test::write_file(dir / "openssl",
                             std::format("#!/bin/sh\n[ \"$1\" = version ] && echo '{}'\n", openssl),
                             0755);
        }
        if (!package_manager.empty()) {
            test::write_file(dir / package_manager, "#!/bin/sh\nexit 1\n", 0755);
        }
        return dir.string();
    }

    // `tool` of that PATH, replaced by a script.
    void fake(std::string_view tool, std::string_view body) const {
        const auto at = tmp.path() / "box" / tool;
        std::filesystem::remove(at);
        test::write_file(at, std::format("#!/bin/sh\n{}\n", body), 0755);
    }

    [[nodiscard]] std::string output() const { return test::read_file(log); }
};

std::filesystem::perms mode_of(const std::filesystem::path& p) {
    return std::filesystem::status(p).permissions() & std::filesystem::perms::mask;
}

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
    SECTION("binary and sums changed, the old signature kept") {
        f.forge();
        CHECK(f.run() == 1);
        CHECK(f.output().find("not signed by the lol release key") != std::string::npos);
    }
    SECTION("binary and sums changed, signed with another key") {
        f.forge();
        f.sign_with(test::TestSigner{});
        // The way out for boxes without OpenSSL 3 does not weaken one that has it.
        CHECK(f.run("/usr/bin:/bin", {"LOL_SKIP_SIGNATURE=1"}) == 1);
        CHECK(f.output().find("not signed by the lol release key") != std::string::npos);
    }
    SECTION("no signature") {
        std::filesystem::remove(f.assets / "SHA256SUMS.sig");
        std::filesystem::remove(f.assets / "SHA256SUMS.sshsig");
        CHECK(f.run() == 1);
        // The second where ssh-keygen would have checked it, as in a release before v1.4.
        CHECK((f.output().contains("SHA256SUMS.sig; the versions there are") ||
               f.output().contains("needs OpenSSL 3 to verify who signed the release")));
    }
    SECTION("binary swapped, sums intact") {
        const auto evil = test::fake_binary("6.6.6");
        test::write_file(
            f.assets / binary_asset_name(kTarget), test::gzip(evil, crc32(evil)), 0644);
        CHECK(f.run() == 1);
        CHECK(f.output().find("checksum mismatch") != std::string::npos);
        CHECK(f.output().contains("run this again"));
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
        CHECK(f.output().contains("the versions there are, and their builds: file://"));
        CHECK_FALSE(f.output().contains("check the network"));
    }
    INFO(f.output());
    CHECK(!std::filesystem::exists(f.bin / "lol"));
    CHECK(!std::filesystem::exists(f.payload_ran()));
    CHECK(!std::filesystem::exists(f.startup_file()));
}

TEST_CASE("install.sh without OpenSSL 3 installs nothing and says how to get it",
          "[update][slow]") {
    if (!have("curl")) {
        SKIP("needs curl");
    }

    struct Box {
        std::string_view openssl;
        std::string_view package_manager;
        std::string_view fix;
    };

    const auto box = GENERATE(Box{"", "apk", "as root: apk add openssl"},
                              Box{"OpenSSL 1.1.1f  31 Mar 2020",
                                  "apt-get",
                                  "as root: apt-get update && apt-get install -y openssl"},
                              Box{"LibreSSL 4.1.0", "dnf", "as root: dnf install -y openssl"},
                              Box{"", "", "install OpenSSL 3 or newer with your package manager"});
    const Fixture f;
    f.forge();
    CHECK(f.run(f.box(box.openssl, box.package_manager)) == 1);
    INFO(f.output());
    CHECK(f.output().contains(box.fix));
    CHECK(f.output().contains(box.openssl.empty() ? "no openssl command" : box.openssl));
    CHECK(f.output().contains("nothing was installed"));
    CHECK(f.output().contains("the distro has to be upgraded") ==
          box.openssl.starts_with("OpenSSL"));
    CHECK_FALSE(f.output().contains("downloading"));
    CHECK(!std::filesystem::exists(f.bin / "lol"));
    CHECK(!std::filesystem::exists(f.payload_ran()));
    CHECK(!std::filesystem::exists(f.startup_file()));
}

TEST_CASE("install.sh LOL_SKIP_SIGNATURE=1 installs on the SHA-256 alone, and says so",
          "[update][slow]") {
    if (!have("curl")) {
        SKIP("needs curl");
    }
    const Fixture f;
    const auto path = f.box("", "apk");
    SECTION("any value but 1 is not a yes") {
        CHECK(f.run(path, {"LOL_SKIP_SIGNATURE=0"}) == 1);
        CHECK(!std::filesystem::exists(f.bin / "lol"));
    }
    SECTION("a binary that does not match SHA256SUMS is still refused") {
        const auto evil = test::fake_binary("6.6.6");
        test::write_file(
            f.assets / binary_asset_name(kTarget), test::gzip(evil, crc32(evil)), 0644);
        CHECK(f.run(path, {"LOL_SKIP_SIGNATURE=1"}) == 1);
        CHECK(f.output().contains("checksum mismatch"));
        CHECK(!std::filesystem::exists(f.bin / "lol"));
    }
    SECTION("an intact release installs, with the warning; nobody reads the signature") {
        std::filesystem::remove(f.assets / "SHA256SUMS.sig");
        std::filesystem::remove(f.assets / "SHA256SUMS.sshsig");
        CHECK(f.run(path, {"LOL_SKIP_SIGNATURE=1"}) == 0);
        CHECK(f.output().contains("the release signature was NOT verified"));
        CHECK_FALSE(f.output().contains("signature ok"));
        CHECK(std::filesystem::exists(f.bin / "lol"));
    }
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
    CHECK(test::read_file(f.startup_file()) == "\n" + line + "\n");

    // Re-running upgrades in place and does not add the PATH line twice.
    f.publish(test::fake_binary("0.2.0") + "# v2\n");
    REQUIRE(f.run() == 0);
    CHECK(test::read_file(f.bin / "lol").ends_with("# v2\n"));
    CHECK(test::read_file(f.startup_file()) == "\n" + line + "\n");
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
    CHECK(raw == kReleaseKeys.front());

    // And once more for ssh-keygen: base64 of two length-prefixed strings, the last one the key.
    const auto [ssh_begin, ssh_end] = ssh_key_span(script);
    std::string words = script.substr(ssh_begin, ssh_end - ssh_begin);
    REQUIRE(words.starts_with("ssh-ed25519 "));
    words.erase(0, words.find(' ') + 1);
    std::array<unsigned char, 51> blob{};
    REQUIRE(words.size() == 68);
    REQUIRE(EVP_DecodeBlock(blob.data(),
                            reinterpret_cast<const unsigned char*>(words.data()),
                            static_cast<int>(words.size())) == 51);
    CHECK(std::ranges::equal(std::span(blob).last(32), kReleaseKeys.front()));
}

TEST_CASE("install.sh without OpenSSL 3 checks the signature with ssh-keygen", "[update][slow]") {
    if (!have("curl") || !have("ssh-keygen")) {
        SKIP("needs curl and ssh-keygen");
    }
    const Fixture f;
    const auto path = f.box("LibreSSL 3.3.6", "brew"); // a Mac's
    std::filesystem::create_symlink("/usr/bin/ssh-keygen",
                                    std::filesystem::path{path} / "ssh-keygen");
    std::string_view why = "not signed by the lol release key";
    SECTION("a changed binary under the old signature") {
        f.forge();
    }
    SECTION("another key's, LOL_SKIP_SIGNATURE=1 or not") {
        f.forge();
        f.sign_with(test::TestSigner{});
        CHECK(f.run(path, {"LOL_SKIP_SIGNATURE=1"}) == 1);
    }
    SECTION("the release key's, made for something else") {
        test::write_file(f.assets / "SHA256SUMS.sshsig",
                         f.signer.ssh_sign(test::read_file(f.assets / "SHA256SUMS"), "git"),
                         0644);
    }
    SECTION("none: a release from before there was one") {
        std::filesystem::remove(f.assets / "SHA256SUMS.sshsig");
        why = "brew install openssl";
    }
    // What a Mac's curl does: 56 for both, told apart by the status.
    const auto curl_ends = [&](std::string_view status) {
        const auto curl = std::filesystem::path{path} / "curl";
        const auto real = std::filesystem::read_symlink(curl).string();
        std::filesystem::remove(curl);
        test::write_file(curl,
                         std::format("#!/bin/sh\ncase \"$*\" in\n"
                                     "*SHA256SUMS.sshsig*) printf {}; exit 56 ;;\n"
                                     "esac\nexec {} \"$@\"\n",
                                     status,
                                     real),
                         0755);
    };
    SECTION("none, as a server says it") {
        curl_ends("404");
        why = "brew install openssl";
    }
    SECTION("it did not arrive: no reason to go without, nor to install OpenSSL") {
        curl_ends(GENERATE("000", "200", "503"));
        why = "download failed: ";
        CHECK(f.run(path, {"LOL_SKIP_SIGNATURE=1"}) == 1);
        CHECK(f.output().contains(why));
        CHECK_FALSE(f.output().contains("OpenSSL"));
    }
    // Last: a section behind one that returns is never seen, nor run.
    SECTION("the release key's: installed") {
        CHECK(f.run(path) == 0);
        INFO(f.output());
        CHECK(f.output().contains("signature ok"));
        CHECK(std::filesystem::exists(f.bin / "lol"));
        return;
    }
    CHECK(f.run(path) == 1);
    INFO(f.output());
    CHECK(f.output().contains(why));
    CHECK_FALSE(std::filesystem::exists(f.bin / "lol"));
    CHECK_FALSE(std::filesystem::exists(f.payload_ran()));
}

TEST_CASE("install.sh picks the build for the machine, and says when there is none",
          "[update][slow]") {
    if (!have("curl")) {
        SKIP("needs curl");
    }

    struct Machine {
        std::string_view os;
        std::string_view arch;
        std::string_view version; // sw_vers -productVersion
        std::string_view rosetta; // sysctl -n sysctl.proc_translated
        std::string_view says;
    };

    const auto m = GENERATE(
        Machine{"Darwin", "arm64", "15.0", "0", "lol-macos-aarch64.gz (v0.2.0)"},
        Machine{"Darwin", "x86_64", "26.7.3", "1", "lol-macos-aarch64.gz (v0.2.0)"},
        Machine{"Darwin", "arm64", "14.7.1", "0", "needs macOS 15 or newer (this is 14.7.1)"},
        Machine{"Darwin", "x86_64", "15.8", "", "no lol build for Darwin on x86_64"},
        Machine{"Linux", "aarch64", "", "", "lol-linux-aarch64.gz (v0.2.0)"},
        Machine{"Linux", "riscv64", "", "", "no lol build for Linux on riscv64"},
        Machine{"FreeBSD", "amd64", "", "", "no lol build for FreeBSD on amd64"});
    const Fixture f;
    const auto box = f.box("", "apk");
    f.fake("uname", std::format("[ \"$1\" = -s ] && echo {} || echo {}", m.os, m.arch));
    f.fake("sw_vers", std::format("echo {}", m.version));
    f.fake("sysctl", m.rosetta.empty() ? "exit 1" : std::format("echo {}", m.rosetta));
    std::filesystem::remove(f.assets / binary_asset_name(kTarget)); // it ends at the download
    CHECK(f.run(box, {"LOL_SKIP_SIGNATURE=1"}) == 1);
    INFO(f.output());
    CHECK(f.output().contains(m.says));
    CHECK_FALSE(f.output().contains("check the network"));
    CHECK_FALSE(std::filesystem::exists(f.bin / "lol"));
}

TEST_CASE("install.sh runs the binary only from a private dir of its own, never the install dir",
          "[update][slow]") {
    if (!have("curl") || !have("openssl")) {
        SKIP("needs curl and openssl");
    }
    const Fixture f;
    // The binary says where it ran from: a fresh 0700 dir under TMPDIR, so nobody else who can
    // write the install dir can change what the installer runs.
    const auto tmpdir = f.tmp.path() / "tmpdir";
    std::filesystem::create_directories(tmpdir);
    std::filesystem::permissions(tmpdir, std::filesystem::perms::owner_all);
    const auto where = f.tmp.path() / "ran-from";
    const auto mode = f.tmp.path() / "ran-from-mode";
    f.publish(std::format("#!/bin/sh\ndir=$(dirname \"$0\")\nprintf '%s' \"$dir\" > '{}'\n"
                          "ls -ld \"$dir\" | cut -c 1-10 > '{}'\necho 'lol 0.2.0'\n",
                          where.string(),
                          mode.string()));
    REQUIRE(f.run("/usr/bin:/bin", {"TMPDIR=" + tmpdir.string()}) == 0);
    INFO(f.output());
    CHECK(std::filesystem::path{test::read_file(where)}.parent_path() == tmpdir);
    CHECK(test::read_file(mode) == "drwx------\n");
    CHECK(test::listing(f.bin) == std::vector<std::string>{"lol"});
    CHECK(test::listing(tmpdir).empty());
}

TEST_CASE("install.sh leaves no partial file when the binary does not run", "[update][slow]") {
    if (!have("curl") || !have("openssl")) {
        SKIP("needs curl and openssl");
    }
    const Fixture f;
    f.publish("#!/bin/sh\nexit 3\n");
    CHECK(f.run() == 1);
    CHECK(f.output().contains("does not run on this machine"));
    CHECK((!std::filesystem::exists(f.bin) || test::listing(f.bin).empty()));
}

TEST_CASE("install.sh takes a version without its v", "[update][slow]") {
    if (!have("curl") || !have("openssl")) {
        SKIP("needs curl and openssl");
    }
    const Fixture f;
    REQUIRE(f.run("/usr/bin:/bin", {"LOL_VERSION=0.2.0"}) == 0);
    CHECK(test::read_file(f.bin / "lol") == test::fake_binary("0.2.0"));
}

TEST_CASE("install.sh puts the checked real dir on PATH, never the link it was given",
          "[update][slow]") {
    if (!have("curl")) {
        SKIP("needs curl");
    }
    const Fixture f;
    const auto real = f.home / "real-bin";
    std::filesystem::create_directories(real);
    std::filesystem::permissions(real, std::filesystem::perms::owner_all);
    const auto link = f.home / "bin-link";
    std::filesystem::create_directory_symlink(real, link);
    REQUIRE(f.run("/usr/bin:/bin", {"LOL_SKIP_SIGNATURE=1", "LOL_INSTALL_DIR=" + link.string()}) ==
            0);
    INFO(f.output());
    CHECK(std::filesystem::exists(real / "lol"));
    const auto rc = test::read_file(f.startup_file());
    CHECK(rc.contains(std::format("export PATH=\"{}:$PATH\"", real.string())));
    CHECK_FALSE(rc.contains(link.string()));
}

TEST_CASE("install.sh writes no PATH line for a dir whose name a shell would expand or split",
          "[update][slow]") {
    if (!have("curl")) {
        SKIP("needs curl");
    }
    const Fixture f;
    const auto odd = f.home / GENERATE(std::string{"bin-$USER"}, std::string{"bin:tools"});
    std::filesystem::create_directories(odd);
    std::filesystem::permissions(odd, std::filesystem::perms::owner_all);
    REQUIRE(f.run("/usr/bin:/bin", {"LOL_SKIP_SIGNATURE=1", "LOL_INSTALL_DIR=" + odd.string()}) ==
            0);
    INFO(f.output());
    CHECK(std::filesystem::exists(odd / "lol"));
    CHECK_FALSE(std::filesystem::exists(f.startup_file()));
    CHECK(f.output().contains("add " + odd.string() + " to your PATH yourself"));
}

TEST_CASE("install.sh works without awk, and a read-only rc file only costs a hint",
          "[update][slow]") {
    if (!have("curl")) {
        SKIP("needs curl");
    }
    const Fixture f;
    const auto path = f.box("", "apk");
    std::filesystem::remove(std::filesystem::path{path} / "awk");
    test::write_file(f.startup_file(), "# mine\n", 0444);
    if (::access((f.startup_file()).c_str(), W_OK) == 0) {
        SKIP("root writes through mode 0444");
    }
    REQUIRE(f.run(path, {"LOL_SKIP_SIGNATURE=1"}) == 0);
    INFO(f.output());
    CHECK(std::filesystem::exists(f.bin / "lol"));
    CHECK(f.output().contains("cannot write"));
    CHECK(f.output().contains(std::format("export PATH=\"{}:$PATH\"", f.bin.string())));
    CHECK(test::read_file(f.startup_file()) == "# mine\n");
}

TEST_CASE("install.sh runs nothing until the whole script has arrived", "[update]") {
    // `curl | sh` cut mid-way must not run half a script: everything is in main, called last.
    const auto script = test::read_file(install_sh());
    CHECK(script.contains("\nmain() {\n"));
    CHECK(script.ends_with("\nmain \"$@\"\n"));
}

TEST_CASE("install.sh refuses a TMPDIR or install dir another user can write, and installs nothing",
          "[update][slow]") {
    if (!have("curl") || !have("openssl")) {
        SKIP("needs curl and openssl");
    }
    const Fixture f;
    const auto open = f.tmp.path() / "open";
    std::filesystem::create_directories(open / "mine");
    std::filesystem::permissions(open, std::filesystem::perms::all);
    std::filesystem::permissions(open / "mine", std::filesystem::perms::owner_all);
    SECTION("an others-writable TMPDIR") {
        CHECK(f.run("/usr/bin:/bin", {"TMPDIR=" + open.string()}) == 1);
        CHECK(f.output().contains("TMPDIR=$HOME"));
    }
    SECTION("a private TMPDIR under an others-writable dir") {
        CHECK(f.run("/usr/bin:/bin", {"TMPDIR=" + (open / "mine").string()}) == 1);
        CHECK(f.output().contains("TMPDIR=$HOME"));
    }
    SECTION("a TMPDIR symlink to an others-writable dir") {
        std::filesystem::create_directory_symlink(open, f.tmp.path() / "link");
        CHECK(f.run("/usr/bin:/bin", {"TMPDIR=" + (f.tmp.path() / "link").string()}) == 1);
        CHECK(f.output().contains("TMPDIR=$HOME"));
    }
    SECTION("a group-writable TMPDIR, even the user's own group") {
        const auto shared = f.tmp.path() / "shared";
        std::filesystem::create_directory(shared);
        std::filesystem::permissions(
            shared, std::filesystem::perms::owner_all | std::filesystem::perms::group_all);
        CHECK(f.run("/usr/bin:/bin", {"TMPDIR=" + shared.string()}) == 1);
        CHECK(f.output().contains(std::format("chmod go-w {}", shared.string())));
    }
    SECTION("a group-writable install dir outside $HOME: a team may share it, so it stays so") {
        const auto shared = f.tmp.path() / "shared";
        std::filesystem::create_directory(shared);
        const auto team = std::filesystem::perms::owner_all | std::filesystem::perms::group_all;
        std::filesystem::permissions(shared, team);
        CHECK(f.run("/usr/bin:/bin", {"LOL_INSTALL_DIR=" + shared.string()}) == 1);
        CHECK(f.output().contains(std::format("chmod go-w {}", shared.string())));
        CHECK(mode_of(shared) == team);
        CHECK(test::listing(shared).empty());
    }
    SECTION("a home below an others-writable dir: the fix never names a dir refused as well") {
        const auto home = open / "mine";
        CHECK(f.run("/usr/bin:/bin", {"HOME=" + home.string()}) == 1);
        CHECK(f.output().contains(std::format("replace files in {};", open.string())));
        CHECK(f.output().contains("set LOL_INSTALL_DIR to a directory only you can write"));
        CHECK_FALSE(f.output().contains("$HOME"));
        CHECK(!std::filesystem::exists(home / ".local" / "bin" / "lol"));
    }
    SECTION("an others-writable install dir") {
        CHECK(f.run("/usr/bin:/bin", {"LOL_INSTALL_DIR=" + open.string()}) == 1);
        CHECK(f.output().contains("LOL_INSTALL_DIR=$HOME/.local/bin"));
        CHECK(test::listing(open) == std::vector<std::string>{"mine"});
    }
    INFO(f.output());
    CHECK_FALSE(f.output().contains("downloading"));
    CHECK(!std::filesystem::exists(f.bin / "lol"));
    CHECK(!std::filesystem::exists(f.startup_file()));
}

TEST_CASE("install.sh stages in a sticky shared dir like /tmp", "[update][slow]") {
    if (!have("curl") || !have("openssl")) {
        SKIP("needs curl and openssl");
    }
    const Fixture f;
    const auto sticky = f.tmp.path() / "sticky";
    std::filesystem::create_directory(sticky);
    std::filesystem::permissions(sticky,
                                 std::filesystem::perms::all | std::filesystem::perms::sticky_bit);
    REQUIRE(f.run("/usr/bin:/bin", {"TMPDIR=" + sticky.string()}) == 0);
    INFO(f.output());
    CHECK(test::read_file(f.bin / "lol") == test::fake_binary("0.2.0"));
    CHECK(test::listing(sticky).empty());
}

TEST_CASE("install.sh stages under the real TMPDIR, never through a link in a writable dir",
          "[update][slow]") {
    if (!have("curl") || !have("openssl")) {
        SKIP("needs curl and openssl");
    }
    const Fixture f;
    // open/link -> mine: mine is the user's alone, but anybody can swap the link in open.
    const auto mine = f.tmp.path() / "mine";
    const auto open = f.tmp.path() / "open";
    std::filesystem::create_directory(mine);
    std::filesystem::create_directory(open);
    std::filesystem::permissions(mine, std::filesystem::perms::owner_all);
    std::filesystem::permissions(open, std::filesystem::perms::all);
    std::filesystem::create_directory_symlink(mine, open / "link");
    const auto where = f.tmp.path() / "ran-from";
    f.publish(std::format("#!/bin/sh\nprintf '%s' \"$(dirname \"$0\")\" > '{}'\necho 'lol 0.2.0'\n",
                          where.string()));
    REQUIRE(f.run("/usr/bin:/bin", {"TMPDIR=" + (open / "link").string()}) == 0);
    INFO(f.output());
    CHECK(std::filesystem::path{test::read_file(where)}.parent_path() == mine);
    CHECK(test::read_file(f.bin / "lol").starts_with("#!/bin/sh"));
}

TEST_CASE("install.sh makes a missing install dir the user's alone, whatever the umask",
          "[update][slow]") {
    if (!have("curl") || !have("openssl")) {
        SKIP("needs curl and openssl");
    }
    const Fixture f; // runs install.sh under umask 002
    REQUIRE(f.run() == 0);
    INFO(f.output());
    CHECK(mode_of(f.bin) == k0755);
    CHECK(mode_of(f.bin.parent_path()) == k0755);
    CHECK(std::filesystem::exists(f.bin / "lol"));
}

TEST_CASE("install.sh leaves nothing running", "[update][slow]") {
    if (!have("curl")) {
        SKIP("needs curl");
    }
    const Fixture f;
    const auto fakes = f.tmp.path() / "sleeps";
    std::filesystem::create_directory(fakes);
    // The time limit of the binary's first run: who sleeps for it, by process id.
    test::write_file(fakes / "sleep",
                     std::format("#!/bin/sh\necho $$ >>'{}'\nexec /bin/sleep \"$@\"\n",
                                 (f.tmp.path() / "asleep").string()),
                     0755);
    // Long enough to run that the other one is asleep by then.
    f.publish("#!/bin/sh\n/bin/sleep 0.3\necho 'lol 0.2.0'\n");
    REQUIRE(f.run(fakes.string() + ":/usr/bin:/bin", {"LOL_SKIP_SIGNATURE=1"}) == 0);
    std::ifstream in(f.tmp.path() / "asleep");
    std::vector<pid_t> asleep;
    for (pid_t pid = 0; in >> pid;) {
        asleep.push_back(pid);
    }
    REQUIRE_FALSE(asleep.empty());
    const auto gone = [&asleep] { return std::ranges::all_of(asleep, lol::test::ended); };
    for (int tries = 0; tries < 100 && !gone(); ++tries) {
        std::this_thread::sleep_for(std::chrono::milliseconds{20});
    }
    CHECK(gone());
}

TEST_CASE("install.sh names the outermost open dir of the user's own, and changes none itself",
          "[update][slow]") {
    if (!have("curl")) {
        SKIP("needs curl");
    }
    using std::filesystem::perms;
    const Fixture f;
    // As umask 002 leaves them: 0775.
    constexpr auto k0775 = k0755 | perms::group_write;
    const auto open_dir = [&](const std::filesystem::path& dir) {
        std::filesystem::create_directories(dir);
        std::filesystem::permissions(dir, k0775);
    };
    // The command it printed, run as it stands by the user's shell.
    const auto do_the_fix = [&] {
        const auto said = f.output();
        const auto from = said.find("fix: chmod ");
        const auto to = said.find(" and run this again", from);
        REQUIRE(from != said.npos);
        REQUIRE(to != said.npos);
        return spawn({"/bin/sh", "-c", said.substr(from + 5, to - from - 5)},
                     {"PATH=/usr/bin:/bin"},
                     f.tmp.path() / "chmod.log");
    };
    const auto local = f.bin.parent_path();
    open_dir(local);
    open_dir(f.bin);
    // The user's group as `id` and `getent` tell it: its name, and who else is in it.
    const auto group = [&](std::string_view name, std::string_view members) {
        const auto fakes = f.tmp.path() / "group";
        std::filesystem::create_directories(fakes);
        test::write_file(fakes / "id",
                         std::format("#!/bin/sh\ncase $1 in\n-un) echo me ;;\n-gn) echo {} ;;\n"
                                     "*) exec /usr/bin/id \"$@\" ;;\nesac\n",
                                     name),
                         0755);
        test::write_file(
            fakes / "getent", std::format("#!/bin/sh\necho \"{}:x:$2:{}\"\n", name, members), 0755);
        return fakes.string() + ":/usr/bin:/bin";
    };
    const auto shared = group("staff", "");
    SECTION("but not for a group that is the user's alone, as Ubuntu makes one for each") {
        const auto alone = group("me", GENERATE("", "me"));
        REQUIRE(f.run(alone, {"LOL_SKIP_SIGNATURE=1"}) == 0);
        CHECK(test::read_file(f.bin / "lol") == test::fake_binary("0.2.0"));
        CHECK(mode_of(local) == k0775);
    }
    SECTION("a group of the user's name with somebody else in it is shared") {
        CHECK(f.run(group("me", "me,you"), {"LOL_SKIP_SIGNATURE=1"}) == 1);
        CHECK(f.output().contains(std::format("chmod go-w {}", local.string())));
    }
    SECTION("nor when an ACL lets somebody else in") {
        if (!have("setfacl") || spawn({"/usr/bin/setfacl", "-m", "u:65534:rwx", local.string()},
                                      {"PATH=/usr/bin:/bin"},
                                      f.tmp.path() / "acl.log") != 0) {
            SKIP("needs setfacl, and a file system that keeps ACLs");
        }
        CHECK(f.run(group("me", ""), {"LOL_SKIP_SIGNATURE=1"}) == 1);
        CHECK(f.output().contains("another user can replace files in"));
    }
    SECTION("others may write: no group makes that good") {
        std::filesystem::permissions(local, k0775 | perms::others_write);
        CHECK(f.run(group("me", ""), {"LOL_SKIP_SIGNATURE=1"}) == 1);
        CHECK(f.output().contains(std::format("chmod go-w {}", local.string())));
    }
    SECTION("a child only once its parent is closed: until then others can swap it") {
        for (const auto& dir : {local, f.bin}) {
            CHECK(f.run(shared, {"LOL_SKIP_SIGNATURE=1"}) == 1);
            INFO(f.output());
            CHECK(f.output().contains(
                std::format("fix: chmod go-w {} and run this again", dir.string())));
            CHECK_FALSE(f.output().contains("$HOME")); // refused as well
            CHECK_FALSE(f.output().contains("downloading"));
            CHECK(mode_of(dir) == k0775);
            CHECK(mode_of(f.bin) == k0775);
            CHECK(do_the_fix() == 0);
            CHECK(mode_of(dir) == k0755);
        }
        REQUIRE(f.run(shared, {"LOL_SKIP_SIGNATURE=1"}) == 0);
        CHECK(test::read_file(f.bin / "lol") == test::fake_binary("0.2.0"));
    }
    SECTION("names with a space, a quote or a $ too") {
        const auto tools = f.home / "my tools";
        const auto bin = tools / "it's a $(bin)";
        open_dir(tools);
        open_dir(bin);
        const std::vector<std::string> env{"LOL_SKIP_SIGNATURE=1",
                                           "LOL_INSTALL_DIR=" + bin.string()};
        for (int open_dirs = 2; open_dirs > 0; --open_dirs) {
            CHECK(f.run(shared, env) == 1);
            INFO(f.output());
            CHECK(do_the_fix() == 0);
        }
        REQUIRE(f.run(shared, env) == 0);
        CHECK(test::read_file(bin / "lol") == test::fake_binary("0.2.0"));
    }
}

TEST_CASE("install.sh names what is in the way, and what gets past it", "[update][slow]") {
    if (!have("curl")) {
        SKIP("needs curl");
    }
    const Fixture f;
    const auto path = f.box("", "apk");
    std::vector<std::string> env{"LOL_SKIP_SIGNATURE=1"};
    std::string_view says = "is the disk full? it needs 30 MB there; free that, or set TMPDIR to a "
                            "directory of yours: curl -fsSL "
                            "https://developerz-ai.github.io/lol/install.sh | TMPDIR=$HOME sh\n";
    SECTION("no room for the download") {
        f.fake("curl", "printf 000; exit 23");
    }
    SECTION("no room for what is in it") {
        f.fake("gzip", "echo 'gzip: stdout: No space left on device' >&2; exit 1");
    }
    SECTION("no room where it goes") {
        f.fake("cp", "exit 1");
        says = "/.local/bin: is the disk full? it needs 20 MB there\n";
    }
    SECTION("no such version") {
        env.emplace_back("LOL_VERSION=v9.9.9");
        says = "; the versions there are, and their builds: file://";
    }
    SECTION("a file where a directory should be") {
        test::write_file(f.home / ".local", "", 0644);
        says = "/.local/bin (Not a directory); fix: set LOL_INSTALL_DIR to a directory of yours: ";
    }
    CHECK(f.run(path, env) == 1);
    INFO(f.output());
    CHECK(f.output().contains(says));
    CHECK_FALSE(f.output().contains("check the network"));
    CHECK((!std::filesystem::exists(f.bin) || test::listing(f.bin).empty()));
}

TEST_CASE("install.sh takes its files along when its terminal is closed", "[update][slow]") {
    const Fixture f;
    const auto path = f.box("", "apk");
    const auto tmpdir = f.tmp.path() / "tmpdir";
    std::filesystem::create_directory(tmpdir);
    std::filesystem::permissions(tmpdir, std::filesystem::perms::owner_all);
    // curl's parent is the installer, or a $(...) of it: the outer one that runs this script.
    f.fake("curl",
           std::format("up=$(/bin/ps -o ppid= -p $PPID | tr -d ' ')\n"
                       "case $(/bin/ps -o args= -p \"$up\") in\n"
                       "*'{}'*) kill -HUP \"$up\" ;;\n"
                       "*) kill -HUP $PPID ;;\n"
                       "esac\nexit 1",
                       f.script.string()));
    CHECK(f.run(path, {"LOL_SKIP_SIGNATURE=1", "TMPDIR=" + tmpdir.string()}) != 0);
    INFO(f.output());
    CHECK(f.output().contains("downloading"));
    CHECK(test::listing(tmpdir).empty());
}

TEST_CASE("install.sh sends nobody with a read-only home to chown, nor back to that home",
          "[update][slow]") {
    if (!have("curl")) {
        SKIP("needs curl");
    }
    if (::geteuid() == 0) {
        SKIP("root writes through mode 0500");
    }
    const Fixture f;
    const auto path = f.box("", "apk");
    f.fake("touch", "echo \"touch: cannot touch '$1': Read-only file system\" >&2; exit 1");
    std::filesystem::create_directories(f.bin);
    std::filesystem::permissions(f.bin.parent_path(), std::filesystem::perms::owner_all);
    const test::ReadOnlyDir bin{f.bin};
    const test::ReadOnlyDir home{f.home};
    CHECK(f.run(path, {"LOL_SKIP_SIGNATURE=1"}) == 1);
    INFO(f.output());
    CHECK(f.output().contains("its file system is read-only; fix: set LOL_INSTALL_DIR"));
    CHECK(f.output().contains("| LOL_INSTALL_DIR=/a/directory/you/can/write sh"));
    CHECK_FALSE(f.output().contains("chown"));
    CHECK_FALSE(f.output().contains("$HOME"));
}

TEST_CASE("install.sh finds out before the download that it cannot write", "[update][slow]") {
    if (!have("curl")) {
        SKIP("needs curl");
    }
    if (::geteuid() == 0) {
        SKIP("root writes through mode 0500");
    }
    const Fixture f;
    std::filesystem::create_directories(f.bin);
    std::filesystem::permissions(f.bin.parent_path(), std::filesystem::perms::owner_all);
    const auto theirs = f.bin / ".lol";
    test::write_file(theirs, "", 0644);
    std::filesystem::last_write_time(
        theirs, std::filesystem::last_write_time(theirs) - std::chrono::hours{24});
    const auto old = std::filesystem::last_write_time(theirs);
    const test::ReadOnlyDir locked{f.bin};
    CHECK(f.run("/usr/bin:/bin", {"LOL_SKIP_SIGNATURE=1"}) == 1);
    INFO(f.output());
    CHECK(f.output().contains(std::format("cannot write {}; fix: sudo chown", f.bin.string())));
    CHECK_FALSE(f.output().contains("downloading"));
    // Asking why it cannot write touches no file that is there.
    const bool untouched = std::filesystem::last_write_time(theirs) == old; // macOS cannot print it
    CHECK(untouched);
}

TEST_CASE("install.sh ends on the line that makes lol run in this shell", "[update][slow]") {
    if (!have("curl")) {
        SKIP("needs curl");
    }
    const Fixture f;
    const auto last_line =
        std::format("for this one, run: export PATH=\"{}:$PATH\"\n", f.bin.string());
    // The second time ~/.bashrc has the line already; the shell it runs in still does not.
    for (int i = 0; i < 2; ++i) {
        REQUIRE(f.run("/usr/bin:/bin", {"LOL_SKIP_SIGNATURE=1"}) == 0);
        INFO(f.output());
        CHECK(f.output().ends_with(last_line));
    }
    // On PATH already: nothing to say.
    REQUIRE(f.run("/usr/bin:/bin:" + f.bin.string(), {"LOL_SKIP_SIGNATURE=1"}) == 0);
    CHECK_FALSE(f.output().contains("export PATH"));
}

TEST_CASE("install.sh says when another lol comes first on PATH", "[update][slow]") {
    if (!have("curl")) {
        SKIP("needs curl");
    }
    const Fixture f;
    const auto older = f.tmp.path() / "older";
    std::filesystem::create_directories(older);
    test::write_file(older / "lol", test::fake_binary("0.1.0"), 0755);
    const auto path = std::format("{}:/usr/bin:/bin:{}", older.string(), f.bin.string());
    REQUIRE(f.run(path, {"LOL_SKIP_SIGNATURE=1"}) == 0);
    INFO(f.output());
    const auto last = f.output().substr(f.output().rfind('\n', f.output().size() - 2) + 1);
    CHECK(last.contains(std::format("your shell still starts {}/lol", older.string())));
    CHECK(last.contains(std::format("put {} first", f.bin.string())));
    // A link to the one just installed is that one.
    std::filesystem::remove(older / "lol");
    std::filesystem::create_symlink(f.bin / "lol", older / "lol");
    REQUIRE(f.run(path, {"LOL_SKIP_SIGNATURE=1"}) == 0);
    CHECK_FALSE(f.output().contains("still starts"));
}

TEST_CASE("install.sh finds a directory in the binary's place before it downloads",
          "[update][slow]") {
    if (!have("curl")) {
        SKIP("needs curl");
    }
    const Fixture f;
    std::filesystem::create_directories(f.bin / "lol");
    std::filesystem::permissions(f.home / ".local", std::filesystem::perms::owner_all);
    std::filesystem::permissions(f.bin, std::filesystem::perms::owner_all);
    CHECK(f.run("/usr/bin:/bin", {"LOL_SKIP_SIGNATURE=1"}) == 1);
    INFO(f.output());
    CHECK(f.output().contains(std::format("{}/lol is a directory; fix: move it", f.bin.string())));
    CHECK_FALSE(f.output().contains("downloading"));
    CHECK(test::listing(f.bin / "lol").empty());
}

TEST_CASE("install.sh that is told no shell writes where a bash in a container reads, too",
          "[update][slow]") {
    // Failure first: `docker run` sets no SHELL, and the bash it starts reads ~/.bashrc alone.
    if (!have("curl")) {
        SKIP("needs curl");
    }
    for (const bool bash : {true, false}) {
        INFO("a ~/.bashrc " << bash);
        const Fixture f;
        const auto line = std::format("\nexport PATH=\"{}:$PATH\"\n", f.bin.string());
        if (bash) {
            test::write_file(f.home / ".bashrc", "# mine\n", 0644);
        }
        for (int i = 0; i < 2; ++i) { // the second time both have it
            REQUIRE(f.run("/usr/bin:/bin", {"LOL_SKIP_SIGNATURE=1", "SHELL="}) == 0);
            INFO(f.output());
            CHECK(test::read_file(f.home / ".profile") == line);
            CHECK(f.output().contains(std::format("{} find lol ({}/.{}); for this one, run: ",
                                                  bash ? "new shells" : "new login shells",
                                                  f.home.string(),
                                                  bash ? "bashrc" : "profile")));
        }
        if (bash) {
            CHECK(test::read_file(f.home / ".bashrc") == "# mine\n" + line);
        } else {
            CHECK_FALSE(std::filesystem::exists(f.home / ".bashrc"));
        }
    }
}

TEST_CASE("install.sh that is told no shell writes one startup file though the other is read-only",
          "[update][slow]") {
    // Failure first: it gave up at a read-only ~/.profile, so bash did not find lol either.
    if (!have("curl")) {
        SKIP("needs curl");
    }
    const Fixture f;
    const auto profile = f.home / ".profile";
    const auto bashrc = f.home / ".bashrc";
    const bool no_profile = GENERATE(true, false);
    const auto& locked = no_profile ? profile : bashrc;
    const auto& open = no_profile ? bashrc : profile;
    test::write_file(locked, "# mine\n", 0444);
    test::write_file(open, "# mine\n", 0644);
    if (::access(locked.c_str(), W_OK) == 0) {
        SKIP("root writes through mode 0444");
    }
    REQUIRE(f.run("/usr/bin:/bin", {"LOL_SKIP_SIGNATURE=1", "SHELL="}) == 0);
    INFO(f.output());
    const auto line = std::format("export PATH=\"{}:$PATH\"", f.bin.string());
    CHECK(test::read_file(locked) == "# mine\n");
    CHECK(test::read_file(open) == std::format("# mine\n\n{}\n", line));
    CHECK(f.output().contains(std::format("{} find lol ({}); for this one, run: {}",
                                          no_profile ? "new shells" : "new login shells",
                                          open.string(),
                                          line)));
    CHECK(f.output().contains(
        std::format("cannot write {}: add the line to it yourself; ", locked.string())));
}

TEST_CASE("install.sh writes the PATH line where zsh reads it", "[update][slow]") {
    if (!have("curl")) {
        SKIP("needs curl");
    }
    const Fixture f;
    const auto dots = f.home / "dots";
    REQUIRE(f.run("/usr/bin:/bin",
                  {"LOL_SKIP_SIGNATURE=1", "SHELL=/bin/zsh", "ZDOTDIR=" + dots.string()}) == 0);
    INFO(f.output());
    CHECK(test::read_file(dots / ".zshrc").contains(f.bin.string()));
    CHECK_FALSE(std::filesystem::exists(f.home / ".zshrc"));
}

TEST_CASE("install.sh run by zsh installs the latest version", "[update][slow]") {
    if (!have("curl") || !have("zsh")) {
        SKIP("needs curl and zsh");
    }
    const Fixture f;
    const auto latest = f.tmp.path() / "releases" / "latest";
    std::filesystem::create_directories(latest);
    std::filesystem::rename(f.assets, latest / "download");
    const auto code = spawn({"/usr/bin/env", "zsh", f.script.string()},
                            {"PATH=/usr/bin:/bin",
                             "HOME=" + f.home.string(),
                             "SHELL=/bin/zsh",
                             "LOL_SKIP_SIGNATURE=1",
                             "LOL_RELEASES_URL=file://" + (f.tmp.path() / "releases").string()},
                            f.log);
    INFO(f.output());
    CHECK(code == 0);
    CHECK(f.output().contains("installed lol 0.2.0"));
}

TEST_CASE("install.sh with wget gives up after three tries where wget can count",
          "[update][slow]") {
    const Fixture f;
    const auto path = f.box("", "");
    std::filesystem::remove(std::filesystem::path{path} / "curl");
    const auto asked = f.tmp.path() / "asked";
    const auto version = GENERATE(std::string{"echo 'GNU Wget 1.25.0'; exit 0"}, // or busybox's
                                  std::string{"exit 1"});
    f.fake("wget",
           std::format("[ \"$1\" != --version ] || {{ {}; }}\necho \"$*\" >>'{}'\nexit 4",
                       version,
                       asked.string()));
    CHECK(f.run(path, {"LOL_SKIP_SIGNATURE=1"}) == 1);
    INFO(f.output());
    CHECK(f.output().contains("download failed"));
    const auto words = test::read_file(asked);
    CHECK(words.contains("-T 60"));
    CHECK(words.contains("-t 3") == version.contains("GNU"));
}
