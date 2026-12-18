#pragma once
// RAII guards for process-wide state a test changes: the environment, the umask, a signal's
// disposition, a resource limit, the child-subreaper flag and stderr. The gate runs a shard of
// hundreds of cases in one process (scripts/lib/shards.ts), so a case that changed any of these
// must put it back on every exit, a failed REQUIRE included, or the next case inherits it.
// Each guard restores in its destructor and says through ok() whether its change took; none
// throws. They are not thread-safe: change process state only while the test runs no thread.
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace lol::test {

// Sets environment variables for one scope and puts the old values back when it ends. setenv is
// not thread safe; it runs here before the test starts any thread, and only here.
class ScopedEnv {
public:
    ScopedEnv(std::initializer_list<std::pair<const char*, const char*>> vars) {
        for (const auto& [k, v] : vars) {
            const char* old = std::getenv(k); // NOLINT(concurrency-mt-unsafe)
            old_.emplace_back(k, old == nullptr ? std::nullopt : std::optional<std::string>(old));
            ::setenv(k, v, 1); // NOLINT(concurrency-mt-unsafe)
        }
    }

    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;
    ScopedEnv(ScopedEnv&&) = delete;
    ScopedEnv& operator=(ScopedEnv&&) = delete;

    ~ScopedEnv() {
        for (const auto& [k, v] : old_) {
            if (v) {
                ::setenv(k.c_str(), v->c_str(), 1); // NOLINT(concurrency-mt-unsafe)
            } else {
                ::unsetenv(k.c_str()); // NOLINT(concurrency-mt-unsafe)
            }
        }
    }

private:
    std::vector<std::pair<std::string, std::optional<std::string>>> old_;
};

// The umask for one scope.
class ScopedUmask {
public:
    explicit ScopedUmask(mode_t mask) : old_(::umask(mask)) {}

    ~ScopedUmask() { static_cast<void>(::umask(old_)); }

    ScopedUmask(const ScopedUmask&) = delete;
    ScopedUmask& operator=(const ScopedUmask&) = delete;
    ScopedUmask(ScopedUmask&&) = delete;
    ScopedUmask& operator=(ScopedUmask&&) = delete;

private:
    mode_t old_;
};

// A signal's disposition for one scope (SIG_IGN, SIG_DFL or a handler). With no handler it only
// saves it, for code under test that changes it.
class ScopedSignal {
public:
    explicit ScopedSignal(int sig) : sig_(sig), ok_(::sigaction(sig_, nullptr, &old_) == 0) {}

    ScopedSignal(int sig, void (*handler)(int)) : sig_(sig) {
        struct sigaction now{};
        now.sa_handler = handler;
        sigemptyset(&now.sa_mask);
        ok_ = ::sigaction(sig_, &now, &old_) == 0;
    }

    ~ScopedSignal() {
        if (ok_) {
            static_cast<void>(::sigaction(sig_, &old_, nullptr));
        }
    }

    ScopedSignal(const ScopedSignal&) = delete;
    ScopedSignal& operator=(const ScopedSignal&) = delete;
    ScopedSignal(ScopedSignal&&) = delete;
    ScopedSignal& operator=(ScopedSignal&&) = delete;

    [[nodiscard]] bool ok() const { return ok_; }

private:
    int sig_;
    struct sigaction old_{};
    bool ok_ = false;
};

// A resource limit's soft value for one scope; set() changes it again inside the scope. With no
// value it only saves the limit, for code under test that changes it.
class ScopedRlimit {
public:
    explicit ScopedRlimit(int resource)
        : resource_(resource), saved_(::getrlimit(resource_, &old_) == 0), ok_(saved_) {}

    ScopedRlimit(int resource, rlim_t soft) : ScopedRlimit(resource) { ok_ = set(soft); }

    ~ScopedRlimit() {
        if (saved_) {
            static_cast<void>(::setrlimit(resource_, &old_));
        }
    }

    ScopedRlimit(const ScopedRlimit&) = delete;
    ScopedRlimit& operator=(const ScopedRlimit&) = delete;
    ScopedRlimit(ScopedRlimit&&) = delete;
    ScopedRlimit& operator=(ScopedRlimit&&) = delete;

    [[nodiscard]] bool set(rlim_t soft) const {
        rlimit now = old_;
        now.rlim_cur = soft;
        return saved_ && ::setrlimit(resource_, &now) == 0;
    }

    [[nodiscard]] bool ok() const { return ok_; }

private:
    int resource_;
    rlimit old_{};
    bool saved_;
    bool ok_;
};

// This process as the child subreaper for one scope: orphans of its children are reparented
// here, so a test can see and reap what a killed child left.
class ScopedSubreaper {
public:
    ScopedSubreaper() : ok_(::prctl(PR_SET_CHILD_SUBREAPER, 1) == 0) {}

    ~ScopedSubreaper() { static_cast<void>(::prctl(PR_SET_CHILD_SUBREAPER, 0)); }

    ScopedSubreaper(const ScopedSubreaper&) = delete;
    ScopedSubreaper& operator=(const ScopedSubreaper&) = delete;
    ScopedSubreaper(ScopedSubreaper&&) = delete;
    ScopedSubreaper& operator=(ScopedSubreaper&&) = delete;

    [[nodiscard]] bool ok() const { return ok_; }

private:
    bool ok_;
};

// stderr into a file for one scope; the real stderr comes back on every exit.
class ScopedStderr {
public:
    explicit ScopedStderr(const std::string& path)
        : saved_(::dup(STDERR_FILENO))
        , ok_(saved_ >= 0 && std::freopen(path.c_str(), "w", stderr) != nullptr) {}

    ~ScopedStderr() {
        if (saved_ >= 0) {
            static_cast<void>(std::fflush(stderr));
            static_cast<void>(::dup2(saved_, STDERR_FILENO));
            static_cast<void>(::close(saved_));
        }
    }

    ScopedStderr(const ScopedStderr&) = delete;
    ScopedStderr& operator=(const ScopedStderr&) = delete;
    ScopedStderr(ScopedStderr&&) = delete;
    ScopedStderr& operator=(ScopedStderr&&) = delete;

    [[nodiscard]] bool ok() const { return ok_; }

private:
    int saved_;
    bool ok_;
};

} // namespace lol::test
