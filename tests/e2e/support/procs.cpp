#include "procs.hpp"

#include "lol/os/process.hpp"

#include "../../support/platform.hpp"
#include <sys/param.h>
#if defined(__APPLE__)
#include <sys/sysctl.h>

#include <climits>
#endif
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>

namespace lol::e2e {

namespace {

#if defined(__linux__)
// /proc/<pid>/stat: "pid (comm) state ppid pgrp session ..."; comm may hold spaces and parens,
// so it ends at the last ')'.
bool parse_stat(const std::string& line, ProcInfo& out) {
    const auto open = line.find('(');
    const auto close = line.rfind(')');
    if (open == std::string::npos || close == std::string::npos || close < open) {
        return false;
    }
    out.comm = line.substr(open + 1, close - open - 1);
    std::istringstream rest(line.substr(close + 1));
    long pid = 0;
    long ppid = 0;
    long pgid = 0;
    long sid = 0;
    if (std::from_chars(line.data(), line.data() + open, pid).ec != std::errc{}) {
        return false;
    }
    if (!(rest >> out.state >> ppid >> pgid >> sid)) {
        return false;
    }
    out.pid = static_cast<pid_t>(pid);
    out.ppid = static_cast<pid_t>(ppid);
    out.pgid = static_cast<pid_t>(pgid);
    out.sid = static_cast<pid_t>(sid);
    return true;
}
#endif

} // namespace

#if defined(__APPLE__)
namespace {

// The script a shell runs, which Linux names the process after; macOS names it after the shell.
// KERN_PROCARGS2: the number of arguments, the program's path, NULs, then each argument.
std::string script_of(pid_t pid) {
    std::array<int, 3> what{CTL_KERN, KERN_PROCARGS2, pid};
    std::string all(static_cast<std::size_t>(ARG_MAX), '\0');
    std::size_t size = all.size();
    if (::sysctl(what.data(), what.size(), all.data(), &size, nullptr, 0) != 0) {
        return {};
    }
    std::string_view rest(all.data(), size);
    rest.remove_prefix(std::min(rest.size(), sizeof(int)));
    rest.remove_prefix(std::min(rest.size(), rest.find('\0')));              // the path
    rest.remove_prefix(std::min(rest.size(), rest.find_first_not_of('\0'))); // its NULs
    rest.remove_prefix(std::min(rest.size(), rest.find('\0') + 1));          // the shell's own name
    const std::string_view script = rest.substr(0, rest.find('\0'));
    return script.ends_with(".sh") ? std::filesystem::path(script).filename().string()
                                   : std::string{};
}

} // namespace

std::vector<ProcInfo> list_processes() {
    std::vector<ProcInfo> out;
    for (const auto& [pid, p] : os::processes()) {
        std::array<char, 2 * MAXCOMLEN> name{};
        (void)::proc_name(pid, name.data(), name.size());
        const auto script =
            std::string_view(name.data()).ends_with("sh") ? script_of(pid) : std::string{};
        out.push_back({.pid = pid,
                       .ppid = p.ppid,
                       .pgid = p.pgrp,
                       .sid = p.session,
                       .state = p.zombie ? 'Z' : 'S', // the only two a test tells apart
                       .comm = script.empty() ? name.data() : script});
    }
    return out;
}
#else
std::vector<ProcInfo> list_processes() {
    std::vector<ProcInfo> out;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator("/proc", ec)) {
        const auto name = entry.path().filename().string();
        if (name.empty() || name.find_first_not_of("0123456789") != std::string::npos) {
            continue;
        }
        std::ifstream file(entry.path() / "stat");
        std::string line;
        if (!std::getline(file, line)) {
            continue; // exited between readdir and open
        }
        ProcInfo info;
        if (parse_stat(line, info)) {
            out.push_back(std::move(info));
        }
    }
    return out;
}
#endif

std::vector<ProcInfo> session_members(pid_t sid, pid_t except) {
    std::vector<ProcInfo> out;
    for (auto& p : list_processes()) {
        if (p.sid == sid && p.pid != except) {
            out.push_back(std::move(p));
        }
    }
    return out;
}

std::vector<ProcInfo> descendants_of(pid_t root) {
    const auto all = list_processes();
    std::unordered_multimap<pid_t, const ProcInfo*> children;
    for (const auto& p : all) {
        children.emplace(p.ppid, &p);
    }
    std::vector<ProcInfo> out;
    std::vector<pid_t> todo{root};
    while (!todo.empty()) {
        const pid_t parent = todo.back();
        todo.pop_back();
        const auto [first, last] = children.equal_range(parent);
        for (auto it = first; it != last; ++it) {
            out.push_back(*it->second);
            todo.push_back(it->second->pid);
        }
    }
    return out;
}

std::string describe(const std::vector<ProcInfo>& procs) {
    std::string out;
    for (const auto& p : procs) {
        out += std::format(
            "{} {} {} (ppid {}, pgid {}, sid {})\n", p.pid, p.comm, p.state, p.ppid, p.pgid, p.sid);
    }
    return out.empty() ? std::string{"(none)"} : out;
}

SubreaperScope::SubreaperScope() {
    if (!test::adopt_orphans(true)) {
        std::perror("e2e: PR_SET_CHILD_SUBREAPER");
    }
}

SubreaperScope::~SubreaperScope() {
    (void)test::adopt_orphans(false);
}

int SubreaperScope::reap_orphans(pid_t keep) {
    int reaped = 0;
    const pid_t self = ::getpid();
    for (const auto& p : list_processes()) {
        if (p.ppid == self && p.state == 'Z' && p.pid != keep &&
            ::waitpid(p.pid, nullptr, WNOHANG) == p.pid) {
            ++reaped;
        }
    }
    return reaped;
}

} // namespace lol::e2e
