#include "lol/guards/find_names.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

namespace {

using lol::guards::FindNames;
using Words = std::vector<std::string>;

bool prints(const Words& args, const char* path) {
    return FindNames(args).may_print(path);
}

} // namespace

TEST_CASE("find names: where it starts, past the options that stand before", "[guards]") {
    CHECK(FindNames(Words{}).starts() == Words{"."});
    CHECK(FindNames(Words{"-name", "x"}).starts() == Words{"."});
    CHECK(FindNames(Words{"a", "b/", "(", "-name", "x", ")"}).starts() == Words{"a", "b/"});
    const FindNames follows(Words{"-L", "-D", "tree", "-O3", "--", "src", "-type", "f"});
    CHECK(follows.starts() == Words{"src"});
    CHECK(follows.follows());
    CHECK_FALSE(follows.spelled("src"));
    CHECK(FindNames(Words{".", "-follow"}).follows());
    CHECK_FALSE(FindNames(Words{"*/src"}).spelled("*/src"));
    CHECK(FindNames(Words{"-E", "src"}).spelled("src"));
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
    CHECK(FindNames(Words{"*", "-path", "x/*"}).may_print("b.py", false));
    CHECK_FALSE(FindNames(Words{"*", "-name", "*.o"}).may_print("b.py", false));
}

TEST_CASE("find names: a file is taken with a directory it is in, as deep as find goes",
          "[guards]") {
    const FindNames caches(Words{"src", "-name", "__pycache__"});
    CHECK(caches.may_take("src", "/r/src", "/r/src/a/__pycache__/x.pyc"));
    CHECK_FALSE(caches.may_take("src", "/r/src", "/r/src/a/x.py"));
    CHECK_FALSE(caches.may_take("src", "/r/src", "/r/lib/__pycache__/x.pyc"));
    const FindNames shallow(Words{"src", "-maxdepth", "1", "-name", "*.py"});
    CHECK(shallow.may_take("src", "/r/src", "/r/src/x.py"));
    CHECK_FALSE(shallow.may_take("src", "/r/src", "/r/src/a/x.py"));
    CHECK(FindNames(Words{"src", "-name", "src"}).may_take("src", "/r/src", "/r/src/x.py"));
}
