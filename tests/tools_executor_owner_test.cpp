// The executor and files_owned (plan 2026/12/18/101 § 02 step 1): ownership lives in edit and write
// (their may_write), after the name is repaired, so no spelling of an edit goes around it; and the
// executor says which tool ran, for the loop to key on.
#include "lol/agent/ownership.hpp"
#include "lol/agent/ports.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/executor.hpp"

#include "support/tools_fakes.hpp"

#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>

namespace {

using namespace lol::tools;
namespace json = boost::json;

struct Rig {
    lol::test::ToolHarness h;
    Registry registry;
    lol::agent::Ownership own{h.dir.path()};

    Rig() {
        REQUIRE(register_builtins(registry, BuiltinOptions{}));
        REQUIRE(own.claim("worker:src/net", {"src/net/**"}));
        REQUIRE(own.claim("worker:src/ui", {"src/ui/**"}));
        lol::test::put(h.dir, "src/net/a.cpp", "int a = 1;\n");
        lol::test::put(h.dir, "src/ui/b.cpp", "int b = 1;\n");
    }

    // As the toolbox wires it for a subagent: `worker:src/ui` owns nothing of src/net.
    Dispatched as_ui(std::string_view name, json::object args) {
        LocalExecutor exec(registry);
        auto ctx = h.ctx();
        ctx.may_write = [this](const std::filesystem::path& p) {
            return own.check_write("worker:src/ui", p);
        };
        return lol::test::run(h.io, exec.dispatch(name, json::value(std::move(args)), ctx));
    }
};

} // namespace

TEST_CASE("executor: every spelling of an edit into another agent's files is refused",
          "[tools][executor][owner]") {
    Rig rig;
    REQUIRE_FALSE(rig.as_ui("read", {{"path", "src/net/a.cpp"}}).result.is_error);
    const auto edit = rig.as_ui(
        "Edit",
        {{"path", "src/net/a.cpp"}, {"old_string", "int a = 1;"}, {"new_string", "int a = 2;"}});
    const auto str_replace = rig.as_ui(
        "str_replace",
        {{"path", "src/net/a.cpp"}, {"old_str", "int a = 1;"}, {"new_str", "int a = 3;"}});
    const auto file_path = rig.as_ui("edit",
                                     {{"file_path", "src/net/a.cpp"},
                                      {"old_string", "int a = 1;"},
                                      {"new_string", "int a = 4;"}});
    const auto write_file =
        rig.as_ui("write_file", {{"path", "src/net/new.cpp"}, {"content", "int n;\n"}});
    for (const auto* d : {&edit, &str_replace, &file_path, &write_file}) {
        INFO(d->result.content);
        CHECK(d->result.is_error);
        CHECK(d->result.content.contains("owned by worker:src/net"));
    }
    CHECK(edit.tool == "edit");
    CHECK(str_replace.tool == "edit");
    CHECK(file_path.tool == "edit");
    CHECK(write_file.tool == "write");
    CHECK(lol::test::slurp(rig.h.dir, "src/net/a.cpp") == "int a = 1;\n");
    CHECK_FALSE(std::filesystem::exists(rig.h.dir / "src/net/new.cpp"));
}

TEST_CASE("executor: an edit of one's own files goes through, under its repaired name",
          "[tools][executor][owner]") {
    Rig rig;
    REQUIRE_FALSE(rig.as_ui("read", {{"path", "src/ui/b.cpp"}}).result.is_error);
    const auto ran = rig.as_ui(
        "Edit",
        {{"path", "src/ui/b.cpp"}, {"old_string", "int b = 1;"}, {"new_string", "int b = 2;"}});
    INFO(ran.result.content);
    CHECK_FALSE(ran.result.is_error);
    CHECK(ran.tool == "edit");
    CHECK(lol::test::slurp(rig.h.dir, "src/ui/b.cpp") == "int b = 2;\n");
    const auto unknown = rig.as_ui("frobnicate", {});
    CHECK(unknown.result.is_error);
    CHECK(unknown.tool == "frobnicate"); // no tool took it: the name as called
}

TEST_CASE("executor: one result's cap follows the window", "[tools][executor]") {
    CHECK(result_cap_bytes(0) == kResultCapBytes);
    CHECK(result_cap_bytes(1'000'000) == 400'000 / 6 * 5);
    lol::test::ToolHarness h;
    Registry r;
    REQUIRE(r.add(Tool{.name = "big",
                       .description = "",
                       .schema = json::object{{"type", "object"}},
                       .run = [](const Args&, Ctx&) -> boost::asio::awaitable<ToolResult> {
                           co_return ok(std::string(200UZ * 1024, 'x'));
                       }}));
    LocalExecutor exec(r);
    auto small = h.ctx();
    const auto cut = lol::test::run(h.io, exec.call("big", json::object{}, small)).content;
    // A head and a tail stay in sight; the middle is saved and named.
    CHECK(cut.starts_with("xxxx"));
    CHECK(cut.ends_with("xxxx"));
    CHECK(cut.contains("[left out: "));
    CHECK(cut.contains(" from line 1 of 1; saved to "));
    CHECK(cut.size() < 11UZ * 1024);
    // The note names the exact next call: the model copies it, nothing to work out.
    CHECK(cut.contains("; next: read {\"path\": \""));
    CHECK(cut.contains("\", \"offset\": 1}, or grep {\"pattern\": \"…\", \"path\": \""));
    auto wide = h.ctx();
    wide.context_window = 1'000'000;
    CHECK(lol::test::run(h.io, exec.call("big", json::object{}, wide)).content.size() ==
          200UZ * 1024);
}

TEST_CASE("executor: a result not shown whole is not read", "[tools][executor]") {
    lol::test::ToolHarness h;
    const auto file = lol::test::put(h.dir, "a.cpp", "int a;\n");
    Registry r;
    REQUIRE(r.add(Tool{
        .name = "sized",
        .description = "",
        .schema = json::object{{"type", "object"}},
        .run = [](const Args& a, Ctx& ctx) {
            // As read does: it records the file as seen and says so in forget_on_spill.
            const auto path = ctx.resolve("a.cpp");
            ctx.agent.files.record(path, "int a;\n", FileOp::read);
            auto out = ok(std::string(static_cast<std::size_t>(a.at("kb").as_int64()) * 1024, 'z'));
            out.forget_on_spill = {path};
            return lol::agent::ready(std::move(out)); // no coroutine lambda: nothing to outlive
        }}));
    LocalExecutor exec(r);
    auto ctx = h.ctx();
    (void)lol::test::run(h.io, exec.call("sized", json::object{{"kb", 4}}, ctx));
    CHECK(h.agent.files.seen(file));
    (void)lol::test::run(h.io, exec.call("sized", json::object{{"kb", 70}}, ctx));
    CHECK_FALSE(h.agent.files.seen(file));
}

TEST_CASE("executor: a cut result keeps its ends when the line breaks around the note fill the "
          "limit",
          "[tools][executor]") {
    // A long result without newlines: the head and tail filled every byte the note left, then the
    // two line breaks around the note pushed it past the limit and only the note was kept.
    const std::string text = std::string(50'000, 'a') + std::string(50'000, 'z');
    const auto note = [](std::size_t, std::size_t) { return std::string(100, '#'); };
    for (const std::size_t limit : {std::size_t{4096}, std::size_t{1000}}) {
        const auto out = lol::tools::keep_ends(text, limit, note);
        INFO(limit);
        CHECK(out.size() <= limit);
        CHECK(out.starts_with('a'));
        CHECK(out.ends_with('z'));
    }
}
