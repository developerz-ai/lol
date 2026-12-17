#include "lol/tools/state.hpp"

#include "lol/tools/fs.hpp"

#include <algorithm>
#include <format>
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
        self->expected_.emplace(number, ends);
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
    const std::scoped_lock lock(mutex_);
    return static_cast<std::size_t>(
        std::count_if(expected_.lower_bound(since), expected_.end(), [work](const auto& held) {
            return work == Work::any || held.second;
        }));
}

std::string Reminders::drain_block() {
    std::string out;
    for (const auto& r : drain()) {
        out += std::format("\n<lol-reminder>{}</lol-reminder>", r);
    }
    return out;
}

std::uint64_t hash_bytes(std::string_view bytes) noexcept {
    std::uint64_t h = 14695981039346656037ULL;
    for (const char c : bytes) {
        h ^= static_cast<unsigned char>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

void FileState::record(const std::filesystem::path& path, std::string_view content, FileOp op) {
    entries_[path] = Entry{.hash = hash_bytes(content), .seq = ++seq_, .op = op};
    if (entries_.size() > kMaxEntries) {
        const auto oldest =
            std::ranges::min_element(entries_, {}, [](const auto& kv) { return kv.second.seq; });
        entries_.erase(oldest);
    }
}

bool FileState::seen(const std::filesystem::path& path) const {
    return entries_.contains(path);
}

std::expected<void, std::string> FileState::check_fresh(const std::filesystem::path& path) const {
    const auto it = entries_.find(path);
    if (it == entries_.end()) {
        return std::unexpected(std::format("{}: read it first", path.string()));
    }
    auto now = read_file(path, kMaxReadBytes);
    if (!now) {
        return std::unexpected(now.error());
    }
    return check_fresh(path, *now);
}

std::expected<void, std::string> FileState::check_fresh(const std::filesystem::path& path,
                                                        std::string_view content) const {
    const auto it = entries_.find(path);
    if (it == entries_.end()) {
        return std::unexpected(std::format("{}: read it first", path.string()));
    }
    if (hash_bytes(content) != it->second.hash) {
        return std::unexpected(std::format(
            "{} changed on disk since you {} it (by the user, another agent or a command); "
            "read it again",
            path.string(),
            it->second.op == FileOp::read ? "read" : "wrote"));
    }
    return {};
}

namespace {

std::string_view mark(TodoStatus s) {
    switch (s) {
    case TodoStatus::pending:
        return "[ ]";
    case TodoStatus::in_progress:
        return "[~]";
    case TodoStatus::done:
        return "[x]";
    }
    return "[ ]";
}

} // namespace

std::string render_todo(const std::vector<TodoItem>& items) {
    std::string out;
    for (const auto& i : items) {
        out += std::format("{} {}\n", mark(i.status), i.text);
    }
    return out;
}

} // namespace lol::tools
