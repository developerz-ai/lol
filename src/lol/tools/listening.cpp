#include "lol/tools/listening.hpp"

#include "lol/tools/process.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <set>
#include <sstream>
#include <string_view>
#include <system_error>

namespace lol::tools {

namespace {

// The inodes of the sockets a process has open.
void add_sockets(pid_t pid, std::set<std::string>& inodes) {
    std::error_code ec;
    for (std::filesystem::directory_iterator it(std::format("/proc/{}/fd", pid), ec), end;
         !ec && it != end;
         it.increment(ec)) {
        std::error_code gone; // closed since it was listed
        const auto target = std::filesystem::read_symlink(it->path(), gone).string();
        constexpr std::string_view kSocket = "socket:[";
        if (target.starts_with(kSocket) && target.ends_with(']')) {
            inodes.insert(target.substr(kSocket.size(), target.size() - kSocket.size() - 1));
        }
    }
}

// `0100007F:1F90`, an address as /proc/net/tcp and tcp6 print it: 32-bit words in the machine's
// byte order, then the port.
std::optional<std::string> address_of(std::string_view hex) {
    const auto colon = hex.find(':');
    if (colon != 8 && colon != 32) {
        return std::nullopt;
    }
    std::array<std::uint32_t, 4> words{};
    for (std::size_t i = 0; i * 8 < colon; ++i) {
        const auto word = hex.substr(i * 8, 8);
        if (std::from_chars(word.data(), word.data() + word.size(), words.at(i), 16).ec !=
            std::errc{}) {
            return std::nullopt;
        }
    }
    std::uint16_t port = 0;
    const auto tail = hex.substr(colon + 1);
    if (std::from_chars(tail.data(), tail.data() + tail.size(), port, 16).ec != std::errc{}) {
        return std::nullopt;
    }
    if (std::ranges::all_of(words, [](std::uint32_t w) { return w == 0; })) {
        return std::format("*:{}", port);
    }
    std::array<char, INET6_ADDRSTRLEN> text{};
    const bool v4 = colon == 8;
    if (::inet_ntop(v4 ? AF_INET : AF_INET6, words.data(), text.data(), text.size()) == nullptr) {
        return std::nullopt;
    }
    return v4 ? std::format("{}:{}", text.data(), port) : std::format("[{}]:{}", text.data(), port);
}

// The addresses that the sockets `inodes` listen on, of a /proc/net/tcp or tcp6.
void add_listening(std::istream& in,
                   const std::set<std::string>& inodes,
                   std::set<std::string>& found) {
    std::string line;
    std::getline(in, line); // the header
    while (std::getline(in, line)) {
        // sl local remote state queues timer retransmits uid timeout inode
        std::istringstream fields(line);
        std::array<std::string, 10> f;
        for (auto& each : f) {
            fields >> each;
        }
        constexpr std::string_view kListen = "0A";
        if (f[3] == kListen && inodes.contains(f[9])) {
            if (auto address = address_of(f[1])) {
                found.insert(std::move(*address));
            }
        }
    }
}

} // namespace

std::vector<std::string> listening_on(pid_t pgid) {
    const auto pids = group_members(pgid);
    std::set<std::string> inodes;
    for (const auto pid : pids) {
        add_sockets(pid, inodes);
    }
    std::set<std::string> found;
    if (inodes.empty()) {
        return {};
    }
    // Each member's own tables, once a network namespace: it may run in another than lol, and one
    // that has ended has none.
    std::set<std::string> read;
    for (const auto pid : pids) {
        std::error_code gone;
        const auto space =
            std::filesystem::read_symlink(std::format("/proc/{}/ns/net", pid), gone).string();
        if (gone || read.contains(space)) {
            continue;
        }
        for (const auto* table : {"tcp", "tcp6"}) {
            std::ifstream in(std::format("/proc/{}/net/{}", pid, table));
            if (in) {
                read.insert(space);
                add_listening(in, inodes, found);
            }
        }
    }
    return {found.begin(), found.end()};
}

} // namespace lol::tools
