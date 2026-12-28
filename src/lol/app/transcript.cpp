#include "lol/app/transcript.hpp"

#include "lol/app/redact.hpp"
#include "lol/app/stored_history.hpp"
#include "lol/os/fd.hpp"
#include "lol/provider/message.hpp"
#include "lol/simd/utf8.hpp"
#include "lol/tools/fs.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <boost/json/serialize.hpp>
#include <boost/json/value.hpp>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <format>
#include <functional>
#include <optional>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>

namespace lol::app {

namespace json = boost::json;

namespace {

constexpr std::string_view kEntry = "=== ";
constexpr std::size_t kLongArg = 200;

// The first line of a file with room for `cap` bytes.
std::string about(std::size_t cap) {
    return std::format("What summaries of this conversation replaced, word for word, oldest first; "
                       "the newest {} MiB of it. `=== ` starts a message, `> ` a call, `< ` what "
                       "that call brought.\n\n",
                       cap >> 20U);
}

// Moves the long strings and those of several lines out of a call's arguments to `below`, each
// under its name: the call stays one line, and grep finds a line of code as it was written, not as
// JSON escapes it.
void take_long(json::value& v, std::string_view name, std::string& below) {
    if (const auto* string = v.if_string()) {
        const std::string_view text{*string};
        if (text.contains('\n') || text.size() > kLongArg) {
            below += std::format("{}:\n{}\n", name, text);
            v = "(below)";
        }
    } else if (auto* list = v.if_array()) {
        for (auto& item : *list) {
            take_long(item, name, below);
        }
    } else if (auto* object = v.if_object()) {
        for (auto& item : *object) {
            take_long(item.value(), item.key(), below);
        }
    }
}

std::string on_one_line(const provider::ToolCall& call, std::string& below) {
    if (!call.raw_args.empty()) { // no JSON object: as the model sent it
        below = call.raw_args + "\n";
        return call.name;
    }
    json::value args = call.args;
    take_long(args, {}, below);
    return std::format("{} {}", call.name, json::serialize(args));
}

// Messages as text: `=== 12 2026-12-28 14:03 user`, then what it says.
class Pages {
public:
    // `text` with `messages` in it stands in the file already.
    explicit Pages(std::string text = {}, std::size_t messages = 0)
        : text_(std::move(text)), messages_(messages) {}

    // `at`: when it was said, with a space behind it; empty: not known.
    void add(const provider::Message& message, std::string_view at = {}) {
        std::string body;
        for (const auto& part : message.parts) {
            if (const auto* said = std::get_if<provider::Text>(&part)) {
                body += said->text + "\n";
            } else if (const auto* call = std::get_if<provider::ToolCall>(&part)) {
                std::string below;
                auto line = on_one_line(*call, below);
                body += std::format("> {}\n{}", line, below);
                calls_.insert_or_assign(call->id, std::move(line));
            } else if (const auto* result = std::get_if<provider::ToolResult>(&part)) {
                const auto of = calls_.find(result->call_id);
                body += std::format("< {}{}\n{}\n",
                                    of == calls_.end() ? "a call further up" : of->second,
                                    result->is_error ? " (failed)" : "",
                                    result->content);
            }
        }
        if (body.empty()) {
            return;
        }
        // One NUL, or a byte that is no UTF-8, and grep says "binary file matches" for every line.
        std::ranges::replace(body, '\0', ' ');
        text_ += std::format("{}{} {}{}\n{}\n",
                             kEntry,
                             ++messages_,
                             at,
                             provider::to_string(message.role),
                             simd::valid_utf8(std::move(body)));
    }

    // The oldest messages go until the rest fits; of a single one larger than that, its beginning.
    void cut_to(std::size_t cap) {
        if (text_.size() <= cap) {
            return;
        }
        const auto from = text_.size() - cap;
        const auto next = text_.find(std::format("\n{}", kEntry), from);
        text_.erase(0, next == std::string::npos ? from : next + 1);
    }

    // As a file of at most `cap` bytes.
    [[nodiscard]] std::string file(std::size_t cap) && {
        const auto head = about(cap);
        cut_to(cap - head.size());
        text_.insert(0, head);
        return std::move(text_);
    }

    [[nodiscard]] std::size_t size() const { return text_.size(); }

    [[nodiscard]] std::size_t messages() const { return messages_; }

private:
    std::string text_;
    std::size_t messages_;
    std::unordered_map<std::string, std::string> calls_; // id → its line; a later one takes an id
};

// Knows the messages it was shown, whatever their usage and thinking say now: a compaction drops
// both from what it keeps, so those are not the same bytes in lol.db.
class Shown {
public:
    // Was all that it says shown before? A result is its call's: an elision changes its text.
    [[nodiscard]] bool before(const provider::Message& message) {
        bool known = true;
        for (const auto& part : message.parts) {
            if (const auto* said = std::get_if<provider::Text>(&part)) {
                known = !is_new(provider::to_string(message.role), said->text) && known;
            } else if (const auto* call = std::get_if<provider::ToolCall>(&part)) {
                known = !is_new(call->id, call->name + json::serialize(call->args)) && known;
            } else if (std::holds_alternative<provider::ToolResult>(part)) {
                known = last_known_ && known;
            }
        }
        last_known_ = known;
        return known;
    }

private:
    [[nodiscard]] bool is_new(std::string_view what, std::string_view text) {
        constexpr std::hash<std::string_view> kHash{};
        return seen_.insert(kHash(text) ^ (kHash(what) * 31)).second;
    }

    std::unordered_set<std::size_t> seen_;
    bool last_known_ = false;
};

std::string file_name(std::string_view agent) {
    std::string out;
    for (const char c : agent.substr(0, 60)) {
        out += std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' ? c : '_';
    }
    return out;
}

// Takes the place of whatever is at `path`. An agent may have linked a file of the user's there, or
// at any name beside it: the text goes to a new file, made there and nowhere a link leads, and the
// rename puts that in the link's place. Returns which file it is, by its descriptor: whatever an
// agent puts at `path` from then on is another one.
std::expected<tools::FileStamp, std::string> put(const std::filesystem::path& path,
                                                 std::string_view text) {
    const auto failed = [&path](int error) {
        return std::unexpected(
            std::format("{}: {}", path.string(), std::generic_category().message(error)));
    };
    std::filesystem::path beside;
    os::Fd fd;
    for (int n = 1; !fd && n < 100; ++n) {
        beside = path.parent_path() / std::format(".new-{}.txt", n);
        fd = os::Fd{
            ::open(beside.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600)};
        if (!fd && errno != EEXIST) {
            break;
        }
    }
    if (!fd) {
        return failed(errno);
    }
    struct stat made{};
    int error = ::fstat(fd.get(), &made) == 0 ? 0 : errno;
    while (error == 0 && !text.empty()) {
        const auto n = ::write(fd.get(), text.data(), text.size());
        if (n >= 0) {
            text.remove_prefix(static_cast<std::size_t>(n));
        } else if (errno != EINTR) {
            error = errno;
        }
    }
    if (error == 0 && ::rename(beside.c_str(), path.c_str()) != 0) {
        error = errno;
    }
    if (error != 0) {
        std::error_code gone; // else it goes with the scratchpad
        std::filesystem::remove(beside, gone);
        return failed(error);
    }
    return tools::FileStamp{.dev = static_cast<std::uint64_t>(made.st_dev), .ino = made.st_ino};
}

// What `path` has, when it is still the file that was `written` there. Empty when it is gone or
// another one, linked there or moved: what that says was never replaced by a summary.
std::string text_at(const std::filesystem::path& path, const tools::FileStamp& written) {
    const auto file = tools::MappedFile::open(path);
    if (!file || file->stamp().dev != written.dev || file->stamp().ino != written.ino) {
        return {};
    }
    return file->copy(0, file->size()).value_or("");
}

} // namespace

std::expected<void, std::string> Transcript::write(std::vector<store::StoredMessage> rows,
                                                   const config::Scrubber& scrubber) {
    Pages pages;
    Shown shown;
    // A compaction stores the history that it leaves in one go, numbered from 1 again: the summary,
    // then what it kept, which stands further up already. What came later was stored later.
    std::int64_t last = 0;
    std::optional<store::TimePoint> rewritten;
    for (auto& row : rows) {
        if (row.seq <= last) {
            rewritten = row.created_at;
        }
        last = row.seq;
        // Let go of as it is read: all of them together are megabytes.
        auto message = provider::parse_message(std::exchange(row.content_json, {}));
        if (!message) {
            message = provider::Message{
                .parts = {provider::Text{std::format("[a message that could not be read back: {}]",
                                                     message.error().message)}}};
        }
        const auto said = stored_form(*message, scrubber); // a key may be known only now
        if (shown.before(said) && rewritten == row.created_at) {
            continue;
        }
        pages.add(
            said,
            std::format("{:%F %H:%MZ} ", std::chrono::floor<std::chrono::minutes>(row.created_at)));
        if (pages.size() > kMainBytes / 4 * 5) {
            pages.cut_to(kMainBytes);
        }
    }
    const auto file = std::move(pages).file(kMainBytes);
    const std::scoped_lock lock(mutex_);
    return put(scratchpad_ / "history.txt", file).transform([](const tools::FileStamp&) {});
}

std::expected<std::string, std::string> Transcript::add(std::string_view agent,
                                                        const provider::Messages& replaced,
                                                        const config::Scrubber& scrubber) {
    const std::scoped_lock lock(mutex_);
    const auto known = std::ranges::find(agents_, agent, &Agent::name);
    const bool there = known != agents_.end();
    if (replaced.empty()) {
        return there ? std::format("{} in your scratchpad", known->file) : std::string{};
    }
    auto mine = there ? *known
                      : Agent{.name = std::string{agent},
                              .file = std::format("history-{}-{}.txt", ++files_, file_name(agent))};
    const auto path = scratchpad_ / mine.file;
    // A key that lol learned since is masked in what the file has, too.
    auto before = there ? scrub_text(scrubber, text_at(path, mine.written)) : std::string{};
    if (const auto head = about(kAgentBytes); before.starts_with(head)) {
        before.erase(0, head.size());
    }
    Pages pages(std::move(before), mine.messages);
    for (const auto& message : replaced) {
        pages.add(stored_form(message, scrubber));
    }
    mine.messages = pages.messages();
    auto written = put(path, std::move(pages).file(kAgentBytes));
    if (!written) {
        return std::unexpected(std::move(written.error()));
    }
    mine.written = *written;
    auto named = std::format("{} in your scratchpad", mine.file);
    if (there) {
        agents_.erase(known);
    }
    agents_.push_back(std::move(mine));
    if (agents_.size() > kAgentFiles) {
        std::error_code gone; // else it goes with the scratchpad
        std::filesystem::remove(scratchpad_ / agents_.front().file, gone);
        agents_.erase(agents_.begin());
    }
    return named;
}

} // namespace lol::app
