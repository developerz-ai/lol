#pragma once

// The code graph behind `grep {def}` and `grep {refs}` (contracts § 3) on a machine with ulsp, an
// MCP server that parses the repository: it knows which definition a use means, where lol's own
// index (index.hpp) knows the word alone. A lookup is answered whole, by an index that has every
// change on disk, within CodeIndexOptions::wait; else there is no answer, the log says why once,
// and the caller goes to lol's own index. The dial, the cold index and the retry never hold it up.

#include "lol/tools/mcp/transport.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/json/object.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace lol::config {
class Scrubber;
}

namespace lol::tools {

namespace mcp {
class Manager;
} // namespace mcp

// What ulsp 1.x answers, read from its text: it sends no structured content. An answer of another
// shape is an error, never a shorter result.
namespace ulsp {

struct Symbol {
    std::string kind; // method, class, field, …
    std::string name; // as its language writes it: `lol::agent::PrLedger::upsert`, `Gh.call`
    std::string path; // from the root of the repository
    std::uint64_t line = 0;
    std::string handle; // `#818469`: this symbol in the next question

    bool operator==(const Symbol&) const = default;
};

struct Place {
    std::string path;
    std::uint64_t line = 0;

    bool operator==(const Place&) const = default;
};

// The uses inside one function or class, or at the top level of a file (kind `file`, no handle).
struct Row {
    Symbol in;
    bool certain = true;
    std::size_t fits = 1; // not certain: how many definitions it may mean
    std::vector<std::uint64_t> lines;
    std::size_t more = 0; // lines it counts and does not name, behind the last of `lines`
};

struct Namesake {
    Symbol symbol;
    std::size_t used = 0; // proven uses, when the answer says so
};

struct Frame {
    std::string_view text; // that it was read from
    std::string status;    // ok, partial, not_found, refused, error
    std::string_view summary;
    bool fresh = false;                 // every change on disk is in the index
    std::uint64_t epoch = 0;            // of the index: another one after every change
    std::string next;                   // the cursor of the next page
    std::vector<std::string_view> body; // its lines, into `text`
};

[[nodiscard]] Frame parse_frame(std::string_view text);

struct Relations {
    std::optional<Symbol> subject; // none: the name is several, and `namesakes` are they
    std::size_t total = 0;         // rows on all pages
    std::vector<Row> rows;
    std::vector<Namesake> namesakes;
    std::size_t more_namesakes = 0;
    // Places it names beside the uses: the name with no definition that fits, an import, an export,
    // a string. The first few of each, so never all: the caller has the word search for that.
    std::vector<Place> hints;
};

// Empty, without an error, for a namespace: it has places and no uses. `known`: whose keys an
// error, which quotes a line, leaves out; null: the key shapes alone.
[[nodiscard]] std::expected<Relations, std::string>
parse_relations(const Frame& frame, const config::Scrubber* known = nullptr);

// The rows of a `search` answer. A name that holds spaces, a test's title, reads as its first word
// in a file that is not there: the caller looks.
[[nodiscard]] std::vector<Symbol> parse_search(const Frame& frame);

// `asked` names `symbol`: all of its name or the end of it, whichever separator either is written
// with (`PrLedger.upsert` is `lol::agent::PrLedger::upsert`).
[[nodiscard]] bool names(std::string_view asked, std::string_view symbol);

// `upsert` of `lol::agent::PrLedger::upsert`.
[[nodiscard]] std::string_view last_name(std::string_view symbol);

} // namespace ulsp

struct CodeIndexOptions {
    // One lookup, the dial included. Measured on a repository of 2,700 files with the machine under
    // load: 26 of 30 names answered within it at the first question, the median in 0.13 s.
    std::chrono::milliseconds wait{1'000};
    // After a lookup that got no answer in time, or no server, the next ones about that repository
    // do not ask for this long, doubled up to the limit: a big one indexed for the first time takes
    // a minute. An answer that is no use costs its own question alone.
    std::chrono::milliseconds pause{2'000};
    std::chrono::milliseconds longest_pause{60'000};
    std::function<void(const std::string&)> log{};       // why there was no answer, once per reason
    std::function<const config::Scrubber*()> scrubber{}; // Services::scrubber, for that
    std::function<mcp::Clock::time_point()> now = [] { return mcp::Clock::now(); }; // of the pauses
};

class CodeIndex {
public:
    // `servers` outlives it.
    CodeIndex(mcp::Manager& servers, CodeIndexOptions options)
        : servers_(servers), options_(std::move(options)) {}

    struct Uses {
        ulsp::Symbol of; // the definition they mean: of several, the one used most
        std::vector<ulsp::Row> rows;
        std::vector<ulsp::Symbol> overloads; // of it, their uses with its own
        std::vector<ulsp::Symbol> others;    // the other definitions of the name
        std::size_t more_others = 0;
        std::vector<ulsp::Place> hints; // ulsp::Relations::hints
    };

    // The uses of `name` in the repository at `repo`; `enough`: proven lines after which no further
    // page is asked for (0: all). nullopt: not answered, or no such symbol.
    [[nodiscard]] boost::asio::awaitable<std::optional<Uses>>
    uses(std::string name, std::filesystem::path repo, std::size_t enough);

    // Where `name` is defined or declared; empty: nowhere it knows.
    [[nodiscard]] boost::asio::awaitable<std::optional<std::vector<ulsp::Symbol>>>
    definitions(std::string name, std::filesystem::path repo);

private:
    struct Question {
        bool uses = false;
        std::string name;
        std::string repo;
        std::size_t enough = 0;
    };

    struct Answer {
        std::optional<Uses> uses;
        std::vector<ulsp::Symbol> definitions;
    };

    struct Miss {
        enum class Kind : std::uint8_t {
            useless, // an answer lol has no use for: the next question may do better
            behind,  // its index was: worth asking again at once
            silent,  // no answer: too late, or no server
        };
        std::string why;
        Kind kind = Kind::useless;
    };

    struct Asking { // one lookup's server and deadline
        std::string server;
        std::string repo;
        mcp::Clock::time_point until;
        std::optional<std::uint64_t> epoch{}; // of the first answer: the parts of one are of one
    };

    template <class T>
    using Got = boost::asio::awaitable<std::expected<T, Miss>>;

    boost::asio::awaitable<std::optional<Answer>> lookup(Question question);
    Got<Answer> answer(Asking& to, const Question& question);
    Got<Uses> all_uses(Asking& to, const Question& question);
    Got<ulsp::Relations> relations(Asking& to, std::string symbol, std::size_t enough);
    Got<std::vector<ulsp::Symbol>> search(Asking& to, const std::string& name);
    // The text of the answer, kept by the caller while it reads the frame.
    Got<std::string> ask(Asking& to, std::string tool, boost::json::object args);

    [[nodiscard]] const config::Scrubber* known() const {
        return options_.scrubber ? options_.scrubber() : nullptr;
    }

    [[nodiscard]] bool pausing(const std::string& repo) const;
    void missed(const std::string& repo, const Miss& miss);
    void answered(const std::string& repo);

    mcp::Manager& servers_;
    CodeIndexOptions options_;

    struct Pause {
        int misses = 0; // in a row
        mcp::Clock::time_point resume{};
        std::string said; // to the log
    };

    mutable std::mutex m_;                // the rest: agents ask from strands of their own
    std::map<std::string, Pause> pauses_; // by repository, since its last answer
    std::set<std::string> said_;          // of the useless answers, to the log
};

} // namespace lol::tools
