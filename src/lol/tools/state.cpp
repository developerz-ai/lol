#include "lol/tools/state.hpp"

#include "lol/tools/fs.hpp"
#include "lol/tools/workers.hpp"

#include <algorithm>
#include <bit>
#include <compare>
#include <cstring>
#include <format>
#include <iterator>
#include <map>
#include <unordered_set>
#include <utility>

namespace lol::tools {

void Reminders::push(std::string text) {
    std::function<void()> waker;
    {
        const std::scoped_lock lock(mutex_);
        pending_.push_back(std::move(text));
        waker = waker_;
    }
    if (waker) {
        waker();
    }
}

std::vector<std::string> Reminders::drain() {
    const std::scoped_lock lock(mutex_);
    return std::exchange(pending_, {});
}

bool Reminders::empty() const {
    const std::scoped_lock lock(mutex_);
    return pending_.empty();
}

void Reminders::on_push(std::function<void()> waker) {
    const std::scoped_lock lock(mutex_);
    waker_ = std::move(waker);
}

std::shared_ptr<void> Reminders::expect(std::shared_ptr<Reminders> self, bool ends) {
    return hold(std::move(self), {.work = ends ? Work::that_ends : Work::any});
}

std::shared_ptr<void> Reminders::expect_merged(std::shared_ptr<Reminders> self, Merged merged) {
    auto held = hold(self, {.work = Work::merged, .merged = std::move(merged)});
    std::function<void()> waker;
    {
        const std::scoped_lock lock(self->mutex_);
        waker = self->waker_;
    }
    if (waker) { // whoever waits already has to know when this one is over
        waker();
    }
    return held;
}

std::shared_ptr<void> Reminders::hold(std::shared_ptr<Reminders> self, Expected why) {
    struct Held {
        std::shared_ptr<Reminders> owner;
        std::uint64_t number;

        Held(std::shared_ptr<Reminders> o, std::uint64_t n) : owner(std::move(o)), number(n) {}

        Held(const Held&) = delete;
        Held& operator=(const Held&) = delete;
        Held(Held&&) = delete;
        Held& operator=(Held&&) = delete;

        ~Held() { owner->release(number); }
    };

    std::uint64_t number = 0;
    {
        const std::scoped_lock lock(self->mutex_);
        number = self->next_++;
        if (why.work == Work::merged) {
            self->merges_end_ = self->next_;
        }
        self->expected_.emplace(number, std::move(why));
    }
    return std::make_shared<Held>(std::move(self), number);
}

void Reminders::release(std::uint64_t number) {
    std::function<void()> waker;
    {
        const std::scoped_lock lock(mutex_);
        expected_.erase(number);
        waker = waker_;
    }
    if (waker) {
        waker();
    }
}

std::uint64_t Reminders::mark() const {
    const std::scoped_lock lock(mutex_);
    return next_;
}

std::size_t Reminders::expected(std::uint64_t since, Work work) const {
    const auto now = std::chrono::steady_clock::now();
    const std::scoped_lock lock(mutex_);
    return static_cast<std::size_t>(
        std::count_if(expected_.lower_bound(since), expected_.end(), [work, now](const auto& held) {
            return (work == Work::any || held.second.work == work) &&
                   held.second.merged.until > now;
        }));
}

std::optional<Reminders::Merged> Reminders::merged(std::uint64_t since) const {
    const auto now = std::chrono::steady_clock::now();
    const std::scoped_lock lock(mutex_);
    std::optional<Merged> newest;
    for (auto it = expected_.lower_bound(since); it != expected_.end(); ++it) {
        if (it->second.work == Work::merged && it->second.merged.until > now) {
            newest = it->second.merged;
        }
    }
    return newest;
}

bool Reminders::had_merged(std::uint64_t since) const {
    const std::scoped_lock lock(mutex_);
    return merges_end_ > since;
}

std::string Reminders::drain_block() {
    std::string out;
    for (const auto& r : drain()) {
        out += std::format("\n<lol-reminder>{}</lol-reminder>", r);
    }
    return out;
}

namespace {

constexpr std::uint64_t kP1 = 0x9E3779B185EBCA87ULL;
constexpr std::uint64_t kP2 = 0xC2B2AE3D27D4EB4FULL;
constexpr std::uint64_t kP3 = 0x165667B19E3779F9ULL;
constexpr std::uint64_t kP4 = 0x85EBCA77C2B2AE63ULL;
constexpr std::uint64_t kP5 = 0x27D4EB2F165667C5ULL;

std::uint64_t load64(const unsigned char* p) noexcept {
    std::uint64_t v = 0;
    std::memcpy(&v, p, sizeof v);
    if constexpr (std::endian::native == std::endian::big) {
        v = std::byteswap(v);
    }
    return v;
}

std::uint32_t load32(const unsigned char* p) noexcept {
    std::uint32_t v = 0;
    std::memcpy(&v, p, sizeof v);
    if constexpr (std::endian::native == std::endian::big) {
        v = std::byteswap(v);
    }
    return v;
}

std::uint64_t round(std::uint64_t acc, std::uint64_t input) noexcept {
    acc += input * kP2;
    return std::rotl(acc, 31) * kP1;
}

std::uint64_t merge(std::uint64_t acc, std::uint64_t v) noexcept {
    acc ^= round(0, v);
    return acc * kP1 + kP4;
}

void stripes(std::uint64_t (&v)[4], const unsigned char* p, std::size_t n) noexcept {
    for (std::size_t i = 0; i + 32 <= n; i += 32) {
        v[0] = round(v[0], load64(p + i));
        v[1] = round(v[1], load64(p + i + 8));
        v[2] = round(v[2], load64(p + i + 16));
        v[3] = round(v[3], load64(p + i + 24));
    }
}

} // namespace

void Hasher::update(std::string_view bytes) noexcept {
    const auto* p = reinterpret_cast<const unsigned char*>(bytes.data());
    std::size_t n = bytes.size();
    total_ += n;
    if (buffered_ + n < 32) {
        std::memcpy(buf_ + buffered_, p, n);
        buffered_ += n;
        return;
    }
    if (buffered_ != 0) {
        const auto fill = 32 - buffered_;
        std::memcpy(buf_ + buffered_, p, fill);
        stripes(v_, buf_, 32);
        p += fill;
        n -= fill;
        buffered_ = 0;
    }
    const auto whole = n / 32 * 32;
    stripes(v_, p, whole);
    std::memcpy(buf_, p + whole, n - whole);
    buffered_ = n - whole;
}

std::uint64_t Hasher::digest() const noexcept {
    std::uint64_t h = 0;
    if (total_ >= 32) {
        h = std::rotl(v_[0], 1) + std::rotl(v_[1], 7) + std::rotl(v_[2], 12) + std::rotl(v_[3], 18);
        for (const auto v : v_) {
            h = merge(h, v);
        }
    } else {
        h = v_[2] + kP5; // v_[2] is the seed until a stripe was taken
    }
    h += total_;
    const unsigned char* p = buf_;
    std::size_t n = buffered_;
    for (; n >= 8; p += 8, n -= 8) {
        h ^= round(0, load64(p));
        h = std::rotl(h, 27) * kP1 + kP4;
    }
    if (n >= 4) {
        h ^= static_cast<std::uint64_t>(load32(p)) * kP1;
        h = std::rotl(h, 23) * kP2 + kP3;
        p += 4;
        n -= 4;
    }
    for (; n > 0; ++p, --n) {
        h ^= *p * kP5;
        h = std::rotl(h, 11) * kP1;
    }
    h ^= h >> 33U;
    h *= kP2;
    h ^= h >> 29U;
    h *= kP3;
    h ^= h >> 32U;
    return h;
}

std::uint64_t hash_bytes(std::string_view bytes) noexcept {
    Hasher h;
    h.update(bytes);
    return h.digest();
}

namespace {

// The last write each lol agent of this process made, by path, newest kept.
struct Writers {
    struct Last {
        std::string agent;
        FileStamp stamp;
    };

    std::mutex mutex;
    Lru<Last> by_path{4096};
};

Writers& writers() {
    static Writers w;
    return w;
}

std::string_view op_word(FileOp op) {
    return op == FileOp::read ? "read" : "wrote";
}

std::string who(const std::optional<std::string>& agent) {
    return agent ? std::format("agent {}", *agent)
                 : std::string("the user, another agent or a command");
}

} // namespace

void note_writer(const std::filesystem::path& path,
                 std::string_view agent,
                 const FileStamp& stamp) {
    auto& w = writers();
    const std::scoped_lock lock(w.mutex);
    w.by_path.put(path.string(), Writers::Last{.agent = std::string(agent), .stamp = stamp});
}

std::optional<std::string> writer_of(const std::filesystem::path& path, const FileStamp& now) {
    auto& w = writers();
    const std::scoped_lock lock(w.mutex);
    const auto* last = w.by_path.find(path.string());
    if (last == nullptr || last->stamp != now) {
        return std::nullopt;
    }
    return last->agent;
}

void record_write(AgentState& agent,
                  const std::filesystem::path& path,
                  const Written& written,
                  std::string_view call) {
    agent.files.record(path, written.hash, written.stamp, FileOp::write, call);
    if (written.stamp) {
        note_writer(path, agent.name, *written.stamp);
    }
}

void record_edit(AgentState& agent,
                 const std::filesystem::path& path,
                 const Written& written,
                 bool whole,
                 std::string_view call) {
    agent.files.record_edit(path, written.hash, written.stamp, whole, call);
    if (written.stamp) {
        note_writer(path, agent.name, *written.stamp);
    }
}

void FileState::record(const std::filesystem::path& path, std::string_view content, FileOp op) {
    record(path, hash_bytes(content), stamp_of(path), op);
}

void FileState::record(const std::filesystem::path& path,
                       std::uint64_t hash,
                       const std::optional<FileStamp>& stamp,
                       FileOp op,
                       std::string_view call) {
    entries_.put(path.string(),
                 Entry{.hash = hash,
                       .op = op,
                       .stamp = stamp,
                       .stamped_at = now_ns(),
                       .calls = {std::string(call)}});
}

void FileState::record_edit(const std::filesystem::path& path,
                            std::uint64_t hash,
                            const std::optional<FileStamp>& stamp,
                            bool whole,
                            std::string_view call) {
    Entry now{
        .hash = hash, .op = FileOp::write, .stamp = stamp, .stamped_at = now_ns(), .whole = false};
    if (auto* before = entries_.find(path.string()); whole && before != nullptr && before->whole) {
        now.whole = true;
        now.calls = std::move(before->calls);
        now.calls.emplace_back(call);
        // What stands in no message any more is not brought back by an edit of it.
        now.outlives = before->outlives == Outlives::did ? Outlives::did : Outlives::no;
    }
    entries_.put(path.string(), std::move(now));
}

void LineSet::add(std::int64_t first, std::int64_t last) {
    // The ranges that it touches become one with it: each ends no earlier than right before it, and
    // starts no later than right behind it.
    const auto from =
        std::ranges::partition_point(ranges_, [&](const auto& r) { return r.second + 1 < first; });
    const auto to = std::partition_point(
        from, ranges_.end(), [&](const auto& r) { return r.first <= last + 1; });
    if (from != to) {
        first = std::min(first, from->first);
        last = std::max(last, std::prev(to)->second);
    }
    ranges_.insert(ranges_.erase(from, to), {first, last});
}

std::int64_t LineSet::first_missing() const {
    return ranges_.empty() || ranges_.front().first > 1 ? 1 : ranges_.front().second + 1;
}

void FileState::record_page(const std::filesystem::path& path,
                            std::uint64_t hash,
                            const std::optional<FileStamp>& stamp,
                            const ShownLines& page,
                            std::string_view call) {
    const auto all_in = [&page](const LineSet& lines) {
        return static_cast<std::uint64_t>(lines.first_missing()) > page.total;
    };
    Entry now{.hash = hash, .op = FileOp::read, .stamp = stamp, .stamped_at = now_ns()};
    now.whole = false;
    if (auto* before = entries_.find(path.string()); before != nullptr && before->hash == hash) {
        now.whole = before->whole;
        now.shown = std::move(before->shown);
        now.cut = before->cut;
        now.calls = std::move(before->calls);
        now.outlives = before->outlives;
    }
    if (all_in(page.lines)) { // whatever showed it before may go
        now.whole = true;
        now.calls = {std::string(call)};
        now.outlives = Outlives::no;
    } else if (!now.whole) {
        for (const auto& [first, last] : page.lines.ranges()) {
            now.shown.add(first, last);
        }
        now.cut = now.cut != 0 ? now.cut : page.cut;
        now.whole = all_in(now.shown);
        now.calls.emplace_back(call);
    }
    if (now.whole) {
        now.shown = {};
    }
    entries_.put(path.string(), std::move(now));
}

void FileState::forget(const std::filesystem::path& path) {
    entries_.erase(path.string());
}

void FileState::forget_shown(std::span<const std::string> calls) {
    std::unordered_set<std::string_view> gone(calls.begin(), calls.end());
    gone.erase(""); // a call without an id is none of them
    const auto went = [&gone](const std::string& call) { return gone.contains(call); };
    for (auto& [path, entry] : entries_) {
        if (entry.outlives == Outlives::once && went(entry.calls.back())) {
            entry.outlives = Outlives::did;
        } else if (entry.outlives == Outlives::did || std::ranges::any_of(entry.calls, went)) {
            entry.whole = false;
            entry.shown = {};
            entry.cut = 0;
            entry.calls.clear();
            entry.outlives = Outlives::no;
        }
    }
}

void FileState::outlive_once(const std::filesystem::path& path) {
    if (auto* entry = entries_.find(path.string()); entry != nullptr && !entry->calls.empty()) {
        entry->outlives = Outlives::once;
    }
}

bool FileState::seen(const std::filesystem::path& path) const {
    return entries_.contains(path.string());
}

std::expected<void, std::string> FileState::check_fresh(const std::filesystem::path& path) const {
    if (!seen(path)) {
        return std::unexpected(std::format("{}: read it first", path.string()));
    }
    auto now = digest_file(path);
    if (!now) {
        return std::unexpected(now.error());
    }
    return check_fresh(path, now->hash);
}

std::expected<void, std::string> FileState::check_fresh(const std::filesystem::path& path,
                                                        std::string_view content) const {
    return check_fresh(path, hash_bytes(content));
}

std::expected<void, std::string> FileState::check_fresh(const std::filesystem::path& path,
                                                        std::uint64_t hash) const {
    const auto seen = seen_as(path);
    if (!seen) {
        return std::unexpected(std::format("{}: read it first", path.string()));
    }
    return fresh(path, *seen, hash);
}

std::optional<FileState::Seen> FileState::seen_as(const std::filesystem::path& path) const {
    const auto* e = entries_.find(path.string());
    if (e == nullptr) {
        return std::nullopt;
    }
    return Seen{.hash = e->hash,
                .op = e->op,
                .whole = e->whole,
                .unseen = e->shown.first_missing(),
                .cut = e->cut};
}

std::expected<void, std::string>
fresh(const std::filesystem::path& path, const FileState::Seen& seen, std::uint64_t hash_now) {
    if (hash_now == seen.hash) {
        return {};
    }
    const auto stamp = stamp_of(path);
    return std::unexpected(std::format("{} changed on disk since you {} it (by {}); read it again",
                                       path.string(),
                                       op_word(seen.op),
                                       who(stamp ? writer_of(path, *stamp) : std::nullopt)));
}

std::vector<FileState::Probe> FileState::probes(std::size_t most) const {
    std::vector<Probe> out;
    out.reserve(std::min(entries_.size(), most));
    for (const auto& [key, e] : entries_) {
        if (out.size() == most) {
            break;
        }
        out.push_back(Probe{.path = key, .stamp = e.stamp, .stamped_at = e.stamped_at});
    }
    return out;
}

std::vector<FileState::Found> scan_disk(std::span<const FileState::Probe> probes,
                                        const std::stop_token& stop) {
    std::vector<FileState::Found> found;
    for (const auto& p : probes) {
        if (stop.stop_requested()) {
            break;
        }
        const auto now = stamp_of(p.path);
        if (!now) {
            found.push_back(FileState::Found{.probe = p, .now = std::nullopt});
            continue;
        }
        if (p.stamp == now && !racy(*now, p.stamped_at)) {
            continue; // stat says nothing moved, and the stamp is old enough to trust
        }
        if (auto digest = digest_file(p.path)) {
            found.push_back(FileState::Found{.probe = p, .now = *digest});
        } // unreadable now: the next read or edit says why
    }
    return found;
}

std::vector<FileState::Change> FileState::absorb(std::span<const Found> found) {
    std::vector<Change> out;
    for (const auto& f : found) {
        auto* e = entries_.find(f.probe.path.string());
        if (e == nullptr || e->stamped_at != f.probe.stamped_at || e->stamp != f.probe.stamp) {
            continue; // forgotten, or recorded again since the probe: newer than this scan
        }
        if (!f.now) {
            // A stamp means it was there when last seen: its going is said once (the stamp is
            // dropped), whatever was said about its content before.
            if (e->stamp) {
                e->stamp.reset();
                out.push_back(
                    Change{.path = f.probe.path, .op = e->op, .deleted = true, .by = std::nullopt});
            }
            continue;
        }
        const Digest& now = *f.now;
        e->stamp = now.stamp;
        e->stamped_at = now_ns();
        if (now.hash == e->hash) {
            e->reported = false; // back to what the agent saw
            continue;
        }
        if (e->reported && now.hash == e->reported_hash) {
            continue;
        }
        e->reported = true;
        e->reported_hash = now.hash;
        out.push_back(Change{.path = f.probe.path,
                             .op = e->op,
                             .deleted = false,
                             .by = writer_of(f.probe.path, now.stamp)});
    }
    return out;
}

std::vector<FileState::Change> FileState::changed_on_disk() {
    const auto snapshot = probes();
    return absorb(scan_disk(snapshot, std::stop_token{}));
}

namespace {

// One reminder per fact: the files that changed the same way, by the same hand, share one. A
// formatter or a checkout that touched 20 files is one fact with 20 paths, not 20 reminders.
void push_changes(AgentState& agent, const std::vector<FileState::Change>& changes) {
    constexpr std::size_t kNamed = 40; // of one fact

    struct Fact {
        bool deleted = false;
        FileOp op = FileOp::read;
        std::string by;

        auto operator<=>(const Fact&) const = default;
    };

    std::map<Fact, std::vector<std::string>> facts;
    for (const auto& c : changes) {
        facts[Fact{.deleted = c.deleted, .op = c.op, .by = who(c.deleted ? std::nullopt : c.by)}]
            .push_back(c.path.string());
    }
    for (const auto& [fact, paths] : facts) {
        const bool one = paths.size() == 1;
        const auto what =
            std::format("{} since you {} {} (by {})",
                        fact.deleted ? (one ? "was deleted" : "were deleted") : "changed on disk",
                        op_word(fact.op),
                        one ? "it" : "them",
                        fact.by);
        const std::string_view next =
            fact.deleted ? ""
                         : ": an edit still lands where its `old` is there exactly once; read "
                           "again for the rest";
        if (one) {
            agent.reminders->push(std::format("{} {}{}", paths.front(), what, next));
            continue;
        }
        std::string list;
        for (std::size_t i = 0; i < paths.size() && i < kNamed; ++i) {
            list += "\n  " + paths[i];
        }
        if (paths.size() > kNamed) {
            list += std::format("\n  … and {} more", paths.size() - kNamed);
        }
        agent.reminders->push(std::format("{} files {}{}{}", paths.size(), what, next, list));
    }
}

} // namespace

void note_disk_changes(AgentState& agent) {
    push_changes(agent, agent.files.changed_on_disk());
}

boost::asio::awaitable<void> note_disk_changes(AgentState& agent,
                                               boost::asio::any_io_executor blocking) {
    auto scan = [probes = agent.files.probes()](const std::stop_token& stop) {
        return scan_disk(probes, stop);
    };
    const auto found = co_await offload(blocking, std::move(scan));
    push_changes(agent, agent.files.absorb(found));
}

} // namespace lol::tools
