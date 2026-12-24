#pragma once

#include <sys/types.h>

#include <string>
#include <vector>

namespace lol::e2e {

// A process, as /proc/<pid>/stat has it.
struct ProcInfo {
    pid_t pid = 0;
    pid_t ppid = 0;
    pid_t pgid = 0;
    pid_t sid = 0;
    char state = '?'; // R, S, D, Z (zombie), T, ...
    std::string comm;
};

// Every process this user may see. Processes that exit mid-scan are skipped.
[[nodiscard]] std::vector<ProcInfo> list_processes();

// Processes of session `sid`, except `except` (usually the session leader itself).
[[nodiscard]] std::vector<ProcInfo> session_members(pid_t sid, pid_t except = 0);

// Every descendant of `root` by parent links, at the moment of the scan.
[[nodiscard]] std::vector<ProcInfo> descendants_of(pid_t root);

// "pid comm state" per line, for assertion messages.
[[nodiscard]] std::string describe(const std::vector<ProcInfo>& procs);

// While alive, orphaned descendants of this process are reparented to it (not to init), so a
// test can see and reap what a killed child left behind. macOS has no such thing: launchd takes
// and reaps them, and what is left is seen by its session alone. The destructor turns the flag off.
class SubreaperScope {
public:
    SubreaperScope();
    ~SubreaperScope();
    SubreaperScope(const SubreaperScope&) = delete;
    SubreaperScope& operator=(const SubreaperScope&) = delete;
    SubreaperScope(SubreaperScope&&) = delete;
    SubreaperScope& operator=(SubreaperScope&&) = delete;

    // Reaps exited orphans (zombie children of this process), except `keep` (a Child the test
    // still owns and reaps itself); returns how many.
    int reap_orphans(pid_t keep);
};

} // namespace lol::e2e
