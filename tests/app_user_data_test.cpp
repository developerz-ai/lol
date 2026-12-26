#include "lol/app/user_data.hpp"

#include "support/temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::app;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using Names = std::vector<std::string>;
using Changes = std::vector<DataChange>;

namespace {

void put(const fs::path& file, std::string_view more = {}) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << std::string_view{"SQLite format 3\0", 16} << more;
}

// The same, an hour old: a write right after the first look has another time.
void put_before(const fs::path& file) {
    put(file);
    fs::last_write_time(file, fs::file_time_type::clock::now() - 1h);
}

Names names(const DataFiles& data) {
    Names out;
    for (const auto& file : data.files) {
        out.push_back(file.path);
    }
    return out;
}

} // namespace

TEST_CASE("user data: a database that is not as it was is told, whatever git thinks of it",
          "[app]") {
    const lol::test::TempDir dir;
    const auto& root = dir.path();
    for (const auto* const file :
         {"a.db", "instance/b.sqlite", "c.sqlite3", "gone.db", "new.db", "read.db", "same.db"}) {
        put_before(root / file);
    }
    const auto before = data_files(root);
    CHECK(before.whole);
    CHECK(
        names(before) ==
        Names{"a.db", "c.sqlite3", "gone.db", "instance/b.sqlite", "new.db", "read.db", "same.db"});
    CHECK(data_changed(before, root).empty());
    CHECK(data_rows(data_changed(before, root), {}, before.whole).empty());

    put(root / "a.db", "one more row");
    put(root / "instance/b.sqlite");              // as long as it was: a row changed
    std::ofstream(root / "c.sqlite3-wal") << "x"; // a program has it open and wrote to it
    std::ofstream(root / "read.db-wal").flush();  // and this one was only read
    fs::remove(root / "gone.db");
    put_before(root / "made.db"); // `rm new.db`, then made again: the same bytes, another file
    fs::rename(root / "made.db", root / "new.db");
    put(root / "own.db"); // the run's own
    CHECK(data_changed(before, root) == Changes{{"a.db", "changed"},
                                                {"c.sqlite3", "changed"},
                                                {"gone.db", "deleted"},
                                                {"instance/b.sqlite", "changed"},
                                                {"new.db", "replaced"}});
    CHECK(data_rows(data_changed(before, root), {}, before.whole) ==
          "a.db: changed; no copy\n"
          "c.sqlite3: changed; no copy\n"
          "gone.db: deleted; no copy\n"
          "instance/b.sqlite: changed; no copy\n"
          "new.db: replaced; no copy\n");
}

TEST_CASE("user data: a package's or a cache's file is nobody's data", "[app]") {
    const lol::test::TempDir dir;
    const auto& root = dir.path();
    for (const auto* const file :
         {"node_modules/x/x.db", ".venv/lib/x.sqlite", ".git/x.db", "target/x.db", "data/x.txt"}) {
        put(root / file);
    }
    std::ofstream(root / "Thumbs.db") << "not a database, whatever its name says";
    std::ofstream(root / "short.db") << "SQL";
    CHECK(data_files(root).files.empty());
    CHECK(data_files(root / "nowhere").files.empty());
}

TEST_CASE("user data: an app's own data in a hidden directory is the user's", "[app]") {
    const lol::test::TempDir dir;
    const auto& root = dir.path();
    for (const auto* const file : {".data/app.db",
                                   ".wrangler/state/v3/d1/x.sqlite",
                                   ".cache/c.db",
                                   ".claude/worktrees/x/app.db"}) {
        put(root / file);
    }
    const auto found = data_files(root).files;
    REQUIRE(found.size() == 2);
    CHECK(found.front().path == ".data/app.db");
    CHECK(found.back().path == ".wrangler/state/v3/d1/x.sqlite");
}

TEST_CASE("user data: a large checkout is looked at from the top, and says that there is more",
          "[app]") {
    const lol::test::TempDir dir;
    const auto& root = dir.path();
    for (int i = 0; i < 20; ++i) {
        put_before(root / std::format("a/b/c/{}.db", i));
    }
    put_before(root / "z/app.db");
    fs::create_directory_symlink(root, root / "loop");
    const auto all = data_files(root);
    CHECK(all.whole);
    CHECK(all.files.size() == 21);
    const auto some = data_files(root, 10);
    CHECK_FALSE(some.whole);
    REQUIRE_FALSE(some.files.empty());
    CHECK(some.files.back().path == "z/app.db");
    // Nothing changed: a row would count as a change, in every run in a large checkout.
    CHECK(data_rows(data_changed(some, root), {}, some.whole).empty());
    fs::remove(root / "z/app.db");
    CHECK(data_rows(data_changed(all, root), {}, all.whole) == "z/app.db: deleted; no copy\n");
    CHECK(data_rows(data_changed(some, root), {}, some.whole) ==
          "z/app.db: deleted; no copy\nnot looked at: what lies below the first 5000 entries\n");
}

TEST_CASE("user data: a database that was put back from its copy did not change", "[app]") {
    const lol::test::TempDir dir;
    const auto root = dir.path() / "repo";
    const auto copy = dir.path() / "copy.db";
    put_before(root / "a.db");
    fs::copy_file(root / "a.db", copy);
    const auto before = data_files(root);
    const std::map<std::string, std::string> copies{{"a.db", copy.string()}};
    put(root / "a.db", "a row nobody asked for");
    CHECK(data_changed(before, root, copies) == Changes{{"a.db", "changed"}});
    CHECK(data_rows(data_changed(before, root, copies), copies) ==
          std::format("a.db: changed; as it was: {}\n", copy.string()));

    fs::copy_file(copy, root / "a.db", fs::copy_options::overwrite_existing);
    CHECK(data_changed(before, root) == Changes{{"a.db", "changed"}}); // nobody can tell
    CHECK(data_changed(before, root, copies).empty());
    CHECK(data_rows(data_changed(before, root, copies), copies).empty());

    std::ofstream(root / "a.db-wal") << "x"; // what is in there comes on top of it
    CHECK(data_changed(before, root, copies) == Changes{{"a.db", "changed"}});
    fs::remove(root / "a.db-wal");
    std::ofstream(root / "a.db", std::ios::in | std::ios::out | std::ios::binary) << "s"; // as long
    CHECK(data_changed(before, root, copies) == Changes{{"a.db", "changed"}});
}
