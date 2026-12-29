#include "lol/tools/builtin.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/state.hpp"

#include "support/platform.hpp"
#include "support/tools_fakes.hpp"
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__linux__)
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#endif

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_future.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstddef>
#include <format>
#include <fstream>
#include <future>
#include <string>
#include <thread>
#include <vector>

using namespace lol::tools;
using lol::test::put;
using lol::test::slurp;
using lol::test::TempDir;
using lol::test::ToolHarness;

namespace {

// A line of `width` bytes per number: "000042xxxx…\n".
std::string numbered_lines(std::size_t from, std::size_t count, std::size_t width = 64) {
    std::string out(count * width, 'x');
    for (std::size_t i = 0; i < count; ++i) { // no std::format: a case asks for 3.2 M lines
        const auto digits = std::to_string(from + i);
        const auto padded = std::string(6 - std::min<std::size_t>(digits.size(), 6), '0') + digits;
        out.replace(i * width, padded.size(), padded);
        out[((i + 1) * width) - 1] = '\n';
    }
    return out;
}

} // namespace

TEST_CASE("mmap: a file truncated under the mapping is an error, never a crash", "[tools][mmap]") {
    TempDir dir;
    const auto p = put(dir, "big.txt", numbered_lines(0, 100'000)); // 6.4 MB
    auto m = MappedFile::open(p);
    REQUIRE(m);
    REQUIRE(::truncate(p.c_str(), 0) == 0);
    auto past = m->copy(5'000'000, 100);
    REQUIRE_FALSE(past);
    CHECK(past.error().find("shrank while it was read") != std::string::npos);
    auto found = m->find("zzz", 0);
    REQUIRE_FALSE(found);
    auto index = line_index(*m);
    REQUIRE_FALSE(index);
}

TEST_CASE("mmap: find crosses window boundaries and copy clamps at the end", "[tools][mmap]") {
    TempDir dir;
    std::string text(9UZ * 1024 * 1024, 'a');
    const std::size_t across = 4UZ * 1024 * 1024 - 2; // straddles the first 4 MiB window
    text.replace(across, 5, "NEEDL");
    text.replace(text.size() - 5, 5, "NEEDL");
    const auto p = put(dir, "a.txt", text);
    auto m = MappedFile::open(p);
    REQUIRE(m);
    CHECK(m->size() == text.size());
    auto first = m->find("NEEDL", 0);
    REQUIRE(first);
    CHECK(*first == across);
    auto second = m->find("NEEDL", across + 1);
    REQUIRE(second);
    CHECK(*second == text.size() - 5);
    auto none = m->find("NEEDL", text.size() - 4);
    REQUIRE(none);
    CHECK(*none == MappedFile::npos);
    auto tail = m->copy(text.size() - 3, 100);
    REQUIRE(tail);
    CHECK(*tail == "EDL");
}

TEST_CASE("mmap: the line index counts lines, hashes like hash_bytes and is cached per stamp",
          "[tools][mmap]") {
    TempDir dir;
    const auto text = numbered_lines(1, 5000) + "no newline at the end";
    const auto p = put(dir, "a.txt", text);
    auto m = MappedFile::open(p);
    REQUIRE(m);
    auto index = line_index(*m);
    REQUIRE(index);
    CHECK((*index)->lines == 5001);
    CHECK((*index)->hash == hash_bytes(text));
    REQUIRE((*index)->starts.size() == 5001 / LineIndex::kStride + 1);
    CHECK((*index)->starts[1] == LineIndex::kStride * 64);
    auto digest = digest_file(p);
    REQUIRE(digest);
    CHECK(digest->hash == hash_bytes(text));
}

TEST_CASE("replace_one streams the old bytes from a file and from memory alike", "[tools][mmap]") {
    TempDir dir;
    const auto p = put(dir, "a.txt", "0123456789");
    const std::vector<Splice> splices{{.begin = 1, .end = 3, .with = "AB"},
                                      {.begin = 5, .end = 5, .with = "++"},
                                      {.begin = 9, .end = 10, .with = ""}};
    {
        auto m = MappedFile::open(p);
        REQUIRE(m);
        auto w =
            replace_one({}, p, ByteSource{.fd = m->fd(), .size = m->size()}, splices, m->stamp());
        REQUIRE(w);
        CHECK(w->hash == hash_bytes("0AB34++5678"));
        REQUIRE(w->stamp);
    }
    CHECK(slurp(dir, "a.txt") == "0AB34++5678");
    auto w = replace_one({}, p, ByteSource{.bytes = "xyz"}, {}, stamp_of(p));
    REQUIRE(w);
    CHECK(slurp(dir, "a.txt") == "xyz");
}

TEST_CASE("replace_one writes the pieces of a rewrite together", "[tools][mmap]") {
    // One write(2) each was 1.8 million of them for a rename across 3,000 files.
    const auto writes = [] {
        std::ifstream in("/proc/self/io");
        for (std::string key; in >> key;) {
            std::size_t value = 0;
            in >> value;
            if (key == "syscw:") {
                return value;
            }
        }
        return std::size_t{0};
    };
    if (writes() == 0) {
        SKIP("macOS, or a kernel without /proc/self/io: nothing counts a process's writes");
    }
    TempDir dir;
    const auto old = numbered_lines(0, 5'000);
    const auto p = put(dir, "a.txt", old);
    std::vector<Splice> splices;
    std::string want = old;
    const std::string big(300UZ * 1024, 'b'); // more than is ever held back
    for (std::size_t at = 0; at < old.size(); at += 64) {
        splices.push_back({.begin = at, .end = at + 6, .with = "NUMBER"});
        want.replace(at, 6, "NUMBER");
    }
    splices.push_back({.begin = old.size(), .end = old.size(), .with = big});
    want += big;
    const auto before = writes();
    const auto done =
        replace_one(dir / "journals", p, ByteSource{.bytes = old}, splices, stamp_of(p));
    REQUIRE(done);
    CHECK(writes() - before < 50); // 10,001 pieces
    CHECK(slurp(dir, "a.txt") == want);
    CHECK(done->hash == hash_bytes(want));
}

TEST_CASE("FileBatch: all renamed in on commit; nothing changed and nothing left when it dies",
          "[tools][mmap]") {
    TempDir dir;
    const auto a = put(dir, "a.txt", "A");
    const auto b = put(dir, "sub/b.txt", "B");
    {
        FileBatch batch;
        REQUIRE(batch.stage(a, ByteSource{.bytes = "A2"}, {}, stamp_of(a)));
        REQUIRE(batch.stage(b, ByteSource{.bytes = "B2"}, {}, stamp_of(b)));
        CHECK(slurp(dir, "a.txt") == "A"); // staged only
    }
    CHECK(slurp(dir, "a.txt") == "A");
    CHECK(std::distance(std::filesystem::directory_iterator(dir.path()),
                        std::filesystem::directory_iterator{}) == 2); // a.txt and sub/
    FileBatch batch;
    REQUIRE(batch.stage(a, ByteSource{.bytes = "A2"}, {}, stamp_of(a)));
    REQUIRE(batch.stage(b, ByteSource{.bytes = "B2"}, {}, stamp_of(b)));
    auto written = batch.commit();
    REQUIRE(written);
    CHECK(written->size() == 2);
    CHECK(slurp(dir, "a.txt") == "A2");
    CHECK(slurp(dir, "sub/b.txt") == "B2");
    CHECK(std::distance(std::filesystem::directory_iterator(dir / "sub"),
                        std::filesystem::directory_iterator{}) == 1);
}

TEST_CASE("FileBatch: a rename that fails puts back the files already replaced", "[tools][mmap]") {
    TempDir dir;
    const auto a = put(dir, "a.txt", "A");
    const auto b = put(dir, "b.txt", "B");
    FileBatch batch;
    REQUIRE(batch.stage(a, ByteSource{.bytes = "A2"}, {}, stamp_of(a)));
    REQUIRE(batch.stage(b, ByteSource{.bytes = "B2"}, {}, stamp_of(b)));
    // b.txt becomes a directory after it was staged: its rename fails.
    std::filesystem::remove(b);
    std::filesystem::create_directories(b / "keep");
    auto written = batch.commit();
    REQUIRE_FALSE(written);
    CHECK(written.error().find("no file of the batch was changed") != std::string::npos);
    CHECK(slurp(dir, "a.txt") == "A");
}

TEST_CASE("FileBatch: a file saved while the batch was staged is kept, the batch undone",
          "[tools][mmap]") {
    // FT4: a codemod staged for seconds, then renamed over what the user saved meanwhile.
    TempDir dir;
    const auto a = put(dir, "a.txt", "A");
    const auto b = put(dir, "b.txt", "B");
    {
        FileBatch batch;
        REQUIRE(batch.stage(a, ByteSource{.bytes = "A2"}, {}, stamp_of(a)));
        REQUIRE(batch.stage(b, ByteSource{.bytes = "B2"}, {}, stamp_of(b)));
        put(dir, "b.txt", "the user's B"); // same inode, new bytes
        auto written = batch.commit();
        REQUIRE_FALSE(written);
        CHECK(written.error().find(b.string() + " changed on disk") != std::string::npos);
        CHECK(written.error().find("no file of the batch was changed") != std::string::npos);
    }
    CHECK(slurp(dir, "a.txt") == "A");
    CHECK(slurp(dir, "b.txt") == "the user's B");
    CHECK(std::distance(std::filesystem::directory_iterator(dir.path()),
                        std::filesystem::directory_iterator{}) == 2); // no temp file left
}

namespace {

// The files of a directory, sorted.
std::vector<std::string> names_in(const std::filesystem::path& dir) {
    std::vector<std::string> out;
    for (const auto& e : std::filesystem::directory_iterator(dir)) {
        out.push_back(e.path().filename().string());
    }
    std::ranges::sort(out);
    return out;
}

// Runs `f` in a child process, which it ends with die_as_killed().
template <class F>
void in_a_killed_process(F&& f) {
    const auto pid = ::fork();
    REQUIRE(pid >= 0);
    if (pid == 0) {
        f();
        ::_exit(1); // f gave up before it was killed
    }
    int status = 0;
    REQUIRE(::waitpid(pid, &status, 0) == pid);
    REQUIRE(WIFSIGNALED(status));
    REQUIRE(WTERMSIG(status) == SIGKILL);
}

// As `kill -9` ends a process: no destructor and no handler of it runs.
void die_as_killed() {
    (void)::kill(::getpid(), SIGKILL);
}

enum class Ran : std::uint8_t { stopped, to_its_end, untraceable };

// From the first call to the last: a moment that one pass stepped over, the next one finds.
constexpr int kPasses = 2;

// Runs `f` in a child process that stops as it enters its `n`-th system call, so between two of
// them whatever they are. `then(pid)` runs meanwhile, and the child goes on if it is still alive.
#if defined(__APPLE__)
// macOS traces no system calls: here `n` is a moment, each a little after the last, so the same
// places are reached in turn, and none can be named.
// The half done batch of each moment takes long to make, so they lie further apart.
constexpr int kStride = 5;
// So many ends in a row, and there is no later moment to try: one alone may be a slow test.
constexpr int kEnds = 20;
// A slow disk has thousands of moments: past a minute, this many at once.
constexpr int kHurry = 25;

// The `n`-th moment. Even steps up to 5 ms, then each is a hundredth of the time gone by: a disk
// that took 70 ms for what takes 14 made even steps to its end last two minutes.
std::chrono::microseconds moment_after(int n) {
    constexpr int kEven = 250;
    constexpr double kStepUs = 20;
    const double even = kStepUs * std::min(n, kEven);
    return std::chrono::microseconds{std::llround(even * std::pow(1.01, std::max(n - kEven, 0)))};
}

// Runs `f` in a child process and returns at its `n`-th moment. The child waits for the parent's
// word: one that ran ahead was over before a busy machine let the parent look.
template <class F>
pid_t child_at(int n, F&& f) {
    std::array<int, 2> ready{-1, -1};
    std::array<int, 2> go{-1, -1};
    REQUIRE((::pipe(ready.data()) == 0 && ::pipe(go.data()) == 0));
    const auto pid = ::fork();
    REQUIRE(pid >= 0);
    char byte = 0;
    if (pid == 0) {
        if (::write(ready[1], "r", 1) != 1 || ::read(go[0], &byte, 1) != 1) {
            ::_exit(1);
        }
        f();
        ::_exit(0);
    }
    REQUIRE((::read(ready[0], &byte, 1) == 1 && ::write(go[1], "g", 1) == 1));
    const auto moment = std::chrono::steady_clock::now() + moment_after(n);
    while (std::chrono::steady_clock::now() < moment) {
    }
    for (const int fd : {ready[0], ready[1], go[0], go[1]}) {
        ::close(fd);
    }
    return pid;
}

template <class F, class Then>
Ran stopped_at_call(int n, F&& f, Then&& then) {
    const auto pid = child_at(n, std::forward<F>(f));
    (void)::kill(pid, SIGSTOP);
    int status = 0;
    REQUIRE(::waitpid(pid, &status, WUNTRACED) == pid);
    if (WIFEXITED(status)) {
        return Ran::to_its_end;
    }
    REQUIRE(WIFSTOPPED(status));
    then(pid);
    (void)::kill(pid, SIGCONT);
    REQUIRE(::waitpid(pid, &status, 0) == pid);
    REQUIRE((WIFEXITED(status) && WEXITSTATUS(status) == 0));
    return Ran::stopped;
}

// Not stopped first: macOS 15 loses a kill that comes right after the stop, once in 4,200 times (45
// of 191,077), and the child is frozen for good. A stop that goes on lost none in 181,351.
template <class F>
Ran killed_at_call(int n, F&& f) {
    const auto pid = child_at(n, std::forward<F>(f));
    (void)::kill(pid, SIGKILL);
    int status = 0;
    REQUIRE(::waitpid(pid, &status, 0) == pid);
    return WIFEXITED(status) ? Ran::to_its_end : Ran::stopped;
}
#else
constexpr int kStride = 1;
constexpr int kEnds = 1;
constexpr int kHurry = 1; // each call, however long that takes

template <class F, class Then>
Ran stopped_at_call(int n, F&& f, Then&& then) {
    const auto pid = ::fork();
    REQUIRE(pid >= 0);
    if (pid == 0) {
        if (::ptrace(PTRACE_TRACEME, 0, nullptr, nullptr) != 0) {
            ::_exit(1);
        }
        (void)::raise(SIGSTOP);
        f();
        ::_exit(0);
    }
    int status = 0;
    REQUIRE(::waitpid(pid, &status, 0) == pid);
    if (WIFEXITED(status)) {
        return Ran::untraceable;
    }
    // Each call stops it twice: where it enters, where it leaves.
    for (int stop = 0; stop < (2 * n) + 1; ++stop) {
        REQUIRE(::ptrace(PTRACE_SYSCALL, pid, nullptr, nullptr) == 0);
        REQUIRE(::waitpid(pid, &status, 0) == pid);
        if (WIFEXITED(status)) {
            return Ran::to_its_end;
        }
        REQUIRE(WIFSTOPPED(status));
    }
    then(pid);
    (void)::ptrace(PTRACE_DETACH, pid, nullptr, nullptr); // a killed one is gone already
    REQUIRE(::waitpid(pid, &status, 0) == pid);
    REQUIRE((WIFSIGNALED(status) || WEXITSTATUS(status) == 0));
    return Ran::stopped;
}

template <class F>
Ran killed_at_call(int n, F&& f) {
    return stopped_at_call(
        n, std::forward<F>(f), [](pid_t pid) { REQUIRE(::kill(pid, SIGKILL) == 0); });
}
#endif

// a.txt and b.txt, and the journal of a batch that a kill stopped when it had replaced only a.txt.
struct HalfDone {
    TempDir dir;
    TempDir scratch;
    std::filesystem::path a = put(dir, "a.txt", "old a");
    std::filesystem::path b = put(dir, "b.txt", "old b");
    std::filesystem::path journals = FileBatch::journals(scratch.path());

    void commit() const {
        FileBatch batch(journals);
        for (const auto& f : {a, b}) {
            const auto fresh = "new " + f.stem().string();
            [[maybe_unused]] const auto staged =
                batch.stage(f, ByteSource{.bytes = fresh}, {}, stamp_of(f));
        }
        [[maybe_unused]] const auto written = batch.commit();
    }

    void sweep() const { FileBatch::sweep(journals); }

    // What is beside the two files.
    [[nodiscard]] std::vector<std::string> beside() const {
        auto left = names_in(dir.path());
        std::erase_if(left,
                      [](const std::string& name) { return name == "a.txt" || name == "b.txt"; });
        return left;
    }

    [[nodiscard]] bool only_the_old_a_beside() const {
        const auto left = beside();
        return left.size() == 1 && left[0].starts_with(".a.txt.lol-") &&
               slurp(dir, left[0]) == "old a";
    }
};

// nullptr: a child process cannot be traced here.
#if defined(__APPLE__)
std::unique_ptr<HalfDone> half_done() {
    for (int tries = 0; tries < 500; ++tries) {
        auto half = std::make_unique<HalfDone>();
        const auto pid = ::fork();
        REQUIRE(pid >= 0);
        if (pid == 0) {
            half->commit();
            ::_exit(0);
        }
        // Killed as soon as the first file is in: the second may be by then, too.
        bool ended = false;
        while (!ended && slurp(half->dir, "a.txt") != "new a") {
            ended = ::waitpid(pid, nullptr, WNOHANG) == pid;
        }
        if (!ended) {
            (void)::kill(pid, SIGKILL);
            REQUIRE(::waitpid(pid, nullptr, 0) == pid);
        }
        if (slurp(half->dir, "a.txt") == "new a" && slurp(half->dir, "b.txt") == "old b") {
            return half;
        }
    }
    FAIL("no kill leaves the batch half done");
    return nullptr;
}
#else
std::unique_ptr<HalfDone> half_done() {
    static int call = 0; // the last that left it so: near the next, the heap makes a few calls too
    for (int past = 0; past < kPasses;) {
        auto half = std::make_unique<HalfDone>();
        const auto ran = killed_at_call(call, [&half] { half->commit(); });
        if (ran == Ran::untraceable) {
            return nullptr;
        }
        const bool a_in = slurp(half->dir, "a.txt") == "new a";
        const bool b_in = slurp(half->dir, "b.txt") == "new b";
        if (a_in && !b_in) {
            return half;
        }
        const bool over = b_in || ran == Ran::to_its_end; // there is no later call to try
        past += over ? 1 : 0;
        call = over ? 0 : call + 1;
    }
    FAIL("no kill leaves the batch half done");
    return nullptr;
}
#endif

// As an editor saves: a new file, renamed over the old one, or the old one written again.
void save(const std::filesystem::path& p, std::string_view text, bool in_place) {
    const auto to = in_place ? p : std::filesystem::path(p.string() + "~");
    std::ofstream(to, std::ios::trunc) << text;
    if (!in_place) {
        std::filesystem::rename(to, p);
    }
}

// Ends each renameat2 of this process with EINVAL, as a file system does that cannot swap files.
bool without_swap() {
#if defined(__APPLE__)
    return false; // no seccomp
#else
    std::array<sock_filter, 4> code{
        sock_filter{
            .code = BPF_LD | BPF_W | BPF_ABS, .jt = 0, .jf = 0, .k = offsetof(seccomp_data, nr)},
        sock_filter{.code = BPF_JMP | BPF_JEQ | BPF_K, .jt = 0, .jf = 1, .k = SYS_renameat2},
        sock_filter{.code = BPF_RET | BPF_K, .jt = 0, .jf = 0, .k = SECCOMP_RET_ERRNO | EINVAL},
        sock_filter{.code = BPF_RET | BPF_K, .jt = 0, .jf = 0, .k = SECCOMP_RET_ALLOW}};
    const sock_fprog program{.len = code.size(), .filter = code.data()};
    return ::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0 &&
           ::prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program) == 0;
#endif
}

} // namespace

TEST_CASE("FileBatch: killed at any system call, it is swept to all of the files or none",
          "[tools][mmap]") {
    // The sweep deleted the backups of a batch killed between two renames: one file new, one old,
    // and the first one's old content gone.
    const std::array<std::string, 3> names{"a.txt", "b.txt", "c.txt"};
    bool told = false; // the half-done batch whose file someone worked on
    int half = 0;
    // Not before a half-done batch was seen for each of the two: the one worked on, the one swept.
    const auto in_a_minute = std::chrono::steady_clock::now() + std::chrono::minutes{1};
    const auto hurries = [&] {
        return told && half > 1 && std::chrono::steady_clock::now() >= in_a_minute;
    };
    for (int n = 0, ends = 0, past = 0; ends < (hurries() ? 1 : kEnds);
         n += hurries() ? kHurry : 1) {
        TempDir dir;
        const TempDir scratch;
        const auto journals = FileBatch::journals(scratch.path());
        std::vector<std::filesystem::path> files;
        for (const auto& name : names) {
            files.push_back(put(dir, name, "old " + name));
        }
        const auto ran = killed_at_call(n, [&] {
            FileBatch batch(journals);
            for (const auto& f : files) {
                const auto fresh = "new " + f.filename().string();
                [[maybe_unused]] const auto staged =
                    batch.stage(f, ByteSource{.bytes = fresh}, {}, stamp_of(f));
            }
            [[maybe_unused]] const auto written = batch.commit();
        });
        if (ran == Ran::untraceable) {
            SKIP("a child process cannot be traced here");
        }
        ends = ran == Ran::to_its_end ? ends + 1 : 0;
        // The heap makes a few calls more or less each time: the one moment with a single new file
        // can be stepped over. Then once more from the first call.
        if (ends == kEnds && !told && ++past < kPasses) {
            n = -1;
            ends = 0;
        }
        const auto is_new = [&dir](const std::string& name) {
            return slurp(dir, name).starts_with("new ");
        };
        const auto news = std::ranges::count_if(names, is_new);
        half += news != 0 && news != 3 ? 1 : 0;
        INFO("killed at call " << n << ", " << news << " files new");
        if (news == 1 && !told) {
            told = true;
            std::ofstream(files[0], std::ios::app) << " and mine";
            FileBatch::sweep(journals);
            CHECK(slurp(dir, "a.txt") == "new a.txt and mine");
            CHECK(slurp(dir, "b.txt") == "old b.txt");
            const auto left = names_in(dir.path());
            CHECK(std::ranges::any_of(left, [&dir](const std::string& name) {
                return name.starts_with(".a.txt.lol-") && slurp(dir, name) == "old a.txt";
            }));
            continue;
        }
        FileBatch::sweep(journals);
        const auto now = std::ranges::count_if(names, is_new);
        REQUIRE((now == 0 || now == 3));
        for (const auto& name : names) {
            REQUIRE(slurp(dir, name) == (now == 0 ? "old " : "new ") + name);
        }
        REQUIRE(names_in(journals.parent_path()).size() <= 1);
        REQUIRE((!std::filesystem::exists(journals) || names_in(journals).empty()));
        // At most the temp file it was killed right after making, still empty.
        auto left = names_in(dir.path());
        std::erase_if(
            left, [&names](const std::string& name) { return std::ranges::contains(names, name); });
        REQUIRE(left.size() <= 1);
        REQUIRE((left.empty() || slurp(dir, left[0]).empty()));
        if (ran == Ran::to_its_end) {
            CHECK(now == 3);
            CHECK(left.empty());
        }
    }
    CHECK(told);
    CHECK(half > 0);
}

TEST_CASE("FileBatch: a file rewritten after the kill keeps its bytes, whatever its size and mtime",
          "[tools][mmap]") {
    const auto half = half_done();
    if (!half) {
        SKIP("a child process cannot be traced here");
    }
    SECTION("written again, its size and mtime as they were") {
        struct stat was{};
        REQUIRE(::stat(half->a.c_str(), &was) == 0);
        save(half->a, "mine!", true);
        const std::array<timespec, 2> times{was.st_atim, was.st_mtim};
        REQUIRE(::utimensat(AT_FDCWD, half->a.c_str(), times.data(), 0) == 0);
        struct stat now{};
        REQUIRE(::stat(half->a.c_str(), &now) == 0);
        REQUIRE(now.st_size == was.st_size);
        REQUIRE(now.st_mtim.tv_nsec == was.st_mtim.tv_nsec);
        half->sweep();
        CHECK(slurp(half->dir, "a.txt") == "mine!");
    }
    SECTION("moved, with a link where it was") {
        const auto moved = half->scratch.path() / "moved.txt";
        std::filesystem::rename(half->a, moved);
        std::filesystem::create_symlink(moved, half->a);
        half->sweep();
        CHECK(std::filesystem::is_symlink(half->a));
        CHECK(slurp(half->dir, "a.txt") == "new a");
    }
    CHECK(slurp(half->dir, "b.txt") == "old b");
    CHECK(half->only_the_old_a_beside());
    CHECK(names_in(half->journals).empty());
}

TEST_CASE("FileBatch: a save at any moment of the sweep is in the file when the sweep ends",
          "[tools][mmap]") {
    for (const bool in_place : {false, true}) {
        bool stopped = false;
        for (int call = 0, ends = 0; ends < kEnds; call += kStride) {
            const auto half = half_done();
            if (!half) {
                SKIP("a child process cannot be traced here");
            }
            const auto ran = stopped_at_call(
                call, [&half] { half->sweep(); }, [&](pid_t) { save(half->a, "mine", in_place); });
            INFO("saved at call " << call << (in_place ? ", in place" : ", by a rename"));
            ends = ran == Ran::to_its_end ? ends + 1 : 0;
            if (ran == Ran::to_its_end) {
                CHECK(slurp(half->dir, "a.txt") == "old a");
                CHECK(half->beside().empty());
                continue;
            }
            stopped = true;
            REQUIRE(slurp(half->dir, "a.txt") == "mine");
            REQUIRE(slurp(half->dir, "b.txt") == "old b");
            REQUIRE((half->beside().empty() || half->only_the_old_a_beside()));
        }
        CHECK(stopped);
    }
}

TEST_CASE("FileBatch: a sweep killed at any system call is finished by the next one",
          "[tools][mmap]") {
    for (int call = 0, ends = 0; ends < kEnds; call += kStride) {
        const auto half = half_done();
        if (!half) {
            SKIP("a child process cannot be traced here");
        }
        const auto ran = killed_at_call(call, [&half] { half->sweep(); });
        ends = ran == Ran::to_its_end ? ends + 1 : 0;
        half->sweep();
        INFO("killed at call " << call);
        REQUIRE(slurp(half->dir, "a.txt") == "old a");
        REQUIRE(slurp(half->dir, "b.txt") == "old b");
        REQUIRE(half->beside().empty());
        REQUIRE(names_in(half->journals).empty());
    }
}

TEST_CASE(
    "FileBatch: where files cannot be swapped, a sweep leaves the old content beside the file",
    "[tools][mmap]") {
    const auto half = half_done();
    if (!half) {
        SKIP("a child process cannot be traced here");
    }
    const auto pid = ::fork();
    REQUIRE(pid >= 0);
    if (pid == 0) {
        if (!without_swap()) {
            ::_exit(1);
        }
        half->sweep();
        ::_exit(0);
    }
    int status = 0;
    REQUIRE(::waitpid(pid, &status, 0) == pid);
    if (WEXITSTATUS(status) != 0) {
        SKIP("a system call cannot be filtered here");
    }
    CHECK(slurp(half->dir, "a.txt") == "new a");
    CHECK(slurp(half->dir, "b.txt") == "old b");
    CHECK(half->only_the_old_a_beside());
    CHECK(names_in(half->journals).empty());
}

TEST_CASE("FileBatch: a file saved while a failed batch is undone keeps the save",
          "[tools][mmap]") {
    // b.txt changed since it was staged, so the batch takes a.txt back.
    for (int call = 0, ends = 0; ends < kEnds; ++call) {
        TempDir dir;
        const auto a = put(dir, "a.txt", "old a");
        const auto b = put(dir, "b.txt", "old b");
        bool saved = false;
        const auto ran = stopped_at_call(
            call,
            [&] {
                FileBatch batch;
                [[maybe_unused]] const auto one =
                    batch.stage(a, ByteSource{.bytes = "new a"}, {}, stamp_of(a));
                [[maybe_unused]] const auto two =
                    batch.stage(b, ByteSource{.bytes = "new b"}, {}, stamp_of(b));
                save(b, "changed", true);
                [[maybe_unused]] const auto written = batch.commit();
            },
            [&](pid_t) {
                if (slurp(dir, "a.txt") == "new a") {
                    save(a, "mine", false);
                    saved = true;
                }
            });
        if (ran == Ran::untraceable) {
            SKIP("a child process cannot be traced here");
        }
        ends = ran == Ran::to_its_end ? ends + 1 : 0;
        INFO("at call " << call);
        REQUIRE(slurp(dir, "a.txt") == (saved ? "mine" : "old a"));
        if (ran == Ran::to_its_end) {
            CHECK(slurp(dir, "b.txt") == "changed");
            CHECK(names_in(dir.path()).size() == 2);
        }
    }
}

TEST_CASE("FileBatch: a sweep deletes the file the batch made, not another of that name",
          "[tools][mmap]") {
    TempDir dir;
    const TempDir scratch;
    const auto other = put(dir, ".a.txt.lol-0123abcd", "it was there before");
    const auto made = put(dir, ".b.txt.lol-0123abcd", "half");
    const auto journal = put(scratch, "batch/.batch.lol-00000000.journal", "");
    const auto id = [](const std::filesystem::path& p) {
        struct stat st{};
        REQUIRE(::stat(p.c_str(), &st) == 0);
        return std::format("{}:{}", st.st_dev, st.st_ino) + '\0';
    };
    const std::string none(2, '\0'); // a temp file: the backup of nothing
    std::ofstream(journal) << id(journal) << id(journal) << other.string() << '\0' << none
                           << id(made) << made.string() << '\0' << none;
    FileBatch::sweep(FileBatch::journals(scratch.path()));
    CHECK(std::filesystem::exists(other));
    CHECK_FALSE(std::filesystem::exists(made));
    CHECK_FALSE(std::filesystem::exists(journal));
}

TEST_CASE("replace_one: a file whose mode shuts its owner out is replaced and synced",
          "[tools][mmap]") {
    if (::geteuid() == 0) {
        SKIP("root opens every file");
    }
    TempDir dir;
    const auto p = put(dir, "a.txt", "old");
    REQUIRE(::chmod(p.c_str(), 0) == 0);
    const auto done = replace_one({}, p, ByteSource{.bytes = "new"}, {}, stamp_of(p));
    INFO((done ? std::string() : done.error()));
    CHECK(done);
    REQUIRE(::chmod(p.c_str(), 0600) == 0);
    CHECK(slurp(dir, "a.txt") == "new");
}

TEST_CASE("FileBatch: what a killed batch left beside the files is swept", "[tools][mmap]") {
    // FT17: a kill -9 while a codemod staged left one hidden temp file per file, for good.
    TempDir dir;
    const TempDir scratch;
    const auto a = put(dir, "a.txt", "A");
    const auto b = put(dir, "sub/b.txt", "B");
    const auto journals = FileBatch::journals(scratch.path());
    in_a_killed_process([&] {
        FileBatch batch(journals);
        if (batch.stage(a, ByteSource{.bytes = "A2"}, {}, stamp_of(a)) &&
            batch.stage(b, ByteSource{.bytes = "B2"}, {}, stamp_of(b))) {
            die_as_killed();
        }
    });
    REQUIRE(names_in(dir.path()).size() == 3); // the kill left the temp files
    REQUIRE(names_in(journals).size() == 1);
    FileBatch::sweep(journals);
    CHECK(names_in(dir.path()) == std::vector<std::string>{"a.txt", "sub"});
    CHECK(names_in(dir / "sub") == std::vector<std::string>{"b.txt"});
    CHECK(slurp(dir, "a.txt") == "A");
    CHECK(slurp(dir, "sub/b.txt") == "B");
    CHECK(names_in(journals).empty());
}

TEST_CASE("FileBatch: the next batch sweeps what a killed one left", "[tools][mmap]") {
    TempDir dir;
    const TempDir scratch;
    const auto a = put(dir, "a.txt", "A");
    const auto journals = FileBatch::journals(scratch.path());
    in_a_killed_process([&] {
        FileBatch batch(journals);
        if (batch.stage(a, ByteSource{.bytes = "A2"}, {}, stamp_of(a))) {
            die_as_killed();
        }
    });
    REQUIRE(names_in(dir.path()).size() == 2);
    REQUIRE(replace_one(journals, a, ByteSource{.bytes = "A3"}, {}, stamp_of(a)));
    CHECK(names_in(dir.path()) == std::vector<std::string>{"a.txt"});
    CHECK(slurp(dir, "a.txt") == "A3");
    CHECK(names_in(journals).empty()); // its own journal too
}

TEST_CASE("FileBatch: a batch still at work keeps its files through a sweep", "[tools][mmap]") {
    TempDir dir;
    const TempDir scratch;
    const auto a = put(dir, "a.txt", "A");
    const auto journals = FileBatch::journals(scratch.path());
    FileBatch batch(journals);
    REQUIRE(batch.stage(a, ByteSource{.bytes = "A2"}, {}, stamp_of(a)));
    FileBatch::sweep(journals);
    REQUIRE(batch.commit());
    CHECK(slurp(dir, "a.txt") == "A2");
}

TEST_CASE("FileBatch: a journal that came with a checkout has nothing deleted", "[tools][mmap]") {
    // The scratch dir lies in the checkout, and a file there has whatever its author wrote.
    TempDir dir;
    const TempDir scratch;
    const auto temp = put(dir, ".a.txt.lol-0123abcd", "another lol is at work on it");
    const auto journal = put(scratch, "batch/.batch.lol-00000000.journal", temp.string() + '\0');
    FileBatch::sweep(FileBatch::journals(scratch.path()));
    CHECK(std::filesystem::exists(temp));
    CHECK(std::filesystem::exists(journal));
    // Nor has one with the right inode number alone: another file system may give it out too.
    struct stat st{};
    REQUIRE(::stat(journal.c_str(), &st) == 0);
    std::ofstream(journal) << st.st_ino << '\0' << temp.string() << '\0';
    FileBatch::sweep(FileBatch::journals(scratch.path()));
    CHECK(std::filesystem::exists(temp));
    // Nor has a copy of a real one: it names its own device and inode.
    const auto journals = FileBatch::journals(dir / "other");
    in_a_killed_process([&] {
        FileBatch batch(journals);
        const auto a = dir / "a.txt";
        if (batch.stage(a, ByteSource{.bytes = "A"}, {}, stamp_of(a))) {
            die_as_killed();
        }
    });
    const auto left = names_in(dir.path()).size();
    std::filesystem::copy(journals, scratch / "batch", std::filesystem::copy_options::recursive);
    FileBatch::sweep(FileBatch::journals(scratch.path()));
    CHECK(names_in(dir.path()).size() == left);
    FileBatch::sweep(journals);
    CHECK(names_in(dir.path()).size() == left - 1);
}

TEST_CASE("FileBatch: many files are synced as one and all go in, nothing left beside them",
          "[tools][mmap]") {
    TempDir dir;
    const TempDir scratch;
    FileBatch batch(FileBatch::journals(scratch.path()));
    std::vector<std::filesystem::path> files;
    for (int i = 0; i < 40; ++i) {
        files.push_back(put(dir, std::format("d{:02}/f.txt", i), "old"));
        REQUIRE(batch.stage(files.back(), ByteSource{.bytes = "new"}, {}, stamp_of(files.back())));
    }
    const auto written = batch.commit();
    REQUIRE(written);
    REQUIRE(written->size() == 40);
    CHECK(written->back().path == files.back());
    CHECK(written->back().stamp == stamp_of(files.back()));
    for (const auto& f : files) {
        CHECK(names_in(f.parent_path()) == std::vector<std::string>{"f.txt"});
    }
    CHECK(slurp(dir, "d00/f.txt") == "new");
    CHECK(slurp(dir, "d39/f.txt") == "new");
}

TEST_CASE("read: a 200 MB file pages with peak RSS under 25 MiB plus a page",
          "[tools][mmap][slow]") {
    ToolHarness h;
    const auto p = h.dir / "huge.log";
    {
        std::ofstream out(p, std::ios::binary);
        for (std::size_t i = 0; i < 3'200'000; i += 10'000) {
            out << numbered_lines(i, 10'000); // 64 B lines: 204.8 MB
        }
    }
    REQUIRE(std::filesystem::file_size(p) == 204'800'000);
    lol::test::peak_from_now();
    const auto before = lol::test::resident_kb(::getpid());
    const auto r = h.call(read_tool(), {{"path", p.string()}, {"offset", 2'500'001}, {"limit", 3}});
    const auto peak = lol::test::peak_resident_kb();
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content.starts_with("2500001: 2500000xxx"));
    CHECK(r.content.find("continue with offset=2500004") != std::string::npos);
    const auto page_kib = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE)) / 1024;
    CHECK(peak - before < 25UZ * 1024 + page_kib);
    // Paged again from the cached index: the last line, and the file counted whole.
    const auto last = h.call(read_tool(), {{"path", p.string()}, {"offset", 3'200'000}});
    CHECK(last.content == "3200000: 3199999" + std::string(63 - 7, 'x'));
    const auto past = h.call(read_tool(), {{"path", p.string()}, {"offset", 3'200'001}});
    CHECK(past.content == "(offset 3200001 is past the end: the file has 3200000 lines)");
    CHECK(h.agent.files.seen(p));
}

TEST_CASE("mmap: line_of jumps to its checkpoint, right on and around the stride",
          "[tools][mmap]") {
    TempDir dir;
    const auto p = put(dir, "a.txt", numbered_lines(1, 3000)); // 64-byte lines
    auto m = MappedFile::open(p);
    REQUIRE(m);
    auto index = line_index(*m);
    REQUIRE(index);
    for (const std::uint64_t line : {1UZ, 2UZ, 1024UZ, 1025UZ, 1026UZ, 2049UZ, 3000UZ}) {
        const auto start = (line - 1) * 64;
        CHECK(line_of(*m, **index, start) == line);
        CHECK(line_of(*m, **index, start + 63) == line); // its newline
    }
}

TEST_CASE("mmap: the index cache, writer registry and fault guard under parallel agents",
          "[tools][mmap][concurrency]") {
    TempDir dir;
    const auto text = numbered_lines(0, 40'000); // 2.5 MB, mapped
    std::vector<std::filesystem::path> files;
    for (int i = 0; i < 3; ++i) {
        files.push_back(put(dir, std::format("f{}.txt", i), text));
    }
    const auto doomed = put(dir, "doomed.txt", text);
    std::atomic<int> wrong{0};
    {
        std::vector<std::jthread> agents;
        for (int t = 0; t < 6; ++t) {
            agents.emplace_back([&, t] {
                for (int round = 0; round < 20; ++round) {
                    const auto& p = files[static_cast<std::size_t>((t + round) % 3)];
                    auto m = MappedFile::open(p);
                    if (!m) {
                        ++wrong;
                        continue;
                    }
                    auto index = line_index(*m);
                    if (!index || (*index)->lines != 40'000 || (*index)->hash != hash_bytes(text)) {
                        ++wrong;
                    }
                    if (auto st = stamp_of(p)) {
                        note_writer(p, std::format("agent-{}", t), *st);
                        (void)writer_of(p, *st);
                    }
                }
            });
        }
        // One thread truncates a file others are scanning: each scan errors or succeeds, none dies.
        agents.emplace_back([&] {
            auto m = MappedFile::open(doomed);
            if (::truncate(doomed.c_str(), 0) != 0) {
                return;
            }
            if (m && line_index(*m)) {
                ++wrong;
            }
        });
    }
    CHECK(wrong == 0);
}

TEST_CASE("read and edit paths run their disk work on a blocking pool and record on the caller",
          "[tools][mmap][concurrency]") {
    ToolHarness h;
    boost::asio::thread_pool pool(3);
    h.services.blocking = pool.get_executor();
    const auto big = put(h.dir, "big.txt", numbered_lines(1, 40'000));
    const auto r = h.call(read_tool(), {{"path", big.string()}, {"offset", 30'000}, {"limit", 2}});
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content.starts_with("30000: 030000xxx"));
    CHECK(h.agent.files.seen(big));
    // 20 files: a multi-file edit holds two locks a file, and TSan tracks at most 64 held at once.
    for (int i = 0; i < 20; ++i) {
        put(h.dir, std::format("src/f{}.txt", i), "alpha beta\n");
    }
    boost::json::object args{
        {"paths", "src/*.txt"},
        {"edits", boost::json::array{boost::json::object{{"old", "alpha"}, {"new", "gamma"}}}}};
    const auto e = h.call(edit_tool(), args);
    REQUIRE_FALSE(e.is_error);
    CHECK(e.content.starts_with("ok: 20 replacements in 20 files"));
    CHECK(h.agent.files.seen(h.dir / "src/f7.txt"));
    pool.join();
}

TEST_CASE("mmap: head_of keeps the first line ending when the head holds no newline",
          "[tools][mmap]") {
    TempDir dir;
    const auto crlf = put(dir, "crlf.txt", std::string(100'000, 'a') + "\r\nb\r\n");
    const auto lf = put(dir, "lf.txt", std::string(100'000, 'a') + "\nb\n");
    const auto none = put(dir, "none.txt", std::string(100'000, 'a'));
    auto m = MappedFile::open(crlf);
    REQUIRE(m);
    CHECK(head_of(*m, 1024) == std::string(1024, 'a') + "\r\n");
    m = MappedFile::open(lf);
    REQUIRE(m);
    CHECK(head_of(*m, 1024) == std::string(1024, 'a') + "\n");
    m = MappedFile::open(none);
    REQUIRE(m);
    CHECK(head_of(*m, 1024) == std::string(1024, 'a'));
}

TEST_CASE("edit and write wait for a path lock on the pool, never on the agent's strand",
          "[tools][mmap][concurrency]") {
    ToolHarness h;
    boost::asio::thread_pool pool(2);
    h.services.blocking = pool.get_executor();
    const auto p = put(h.dir, "a.txt", "alpha\n");
    REQUIRE_FALSE(h.call(read_tool(), {{"path", p.string()}}).is_error);
    // A long codemod holds the file's lock on the pool, as replace mode does.
    std::promise<void> release;
    std::promise<void> holding;
    boost::asio::post(pool, [&] {
        const auto held = h.locks.lock(p);
        holding.set_value();
        release.get_future().wait();
    });
    holding.get_future().wait();
    auto ctx = h.ctx();
    // Named: the tool's coroutine keeps a reference to its arguments.
    const boost::json::object args{
        {"path", p.string()},
        {"edits", boost::json::array{boost::json::object{{"old", "alpha"}, {"new", "beta"}}}}};
    auto edit = boost::asio::co_spawn(h.io, edit_tool().run(args, ctx), boost::asio::use_future);
    // While the edit waits for the lock, the io_context still runs the agent's other work.
    bool other_ran = false;
    boost::asio::post(h.io, [&] { other_ran = true; });
    CHECK(lol::test::run_until(h.io, [&] { return other_ran; }));
    CHECK(edit.wait_for(std::chrono::seconds(0)) != std::future_status::ready);
    release.set_value();
    CHECK(lol::test::run_until(
        h.io, [&] { return edit.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }));
    const auto r = edit.get();
    CHECK_FALSE(r.is_error);
    CHECK(slurp(h.dir, "a.txt") == "beta\n");
    CHECK(h.agent.files.check_fresh(p).has_value()); // recorded back on the caller's side
    pool.join();
}

TEST_CASE("note_disk_changes scans on the pool and reports on the caller",
          "[tools][state][concurrency]") {
    ToolHarness h;
    boost::asio::thread_pool pool(2);
    const auto p = put(h.dir, "a.txt", "one\n");
    h.agent.files.record(p, "one\n", FileOp::read);
    put(h.dir, "a.txt", "two!\n");
    lol::test::run(h.io, note_disk_changes(h.agent, pool.get_executor()));
    const auto said = h.agent.reminders->drain();
    REQUIRE(said.size() == 1);
    CHECK(said[0].find("changed on disk since you read it") != std::string::npos);
    pool.join();
}

TEST_CASE("a scan's findings about a path recorded again since its probe are dropped",
          "[tools][state]") {
    TempDir dir;
    FileState files;
    const auto p = put(dir, "a.txt", "one\n");
    files.record(p, "one\n", FileOp::read);
    const auto probes = files.probes();
    put(dir, "a.txt", "two!\n");
    const auto found = scan_disk(probes, std::stop_token{});
    REQUIRE(found.size() == 1);
    files.record(p, "two!\n", FileOp::write); // this agent wrote it meanwhile
    CHECK(files.absorb(found).empty());
}

TEST_CASE("mmap: the cached line index is rebuilt after an in-place rewrite that keeps size and "
          "mtime",
          "[tools][mmap]") {
    const TempDir dir;
    const auto p = put(dir, "big.txt", numbered_lines(0, 40'000)); // mapped, indexed, cached
    const std::array<timespec, 2> old{timespec{.tv_sec = 1'700'000'000, .tv_nsec = 0},
                                      timespec{.tv_sec = 1'700'000'000, .tv_nsec = 0}};
    REQUIRE(::utimensat(AT_FDCWD, p.c_str(), old.data(), 0) == 0);
    const auto before = digest_file(p);
    REQUIRE(before);
    {
        std::fstream f(p, std::ios::in | std::ios::out | std::ios::binary);
        f.seekp(0);
        f << "XXXXXX"; // same size, other bytes
    }
    REQUIRE(::utimensat(AT_FDCWD, p.c_str(), old.data(), 0) == 0);
    const auto after = digest_file(p);
    REQUIRE(after);
    CHECK(after->hash != before->hash);
}

TEST_CASE("a write or edit cancelled while it waits for a path lock changes nothing",
          "[tools][mmap][concurrency]") {
    struct Call {
        const char* name;
        Tool tool;
        boost::json::object args;
    };

    ToolHarness h;
    const auto p = put(h.dir, "a.txt", "alpha\n");
    const std::array<Call, 3> calls{
        Call{.name = "write",
             .tool = write_tool(),
             .args = {{"path", p.string()}, {"content", "overwritten\n"}}},
        Call{
            .name = "edit",
            .tool = edit_tool(),
            .args = {{"path", p.string()},
                     {"edits",
                      boost::json::array{boost::json::object{{"old", "alpha"}, {"new", "beta"}}}}}},
        Call{.name = "edit paths",
             .tool = edit_tool(),
             .args = {
                 {"paths", "*.txt"},
                 {"edits",
                  boost::json::array{boost::json::object{{"old", "alpha"}, {"new", "beta"}}}}}}};
    for (const auto& call : calls) {
        INFO(call.name);
        boost::asio::thread_pool pool(2);
        h.services.blocking = pool.get_executor();
        REQUIRE_FALSE(h.call(read_tool(), {{"path", p.string()}}).is_error);
        std::promise<void> release;
        std::promise<void> holding;
        boost::asio::post(pool, [&] {
            const auto held = h.locks.lock(p);
            holding.set_value();
            release.get_future().wait();
        });
        holding.get_future().wait();
        auto ctx = h.ctx();
        boost::asio::cancellation_signal esc;
        auto run = boost::asio::co_spawn(
            h.io,
            call.tool.run(call.args, ctx),
            boost::asio::bind_cancellation_slot(esc.slot(), boost::asio::use_future));
        // Parked on the held lock (on a pool thread) before the Esc: deterministic.
        REQUIRE(lol::test::run_until(h.io, [&] { return h.locks.waiting() == 1; }));
        // The Esc, on the agent's thread as a real one comes; the lock frees in the same handler,
        // before the cancelled coroutine runs again: the pool job must know already.
        bool esc_sent = false;
        boost::asio::post(h.io, [&] {
            esc.emit(boost::asio::cancellation_type::terminal);
            release.set_value();
            esc_sent = true;
        });
        REQUIRE(lol::test::run_until(h.io, [&] {
            return run.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        }));
        CHECK(esc_sent);
        const auto r = run.get();
        INFO(r.content);
        CHECK(r.is_error);
        CHECK(r.content.find("cancelled") != std::string::npos);
        CHECK(slurp(h.dir, "a.txt") == "alpha\n");
        pool.join();
        h.services.blocking = {};
    }
}
