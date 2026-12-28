#include "lol/app/transcript.hpp"
#include "lol/config/scrub.hpp"
#include "lol/provider/message.hpp"
#include "lol/store/db.hpp"
#include "lol/store/sessions.hpp"

#include "support/process_state.hpp"
#include "support/store_fakes.hpp"
#include "support/temp_dir.hpp"
#include <sys/resource.h>
#include <sys/stat.h>

#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <filesystem>
#include <format>
#include <iterator>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

using namespace lol;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using app::Transcript;
using provider::Message;
using provider::Role;
using provider::Text;
using provider::ToolCall;
using provider::ToolResult;
using store::test::read_file;

namespace {

constexpr std::string_view kKey = "e2e-not-a-real-key";

const config::Scrubber& scrubber() {
    static const std::vector<std::string> secrets{std::string{kKey}};
    static const config::Scrubber made{secrets};
    return made;
}

Message user(std::string text) {
    return {.role = Role::user, .parts = {Text{std::move(text)}}};
}

Message answer(std::string text) {
    return {.role = Role::assistant, .parts = {Text{std::move(text)}}};
}

Message calls(std::string id, std::string name, boost::json::object args) {
    return {
        .role = Role::assistant,
        .parts = {ToolCall{.id = std::move(id), .name = std::move(name), .args = std::move(args)}},
        .stop = provider::StopReason::tool_use};
}

Message result(std::string id, std::string content, bool is_error = false) {
    return {.role = Role::tool,
            .parts = {ToolResult{
                .call_id = std::move(id), .content = std::move(content), .is_error = is_error}}};
}

std::size_t count(std::string_view text, std::string_view needle) {
    std::size_t n = 0;
    for (auto at = text.find(needle); at != std::string_view::npos;
         at = text.find(needle, at + needle.size())) {
        ++n;
    }
    return n;
}

// The lines that begin a message, without the time: "1 user".
std::vector<std::string> entries(std::string_view text) {
    std::vector<std::string> out;
    for (auto at = text.find("\n=== "); at != std::string_view::npos;
         at = text.find("\n=== ", at + 1)) {
        const auto line = text.substr(at + 5, text.find('\n', at + 1) - at - 5);
        out.push_back(
            std::format("{} {}", line.substr(0, line.find(' ')), line.substr(line.rfind(' ') + 1)));
    }
    return out;
}

// A session in a lol.db, saved to as Session::save_messages does, and its scratchpad.
struct Kept {
    lol::test::TempDir dir;
    store::test::FakeClock clock;
    store::Db db = store::Db::open(dir / "lol.db").value();
    std::int64_t id =
        store::sessions::create(db, {.cwd = "/r", .repo_root = "/r"}, clock.at()).value().id;
    Transcript transcript{dir.path()};

    void save(const std::vector<Message>& messages) {
        clock.advance(1min);
        for (const auto& m : messages) {
            REQUIRE(store::messages::append(
                db,
                id,
                {.role = std::string{provider::to_string(m.role)},
                 .content_json = boost::json::serialize(provider::to_json(m))},
                clock.at()));
        }
    }

    // The history that a compaction leaves takes the place of the one before.
    void replace(const std::vector<Message>& messages) {
        REQUIRE(store::messages::clear(db, id));
        save(messages);
    }

    [[nodiscard]] std::vector<store::StoredMessage> archive() {
        return store::messages::archived(db, id).value();
    }

    // As a compaction finds them.
    [[nodiscard]] std::vector<store::StoredMessage> rows() {
        auto all = archive();
        std::ranges::move(store::messages::list(db, id).value(), std::back_inserter(all));
        return all;
    }

    [[nodiscard]] std::string file() const { return read_file(dir / "history.txt"); }
};

} // namespace

TEST_CASE("transcript: a message under a line of its own, a call on one line, its result behind it",
          "[app]") {
    Kept k;
    k.save({user("fix the build"),
            calls("c1", "bash", {{"command", "make"}}),
            result("c1", "main.c:7: error: expected \"0x1F\"", true),
            calls("c2",
                  "edit",
                  {{"path", "main.c"}, {"old", "a\nb"}, {"new", "puts(\"0x1F\");\nreturn 0;"}}),
            result("c2", "edited main.c"),
            answer("It builds.")});
    REQUIRE(k.transcript.write(k.rows(), scrubber()));
    const auto text = k.file();
    INFO(text);
    CHECK(text.starts_with("What summaries of this conversation replaced, word for word"));
    CHECK(text.ends_with(
        "\n=== 1 2026-12-14 00:01Z user\nfix the build\n"
        "\n=== 2 2026-12-14 00:01Z assistant\n> bash {\"command\":\"make\"}\n"
        "\n=== 3 2026-12-14 00:01Z tool\n< bash {\"command\":\"make\"} (failed)\n"
        "main.c:7: error: expected \"0x1F\"\n"
        "\n=== 4 2026-12-14 00:01Z assistant\n"
        "> edit {\"path\":\"main.c\",\"old\":\"(below)\",\"new\":\"(below)\"}\n"
        // As it stands in the file, so that grep finds it: no \n and no \" of JSON's.
        "old:\na\nb\nnew:\nputs(\"0x1F\");\nreturn 0;\n"
        "\n=== 5 2026-12-14 00:01Z tool\n"
        "< edit {\"path\":\"main.c\",\"old\":\"(below)\",\"new\":\"(below)\"}\nedited main.c\n"
        "\n=== 6 2026-12-14 00:01Z assistant\nIt builds.\n\n"));

    struct stat st{};
    REQUIRE(::stat((k.dir / "history.txt").c_str(), &st) == 0);
    CHECK((st.st_mode & 0777) == 0600);
}

TEST_CASE("transcript: what compactions keep stands there once, what is said again twice",
          "[app]") {
    Kept k;
    auto kept = calls("c2", "bash", {{"command", "ctest"}});
    kept.usage = {.in = 9'000, .out = 12};
    k.save({user("start"),
            calls("c1", "read", {{"path", "a"}}),
            result("c1", "NEEDLE-ONE"),
            user("yes"),
            kept,
            result("c2", "NEEDLE-TWO")});
    REQUIRE(k.transcript.write(k.rows(), scrubber()));
    CHECK(entries(k.file()).size() == 6);

    // The summary, the tail it kept without its usage, as agent::Compactor leaves it, and then
    // more.
    kept.usage = {};
    k.replace({user("THE-SUMMARY"), answer("Understood."), kept, result("c2", "NEEDLE-TWO")});
    k.save({answer("Shall I push?"), user("yes")});
    REQUIRE(k.transcript.write(k.rows(), scrubber()));
    k.replace({user("SUMMARY-TWO"), answer("Shall I push?"), user("yes")});
    k.save({answer("pushed")});
    REQUIRE(k.transcript.write(k.rows(), scrubber()));

    const auto text = k.file();
    INFO(text);
    CHECK(entries(text) == std::vector<std::string>{"1 user",
                                                    "2 assistant",
                                                    "3 tool",
                                                    "4 user",
                                                    "5 assistant",
                                                    "6 tool",
                                                    "7 user",
                                                    "8 assistant",
                                                    "9 assistant",
                                                    "10 user",
                                                    "11 user",
                                                    "12 assistant"});
    for (const std::string_view once :
         {"NEEDLE-ONE", "NEEDLE-TWO", "THE-SUMMARY", "Shall I push?", "SUMMARY-TWO", "pushed"}) {
        CAPTURE(once);
        CHECK(count(text, once) == 1);
    }
    CHECK(count(text, " user\nyes\n") == 2); // to two questions
    CHECK(text.find("NEEDLE-ONE") < text.find("NEEDLE-TWO"));
    CHECK(text.find("NEEDLE-TWO") < text.find("THE-SUMMARY"));
}

TEST_CASE("transcript: a result that was cut out of the conversation is there as it was", "[app]") {
    Kept k;
    k.save({user("start"),
            calls("c1", "bash", {{"command", "make"}}),
            result("c1", "exit=2 (3 s)\nNEEDLE: undefined reference"),
            answer("so")});
    // An elision alone: no summary, and the history with a line in the result's place is stored.
    k.replace({user("start"),
               calls("c1", "bash", {{"command", "make"}}),
               result("c1", "[elided: bash exit=2 (3 s)]"),
               answer("so")});
    k.save({user("go on")});
    REQUIRE(k.transcript.write(k.rows(), scrubber()));
    const auto text = k.file();
    INFO(text);
    CHECK(count(text, "NEEDLE: undefined reference") == 1);
    CHECK_FALSE(text.contains("[elided"));
    CHECK(entries(text).size() == 5);
}

TEST_CASE("transcript: a resume writes it again from the archive", "[app]") {
    Kept k;
    k.save({user("start"), answer("NEEDLE-ONE")});
    k.replace({user("THE-SUMMARY"), answer("NEEDLE-ONE"), user("later")});
    // The scratchpad of the lol before is gone with its file; this one knows lol.db alone.
    const lol::test::TempDir other;
    Transcript resumed{other.path()};
    REQUIRE(resumed.write(k.archive(), scrubber()));
    const auto text = read_file(other / "history.txt");
    INFO(text);
    CHECK(count(text, "NEEDLE-ONE") == 1);
    CHECK_FALSE(text.contains("later")); // not replaced: the conversation has it
}

TEST_CASE("transcript: a key is masked, a picture and the thinking are left out", "[app]") {
    const Message said{.role = Role::assistant,
                       .parts = {provider::Thinking{.text = "HIDDEN", .signature = "SIGNED"},
                                 Text{std::format("the key is {}", kKey)},
                                 ToolCall{.id = "c1",
                                          .name = "bash",
                                          .args = {{"command", std::format("curl -H {}", kKey)}}}}};
    const Message shown{
        .role = Role::tool,
        .parts = {ToolResult{.call_id = "c1", .content = std::format("sent {}", kKey)},
                  provider::Image{.media_type = "image/png", .base64 = "UElDVFVSRQ=="}}};
    Kept k;
    k.save({said, shown}); // as a lol stored it that did not know the key yet
    REQUIRE(k.transcript.write(k.rows(), scrubber()));
    REQUIRE(k.transcript.add("worker:1", {said, shown}, scrubber()));
    for (const auto* name : {"history.txt", "history-1-worker_1.txt"}) {
        const auto text = read_file(k.dir / name);
        INFO(text);
        CHECK(count(text, config::kRedacted) == 4); // the call stands above its result, too
        for (const std::string_view gone : {kKey,
                                            std::string_view{"HIDDEN"},
                                            std::string_view{"SIGNED"},
                                            std::string_view{"UElDVFVSRQ"}}) {
            CHECK_FALSE(text.contains(gone));
        }
    }
}

TEST_CASE("transcript: grep takes it for text whatever a tool printed", "[app]") {
    Kept k;
    using namespace std::string_literals;
    REQUIRE(k.transcript.add(
        "worker", {calls("c1", "bash", {}), result("c1", "a\0b NEEDLE \xff\n"s)}, scrubber()));
    const auto text = read_file(k.dir / "history-1-worker.txt");
    CHECK(text.contains("a b NEEDLE \uFFFD\n"));
    CHECK_FALSE(text.contains('\0'));
}

TEST_CASE("transcript: a stored message that cannot be read costs its own text alone", "[app]") {
    Kept k;
    k.save({user("before")});
    REQUIRE(store::messages::append(
        k.db, k.id, {.role = "user", .content_json = "{not json"}, k.clock.at()));
    k.save({user("after")});
    REQUIRE(k.transcript.write(k.rows(), scrubber()));
    const auto text = k.file();
    CHECK(text.contains("before"));
    CHECK(text.contains("[a message that could not be read back: "));
    CHECK(text.contains("after"));
}

TEST_CASE("transcript: past its size the oldest messages go, whole", "[app]") {
    const std::string big(std::size_t{1} << 20U, 'x');
    std::vector<store::StoredMessage> rows;
    for (int i = 0; i < 12; ++i) {
        store::StoredMessage row;
        row.seq = i + 1;
        row.content_json =
            boost::json::serialize(provider::to_json(user(std::format("NEEDLE-{} {}", i, big))));
        rows.push_back(std::move(row));
    }
    Kept k;
    const auto written = k.transcript.write(std::move(rows), scrubber());
    REQUIRE(written);
    const auto text = k.file();
    CHECK(text.size() <= Transcript::kMainBytes);
    CHECK(text.size() > Transcript::kMainBytes / 4 * 3);
    CHECK(text.starts_with("What summaries of this conversation replaced"));
    CHECK(text.substr(0, 400).contains("the newest 8 MiB"));
    CHECK(text.contains("NEEDLE-11 "));
    CHECK_FALSE(text.contains("NEEDLE-0 "));
    CHECK(count(text, "=== ") - 1 ==
          count(text, "NEEDLE-")); // no half of one; the first line's own
}

TEST_CASE("transcript: a full disk or a scratchpad that is gone is an error, and leaves nothing",
          "[app]") {
    Kept k;
    k.save({user("BEFORE")});
    REQUIRE(k.transcript.write(k.rows(), scrubber()));
    k.save({user(std::string(4'096, 'y'))});
    const auto files = [&] {
        return std::distance(fs::directory_iterator{k.dir.path()}, fs::directory_iterator{});
    };
    const auto were = files();
    {
        // A file size limit stands in for a full disk: the write stops part way, then fails. Rows
        // first, as lol.db is a file as well.
        auto rows = k.rows();
        const lol::test::ScopedSignal no_sigxfsz(SIGXFSZ, SIG_IGN);
        const lol::test::ScopedRlimit fsize(RLIMIT_FSIZE, 1'000);
        REQUIRE((no_sigxfsz.ok() && fsize.ok()));
        const auto written = k.transcript.write(std::move(rows), scrubber());
        CHECK_FALSE(written);
        CHECK_FALSE(k.transcript.add("worker", {user(std::string(4'096, 'z'))}, scrubber()));
    }
    CHECK(files() == were);
    CHECK(k.file().contains("BEFORE")); // what it had is not lost to the attempt

    Transcript nowhere{k.dir / "gone"};
    CHECK_FALSE(nowhere.write(k.rows(), scrubber()));
    CHECK_FALSE(nowhere.add("worker", {user("x")}, scrubber()));
    CHECK_FALSE(fs::exists(k.dir / "gone"));
}

TEST_CASE("transcript: a link at its name is replaced, and what it names stays as it is", "[app]") {
    // Failure first: an agent that had linked history.txt to a file of the user's had the next
    // compaction write over that file.
    Kept k;
    k.save({user("NEEDLE")});
    REQUIRE(k.transcript.add("worker", {user("FIRST")}, scrubber()));
    const lol::test::TempDir users;
    const auto notes = users / "notes.txt";
    const auto linked = [&](const char* name, bool hard) {
        store::test::write_file(notes, "THE-USER'S");
        fs::remove(k.dir / name);
        if (hard) {
            fs::create_hard_link(notes, k.dir / name);
        } else {
            fs::create_symlink(notes, k.dir / name);
        }
    };
    for (const bool hard : {false, true}) {
        CAPTURE(hard);
        linked("history.txt", hard);
        REQUIRE(k.transcript.write(k.rows(), scrubber()));
        CHECK(read_file(notes) == "THE-USER'S");
        CHECK(k.file().contains("NEEDLE"));

        linked("history-1-worker.txt", hard);
        REQUIRE(k.transcript.add("worker", {user("SECOND")}, scrubber()));
        CHECK(read_file(notes) == "THE-USER'S");
        const auto worker = read_file(k.dir / "history-1-worker.txt");
        CHECK(worker.contains("SECOND"));
        // Failure first: what the hard link named was taken for the file's own older messages.
        CHECK_FALSE(worker.contains("THE-USER'S"));
        for (const auto* name : {"history.txt", "history-1-worker.txt"}) {
            struct stat st{};
            REQUIRE(::lstat((k.dir / name).c_str(), &st) == 0);
            CHECK(S_ISREG(st.st_mode));
            CHECK((st.st_mode & 0777) == 0600);
        }
    }
    // Something no file can take the place of: an error, and nothing left beside it.
    fs::remove(k.dir / "history.txt");
    fs::create_directories(k.dir / "history.txt" / "mine");
    CHECK_FALSE(k.transcript.write(k.rows(), scrubber()));
    CHECK_FALSE(fs::exists(k.dir / ".new-1.txt"));
    CHECK(fs::exists(k.dir / "history.txt" / "mine"));
    fs::remove_all(k.dir / "history.txt");

    // Nor is a link followed where the new text is written first. Failure first: that was always
    // the same name, and a link there had the user's file written over.
    for (const auto* name : {"history.txt.new", "history-1-worker.txt.new", ".new-1.txt"}) {
        fs::create_symlink(notes, k.dir / name);
    }
    REQUIRE(k.transcript.write(k.rows(), scrubber()));
    REQUIRE(k.transcript.add("worker", {user("THIRD")}, scrubber()));
    CHECK(read_file(notes) == "THE-USER'S");
    CHECK(k.file().contains("NEEDLE"));
    CHECK(read_file(k.dir / "history-1-worker.txt").contains("THIRD"));
    CHECK(fs::is_symlink(k.dir / ".new-1.txt"));
}

TEST_CASE("transcript: a file put in its place while it is written is never taken for it",
          "[app][concurrency]") {
    // Failure first: which file it is was read from its name after the rename, so a link that came
    // in between was the subagent's own file from then on, and the next record began with its text.
    Kept k;
    const lol::test::TempDir users;
    const auto notes = users / "notes.txt";
    store::test::write_file(notes, "THE-USER'S");
    const auto file = k.dir / "history-1-worker.txt";
    const std::jthread linker([&](const std::stop_token& over) {
        const auto link = users / "link";
        while (!over.stop_requested()) {
            std::error_code ec; // the next round tries again
            fs::create_symlink(notes, link, ec);
            fs::rename(link, file, ec);
        }
    });
    int mixed = 0;
    for (int i = 0; i < 1'000; ++i) {
        REQUIRE(k.transcript.add("worker", {user("x")}, scrubber()));
        const auto text = read_file(file); // the record, or what the link leads to
        mixed += text.starts_with("What summaries") && text.contains("THE-USER'S") ? 1 : 0;
    }
    CHECK(mixed == 0);
    CHECK(read_file(notes) == "THE-USER'S");
}

TEST_CASE("transcript: a key learned later is masked in what a subagent's file has already",
          "[app]") {
    Kept k;
    const config::Scrubber before{std::vector<std::string>{}};
    REQUIRE(k.transcript.add("worker", {user(std::format("OLD {}", kKey))}, before));
    REQUIRE(k.transcript.add("worker", {user("NEW")}, scrubber()));
    const auto text = read_file(k.dir / "history-1-worker.txt");
    INFO(text);
    CHECK_FALSE(text.contains(kKey));
    CHECK(text.contains(std::format("OLD {}", config::kRedacted)));
    CHECK(entries(text) == std::vector<std::string>{"1 user", "2 user"});
}

TEST_CASE("transcript: main and its subagents compact at once, each into its own file",
          "[app][concurrency]") {
    constexpr int kAgents = 4;
    constexpr int kRounds = 25;
    Kept k;
    k.save({user("NEEDLE-MAIN"), answer("so")});
    const auto rows = k.rows(); // lol.db is one thread's at a time: Session's lock, not this one's
    const auto& mask = scrubber();
    std::atomic<int> failed = 0;
    {
        std::vector<std::jthread> pool;
        pool.emplace_back([&] {
            for (int i = 0; i < kRounds; ++i) {
                failed += k.transcript.write(rows, mask) ? 0 : 1;
            }
        });
        for (int n = 0; n < kAgents; ++n) {
            pool.emplace_back([&, name = std::format("worker:{}", n)] {
                for (int i = 0; i < kRounds; ++i) {
                    const auto said = std::format("{} says {}.", name, i);
                    failed += k.transcript.add(name, {user(said)}, mask) ? 0 : 1;
                }
            });
        }
    }
    CHECK(failed == 0);
    CHECK(count(k.file(), "NEEDLE-MAIN") == 1);
    for (int n = 0; n < kAgents; ++n) {
        const auto name = std::format("worker:{}", n);
        const auto where =
            k.transcript.add(name, {}, mask).value(); // the order they came in is any
        const auto text = read_file(k.dir / where.substr(0, where.find(' ')));
        INFO(where << "\n" << text);
        CHECK(entries(text).size() == kRounds);
        CHECK(count(text, " says ") == kRounds);
        for (int i = 0; i < kRounds; ++i) {
            CHECK(count(text, std::format("{} says {}.", name, i)) == 1);
        }
    }
}

TEST_CASE("transcript: each subagent has a file of its own, longer with each of its compactions",
          "[app]") {
    Kept k;
    const auto first = k.transcript.add("worker:src/net", {user("ONE"), answer("A")}, scrubber());
    REQUIRE(first);
    CHECK(*first == "history-1-worker_src_net.txt in your scratchpad");
    const auto other = k.transcript.add("worker:src_net", {user("OTHER")}, scrubber());
    REQUIRE(other);
    CHECK(*other == "history-2-worker_src_net.txt in your scratchpad"); // never the other one's
    CHECK(k.transcript.add("worker:src/net", {user("TWO"), answer("B")}, scrubber()) == first);
    // A summary that kept all there was replaced nothing; what went before can still be read.
    CHECK(k.transcript.add("worker:src/net", {}, scrubber()) == first);
    CHECK(k.transcript.add("explore:docs", {}, scrubber()) == "");

    const auto text = read_file(k.dir / "history-1-worker_src_net.txt");
    INFO(text);
    CHECK(entries(text) ==
          std::vector<std::string>{"1 user", "2 assistant", "3 user", "4 assistant"});
    CHECK(count(text, "What summaries of this conversation replaced") == 1);
    CHECK(text.find("ONE") < text.find("TWO"));
    CHECK_FALSE(text.contains("OTHER"));

    const std::string big(std::size_t{300} << 10U, 'x');
    for (int i = 0; i < 5; ++i) {
        REQUIRE(k.transcript.add("worker:src/net", {user("BIG " + big)}, scrubber()));
    }
    const auto cut = read_file(k.dir / "history-1-worker_src_net.txt");
    CHECK(cut.size() <= Transcript::kAgentBytes);
    CHECK_FALSE(cut.contains("ONE"));
    CHECK(entries(cut).back() == "9 user");
}

TEST_CASE("transcript: of many subagents the file written longest ago goes", "[app]") {
    Kept k;
    const auto file = [&](std::size_t n) {
        return k.dir / std::format("history-{}-worker_{}.txt", n, n);
    };
    const auto works = [&](std::size_t n) {
        REQUIRE(k.transcript.add(std::format("worker:{}", n), {user("x")}, scrubber()));
    };
    for (std::size_t n = 1; n <= Transcript::kAgentFiles; ++n) {
        works(n);
    }
    works(1); // at work again: the second is the one that was silent longest
    works(Transcript::kAgentFiles + 1);
    CHECK(fs::exists(file(1)));
    CHECK_FALSE(fs::exists(file(2)));
    CHECK(fs::exists(file(3)));
    CHECK(fs::exists(file(Transcript::kAgentFiles + 1)));
}
