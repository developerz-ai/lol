#include "lol/guards/find_names.hpp"

#include "support/tools_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <string>
#include <vector>

namespace {

using lol::guards::FindNames;
using lol::test::put;
using Words = std::vector<std::string>;

bool prints(const Words& args, const char* path) {
    return FindNames(args, "/r").may_print(path);
}

bool takes(const Words& args, const std::filesystem::path& dir, const std::filesystem::path& file) {
    return FindNames(args, dir).may_take(file, dir);
}

Words starts(const Words& args, const std::filesystem::path& dir = "/r") {
    Words out;
    const FindNames find(args, dir);
    for (const auto& start : find.starts()) {
        out.push_back(start.as);
    }
    return out;
}

} // namespace

TEST_CASE("find names: where it starts, past the options that stand before", "[guards]") {
    CHECK(starts({}) == Words{"."});
    CHECK(starts({"-name", "x"}) == Words{"."});
    CHECK(starts({"a", "b/", "(", "-name", "x", ")"}) == Words{"a", "b/"});
    CHECK(starts({"{a,b}/c"}) == Words{"a/c", "b/c"});
    const Words options{"-L", "-D", "tree", "-O3", "--", "src", "-type", "f"};
    CHECK(starts(options) == Words{"src"});
    CHECK(FindNames(options, "/r").follows());
    CHECK(FindNames(Words{".", "-follow"}, "/r").follows());
    CHECK_FALSE(FindNames(Words{"$dir", "-name", "x"}, "/r").known());
    CHECK_FALSE(FindNames(Words{"-files0-from", "x"}, "/r").known());
}

TEST_CASE("find names: a start with a glob is what the shell makes of it", "[guards]") {
    const lol::test::TempDir dir;
    const auto top = std::filesystem::canonical(dir.path());
    put(dir, "one/a.py", "");
    put(dir, "two/a.py", "");
    CHECK(starts({"*"}, top) == Words{"*", "one", "two"});
    CHECK(takes({"o*", "-name", "*.py"}, top, top / "one/a.py"));
    CHECK_FALSE(takes({"o*", "-name", "*.py"}, top, top / "two/a.py"));
}

TEST_CASE("find names: every way to a path counts", "[guards]") {
    const Words either{".", "-name", "*.tmp", "-o", "-name", "*.py"};
    CHECK(prints(either, "./a/b.py"));
    CHECK_FALSE(prints(either, "./a/b.ts"));
    CHECK(prints({".", "-name", "*.py", ",", "-name", "*.o"}, "./b.py"));
    CHECK_FALSE(prints({".", "-name", "*.py", "-path", "./a/*"}, "./b.py"));
    // What comes after an action does not take back what it did.
    CHECK(prints({".", "-name", "*.py", "-print", "-name", "*.o"}, "./b.py"));
    CHECK(prints({".", "-not", "-name", "*.o"}, "./b.py"));
    CHECK(prints({".", "-newer", "x"}, "./b.py"));
    // Only the shell knows the pattern.
    CHECK(prints({".", "-name", "*.$ext"}, "./b.py"));
    CHECK_FALSE(prints({".", "-name", "old-$n"}, "./b.py"));
}

TEST_CASE("find names: -name is held against the last name, -path against all of it", "[guards]") {
    CHECK(prints({"src/", "-name", "src"}, "src/"));
    CHECK_FALSE(prints({".", "-name", "a"}, "./a/b.py"));
    CHECK(prints({".", "-path", "*a*py"}, "./a/b.py"));
    CHECK_FALSE(prints({".", "-path", "b.py"}, "./b.py"));
}

TEST_CASE("find names: a file is taken with a directory it is in, as deep as find goes",
          "[guards]") {
    const Words caches{"src", "-name", "__pycache__"};
    CHECK(takes(caches, "/r", "/r/src/a/__pycache__/x.pyc"));
    CHECK_FALSE(takes(caches, "/r", "/r/src/a/x.py"));
    CHECK_FALSE(takes(caches, "/r", "/r/lib/__pycache__/x.pyc"));
    const Words shallow{"src", "-maxdepth", "1", "-name", "*.py"};
    CHECK(takes(shallow, "/r", "/r/src/x.py"));
    CHECK_FALSE(takes(shallow, "/r", "/r/src/a/x.py"));
    CHECK(takes({"src", "-name", "src"}, "/r", "/r/src/x.py"));
}

TEST_CASE("find names: a start that is a link is entered with -H, -L or a last slash", "[guards]") {
    const lol::test::TempDir dir;
    const auto top = std::filesystem::canonical(dir.path());
    put(dir, "src/x.py", "");
    std::filesystem::create_directory_symlink("src", top / "link");
    const auto file = top / "src/x.py";
    CHECK_FALSE(takes({"link", "-name", "*.py"}, top, file));
    CHECK(takes({"link", "-name", "link"}, top, top / "link"));
    CHECK(takes({"link/", "-name", "*.py"}, top, file));
    CHECK(takes({"-H", "link", "-path", "link/*.py"}, top, file));
    CHECK(takes({"-L", ".", "-path", "./link/*.py"}, top, file));
    CHECK(takes({"-L", ".", "-name", "."}, top, file)); // found by bin/fuzz-guards, seed 8003
    CHECK_FALSE(takes({"-L", ".", "-name", "*.o"}, top, file));
    // `rm -rf ./link` takes the link, not what is in the directory.
    CHECK_FALSE(takes({"-L", ".", "-name", "link"}, top, file));
}

TEST_CASE("find names: what it deletes, and whether it prints plain paths", "[guards]") {
    const auto deletes = [](const Words& args) { return FindNames(args, "/r").deletes(); };
    CHECK(deletes({".", "-name", "x", "-delete"}));
    CHECK(deletes({".", "-delete", "-type", "d"}));
    CHECK(deletes({".", "-type", "d", "-print", ",", "-name", "x", "-delete"}));
    CHECK_FALSE(deletes({".", "-type", "d", "-empty", "-delete"}));
    CHECK_FALSE(deletes({".", "-name", "x"}));
    const auto plain = [](const Words& args) { return FindNames(args, "/r").prints_paths(); };
    CHECK(plain({".", "-name", "x", "-print0"}));
    CHECK(plain({".", "-printf", "%p\\n"}));
    CHECK_FALSE(plain({".", "-printf", "%f\\n"}));
    CHECK_FALSE(plain({".", "-exec", "basename", "{}", ";"}));
}
