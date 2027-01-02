#include "lol/config/scrub.hpp"
#include "lol/os/places.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/executor.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/web/look.hpp"

#include "support/cdp_fakes.hpp"
#include "support/fake_key.hpp"
#include "support/net_fakes.hpp"
#include "support/process_state.hpp"
#include "support/tools_fakes.hpp"
#include <unistd.h>

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/post.hpp>
#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>

using namespace lol;
using namespace std::chrono_literals;

namespace {

using lol::test::FakeDevTools;

std::string slurp(const std::filesystem::path& p) {
    const std::ifstream f(p);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// What a look leaves behind: the process group it started, and its profile directory.
struct Traces {
    std::atomic<pid_t> group{0};

    tools::SpawnHooks hooks() {
        return {.on_spawn =
                    [this](pid_t pgid, std::string_view) {
                        group = pgid;
                        return std::uint64_t{1};
                    },
                .on_exit = [](std::uint64_t) {}};
    }
};

// Launch, one look, close: what run_look does.
boost::asio::awaitable<std::expected<tools::web::Look, std::string>>
look_once(tools::web::Browser::Spec spec, std::string url, tools::web::Viewport viewport) {
    const auto deadline = std::chrono::steady_clock::now() + spec.page_limit; // one for the look
    auto browser = co_await tools::web::Browser::launch(std::move(spec));
    if (!browser) {
        co_return std::unexpected(browser.error());
    }
    auto got = co_await (*browser)->look(std::move(url), viewport, deadline);
    co_await (*browser)->close();
    co_return got;
}

// A browser script in `dir` that does `before` (shell), then speaks for `devtools`.
std::filesystem::path browser_script(const std::filesystem::path& dir,
                                     const FakeDevTools& devtools,
                                     std::string_view before) {
    const auto path = dir / "chromium";
    std::ofstream f(path);
    f << "#!/bin/sh\n" << before << "\n" << devtools.pass_through() << "\n";
    f.close();
    std::filesystem::permissions(path, std::filesystem::perms::owner_all);
    return path;
}

void check_nothing_left(const Traces& traces, const std::filesystem::path& profile) {
    REQUIRE(traces.group.load() > 0);
    CHECK(tools::group_members(traces.group.load()).empty());
    CHECK(tools::zombie_children().empty());
    CHECK_FALSE(std::filesystem::exists(profile));
}

} // namespace

namespace {

constexpr const char* kNoneHere =
    ": no browser can run on this machine, so do not try to get one: go on without, and say in "
    "your report that nobody has seen the pages";

// A `sudo` in `dir` that works without a password, or asks for one. Can the run install a browser
// then?
bool sudo_there(const lol::test::TempDir& dir, bool works) {
    const auto exe =
        test::put(dir,
                  "sudo",
                  works ? "#!/bin/sh\n[ \"$*\" = '-n true' ]\n"
                        : "#!/bin/sh\necho 'sudo: a password is required' >&2\nexit 1\n");
    std::filesystem::permissions(exe, std::filesystem::perms::owner_all);
    return works || ::geteuid() == 0 || !lol::os::kBrowserNeedsRoot;
}

} // namespace

TEST_CASE("look: the page as text first, then the picture, and nothing left behind",
          "[tools][web][look]") {
    lol::test::TempDir dir;
    FakeDevTools devtools;
    Traces traces;
    boost::asio::io_context ioc;
    const auto profile = dir.path() / "profile";
    auto got = lol::test::net::run(
        ioc,
        look_once(
            {.exe = devtools.browser(dir.path()), .profile_dir = profile, .hooks = traces.hooks()},
            "http://127.0.0.1:1/",
            tools::web::kDesktop));
    REQUIRE(got.has_value());
    CHECK(got->title == "Shop");
    CHECK(got->final_url == "http://127.0.0.1:1/cart");
    CHECK(got->outline == "heading \"Cart\" level=1\n"
                          "button \"Pay\"\n"
                          "textbox \"Email\" value=\"a@b.c\"\n"
                          "text \"Total: 3 items\"");
    CHECK(got->errors == std::vector<std::string>{"cart failed", "TypeError: total is undefined"});
    CHECK(got->failed ==
          std::vector<std::string>{"net::ERR_CONNECTION_REFUSED http://127.0.0.1:1/app.js",
                                   "404 http://127.0.0.1:1/a.css"});
    CHECK(got->png_base64 == "iVBORw0KGgo=");
    const auto argv = slurp(dir.path() / "argv");
    CHECK(argv.find("--user-data-dir=" + profile.string() + "\n") != std::string::npos);
    CHECK(argv.find("--remote-debugging-pipe\n") != std::string::npos);
    CHECK(argv.find("--headless=new\n") != std::string::npos);
    bool sized = false;
    for (const auto& call : devtools.calls()) {
        if (call.at("method") == "Emulation.setDeviceMetricsOverride") {
            sized =
                call.at("params").at("width") == 1280 && call.at("params").at("mobile") == false;
        }
    }
    CHECK(sized);
    check_nothing_left(traces, profile);
}

TEST_CASE("look: phone width is a mobile viewport", "[tools][web][look]") {
    lol::test::TempDir dir;
    FakeDevTools devtools;
    boost::asio::io_context ioc;
    auto got = lol::test::net::run(
        ioc,
        look_once({.exe = devtools.browser(dir.path()), .profile_dir = dir.path() / "profile"},
                  "http://127.0.0.1:1/",
                  tools::web::kPhone));
    REQUIRE(got.has_value());
    bool phone = false;
    for (const auto& call : devtools.calls()) {
        if (call.at("method") == "Emulation.setDeviceMetricsOverride") {
            phone = call.at("params").at("width") == 390 && call.at("params").at("mobile") == true;
        }
    }
    CHECK(phone);
}

TEST_CASE("look: the machine's own browser reads a page and draws it", "[tools][web][look][slow]") {
    const auto exe = tools::web::find_browser();
    if (exe.empty()) {
        SKIP("no Chrome or Chromium on this machine");
    }
    const lol::test::net::FakeServer server([](const lol::test::net::Received&) {
        return lol::test::net::Script{lol::test::net::Send{lol::test::net::http_response(
            200, "<title>Shop</title><h1>Cart</h1><button>Pay</button>")}};
    });
    lol::test::TempDir dir;
    Traces traces;
    boost::asio::io_context ioc;
    const auto profile = dir.path() / "profile";
    const auto got = lol::test::net::run(
        ioc,
        look_once({.exe = exe, .profile_dir = profile, .hooks = traces.hooks(), .page_limit = 60s},
                  server.url(),
                  tools::web::kDesktop));
    INFO((got ? "" : got.error()));
    REQUIRE(got.has_value());
    CHECK(got->title == "Shop");
    CHECK(got->outline.contains("heading \"Cart\""));
    CHECK(got->outline.contains("button \"Pay\""));
    CHECK(got->png_base64.starts_with("iVBORw0KGgo"));
    check_nothing_left(traces, profile);
}

TEST_CASE("look: a browser that exits at once says what it printed", "[tools][web][look]") {
    lol::test::TempDir dir;
    FakeDevTools devtools;
    Traces traces;
    boost::asio::io_context ioc;
    const auto profile = dir.path() / "profile";
    auto got = lol::test::net::run(ioc,
                                   look_once({.exe = devtools.browser(dir.path(), "chromium", true),
                                              .profile_dir = profile,
                                              .hooks = traces.hooks()},
                                             "http://127.0.0.1:1/",
                                             tools::web::kDesktop));
    REQUIRE_FALSE(got.has_value());
    CHECK(got.error().starts_with("chrome: exited before it opened a page: "));
    CHECK(got.error().find("cannot open display") != std::string::npos);
    check_nothing_left(traces, profile);
}

TEST_CASE("look: a browser's last words have no key that went over several lines",
          "[tools][web][look]") {
    // Failure first: its line breaks were blanks before anybody looked for one.
    const config::Scrubber known{std::vector<std::string>{std::string(lol::test::kWideKey)}};
    lol::test::TempDir dir;
    Traces traces;
    boost::asio::io_context ioc;
    const auto exe =
        test::put(dir,
                  "chromium",
                  std::format("#!/bin/sh\necho 'a\n{}\nb' >&2\nexit 1\n", lol::test::kWideKey));
    std::filesystem::permissions(exe, std::filesystem::perms::owner_all);
    const auto got = lol::test::net::run(ioc,
                                         look_once({.exe = exe,
                                                    .profile_dir = dir.path() / "profile",
                                                    .hooks = traces.hooks(),
                                                    .known = &known},
                                                   "http://127.0.0.1:1/",
                                                   tools::web::kDesktop));
    REQUIRE_FALSE(got.has_value());
    CHECK(got.error() ==
          std::format("chrome: exited before it opened a page: a {} b", config::kRedacted));
}

TEST_CASE("look: a browser whose system libraries are missing says which, and the way out",
          "[tools][web][look]") {
    // As the loader prints it: Playwright's download on a machine without them.
    const auto line = GENERATE(as<std::string>(),
                               "chrome: error while loading shared libraries: libglib-2.0.so.0: "
                               "cannot open shared object file: No such file or directory",
                               "Error loading shared library libglib-2.0.so.0: No such file or "
                               "directory (needed by chrome)");
    lol::test::TempDir bin;
    const auto exe = test::put(bin, "chromium", "#!/bin/sh\necho '" + line + "' >&2\nexit 127\n");
    std::filesystem::permissions(exe, std::filesystem::perms::owner_all);
    const bool rooted = sudo_there(bin, GENERATE(true, false));
    const lol::test::ScopedEnv env{{"PATH", bin.path().c_str()}};
    test::ToolHarness h;
    const auto r = h.call(
        tools::web_tool(),
        boost::json::parse(R"({"urls":["http://127.0.0.1:1/"],"look":"desktop"})").as_object());
    CHECK(r.is_error);
    CHECK(r.content == "## http://127.0.0.1:1/\nerror: " +
                           tools::web::no_browser(
                               "chrome cannot start: " + line, "install-deps chromium", rooted));
}

TEST_CASE("look: a page that never loads stops at the limit and kills the browser",
          "[tools][web][look]") {
    lol::test::TempDir dir;
    FakeDevTools devtools({.answer_navigate = false});
    Traces traces;
    boost::asio::io_context ioc;
    const auto profile = dir.path() / "profile";
    auto got = lol::test::net::run(ioc,
                                   look_once({.exe = devtools.browser(dir.path()),
                                              .profile_dir = profile,
                                              .hooks = traces.hooks(),
                                              .page_limit = 1s},
                                             "http://127.0.0.1:1/",
                                             tools::web::kDesktop));
    REQUIRE_FALSE(got.has_value());
    CHECK(got.error() == "chrome: http://127.0.0.1:1/ did not finish loading within 1 s");
    check_nothing_left(traces, profile);
}

TEST_CASE("look: a page that stands still in an alert() is let go on", "[tools][web][look]") {
    lol::test::TempDir dir;
    const auto asked = dir.path() / "navigated";
    FakeDevTools devtools(
        {.answer_navigate = false, .on_navigate = [&asked] { std::ofstream(asked) << "yes"; }});
    // Once the page is asked for, the browser says that it opened a dialog.
    const auto exe = browser_script(
        dir.path(),
        devtools,
        std::format(
            R"((while [ ! -e '{}' ]; do sleep 0.02; done; printf '%s\0' )"
            R"('{{"method":"Page.javascriptDialogOpening","params":{{}},"sessionId":"S1"}}' >&4) &)",
            asked.string()));
    Traces traces;
    boost::asio::io_context ioc;
    const auto profile = dir.path() / "profile";
    const auto got = lol::test::net::run(
        ioc,
        look_once({.exe = exe, .profile_dir = profile, .hooks = traces.hooks(), .page_limit = 2s},
                  "http://127.0.0.1:1/",
                  tools::web::kDesktop));
    CHECK_FALSE(got.has_value()); // this fake loads nothing: the answer is what is asked for
    const auto calls = devtools.calls();
    const auto answer = std::ranges::find_if(
        calls, [](const auto& c) { return c.at("method") == "Page.handleJavaScriptDialog"; });
    REQUIRE(answer != calls.end());
    CHECK(answer->at("sessionId") == "S1");
    CHECK(answer->at("params").at("accept") == true);
    check_nothing_left(traces, profile);
}

TEST_CASE("look: a cancelled look kills the browser and removes its profile",
          "[tools][web][look]") {
    lol::test::TempDir dir;
    boost::asio::io_context ioc;
    boost::asio::cancellation_signal cancel;
    FakeDevTools devtools({.answer_navigate = false, .on_navigate = [&ioc, &cancel] {
                               boost::asio::post(ioc, [&cancel] {
                                   cancel.emit(boost::asio::cancellation_type::terminal);
                               });
                           }});
    Traces traces;
    const auto profile = dir.path() / "profile";
    std::exception_ptr error;
    bool finished = false;
    boost::asio::co_spawn(
        ioc,
        look_once(
            {.exe = devtools.browser(dir.path()), .profile_dir = profile, .hooks = traces.hooks()},
            "http://127.0.0.1:1/",
            tools::web::kDesktop),
        boost::asio::bind_cancellation_slot(cancel.slot(), [&](std::exception_ptr e, const auto&) {
            error = std::move(e);
            finished = true;
        }));
    ioc.run();
    CHECK(finished);
    check_nothing_left(traces, profile);
}

TEST_CASE("look: the outline names roles, skips what is hidden and repeats no name",
          "[tools][web][look]") {
    const auto nodes = boost::json::parse(R"([
        {"nodeId":"1","role":{"value":"RootWebArea"},"childIds":["2","4"]},
        {"nodeId":"2","parentId":"1","role":{"value":"link"},"name":{"value":"Docs"},"childIds":["3"]},
        {"nodeId":"3","parentId":"2","role":{"value":"StaticText"},"name":{"value":"Docs"}},
        {"nodeId":"4","parentId":"1","role":{"value":"navigation"},"childIds":["5"]},
        {"nodeId":"5","parentId":"4","role":{"value":"link"},"name":{"value":"Home"}}
    ])")
                           .as_array();
    CHECK(tools::web::ax_outline(nodes, 1024) == "link \"Docs\"\nnavigation\n  link \"Home\"");
    CHECK(tools::web::ax_outline(nodes, 16) == "link \"Docs\"\n[outline cut at 0 KB]");
}

TEST_CASE("look: the way to a browser names who can take it", "[tools][web][look]") {
    CHECK(
        tools::web::no_browser() ==
        (lol::os::kBrowserNeedsRoot
             ? "no Chrome or Chromium: as root, npx playwright install --with-deps chromium; "
               "without root, use a browser MCP tool if you have one, else go on without a "
               "browser and say so in your report"
             : "no Chrome or Chromium: npx playwright install --with-deps chromium; or use a "
               "browser MCP tool if you have one, else go on without a browser and say so in your "
               "report"));
    CHECK(tools::web::no_browser("chrome cannot start", "install-deps chromium", false) ==
          std::string("chrome cannot start") + kNoneHere);
}

TEST_CASE("web look: no browser on the machine says how to get one, if anybody can",
          "[tools][web][look]") {
    if (std::ranges::any_of(lol::os::kBrowsers,
                            [](std::string_view app) { return std::filesystem::exists(app); })) {
        SKIP("a browser is in /Applications, which no PATH hides");
    }
    lol::test::TempDir empty;
    // Without root an agent put one together by hand, library by library: 60 turns.
    const bool rooted = sudo_there(empty, GENERATE(true, false));
    const lol::test::ScopedEnv env{{"PATH", empty.path().c_str()}, {"HOME", empty.path().c_str()}};
    test::ToolHarness h;
    const auto r = h.call(
        tools::web_tool(),
        boost::json::parse(R"({"urls":["http://127.0.0.1:1/"],"look":"desktop"})").as_object());
    CHECK(r.is_error);
    CHECK(r.content == "web: " + tools::web::no_browser("no Chrome or Chromium",
                                                        "install --with-deps chromium",
                                                        rooted));
}

TEST_CASE("web look: several pages in one call, their pictures with them", "[tools][web][look]") {
    lol::test::TempDir bin;
    FakeDevTools devtools;
    (void)devtools.browser(bin.path(), "chromium");
    const lol::test::ScopedEnv env{{"PATH", bin.path().c_str()}};
    test::ToolHarness h;
    // Refused until v1.11: a turn lost for every agent that asked for two.
    const auto two =
        h.call(tools::web_tool(),
               boost::json::parse(R"({"urls":["127.0.0.1:1/a","127.0.0.1:1/b"],"look":"desktop"})")
                   .as_object());
    REQUIRE_FALSE(two.is_error);
    CAPTURE(two.content); // in the order asked for, each where its address led
    CHECK(two.content.starts_with("## http://127.0.0.1:1/acart\ntitle: Shop\n"));
    CHECK(two.content.contains("\n\n## http://127.0.0.1:1/bcart\ntitle: Shop\n"));
    CHECK(two.image.has_value());
    CHECK(two.more_images.size() == 1);
    CHECK(two.content.size() < tools::kResultCapBytes);

    const auto five = h.call(tools::web_tool(),
                             boost::json::parse(R"({"urls":["a.example/1","a.example/2",
                                 "a.example/3","a.example/4","a.example/5"],"look":"phone"})")
                                 .as_object());
    REQUIRE_FALSE(five.is_error);
    CHECK(five.more_images.size() == 3); // the fifth is on disk, and the text says how to see it
    CHECK(five.content.ends_with(".png (not shown here: `read` it)"));

    const auto both =
        h.call(tools::web_tool(),
               boost::json::parse(R"({"urls":["a.example"],"look":"both"})").as_object());
    REQUIRE_FALSE(both.is_error);
    CHECK(both.content.contains("viewport: 1280×800\n"));
    CHECK(both.content.contains("viewport: 390×844 (phone)\n"));
    CHECK(both.more_images.size() == 1);

    // One page twice: the second picture took the first one's file.
    const auto twice = h.call(
        tools::web_tool(),
        boost::json::parse(R"({"urls":["a.example","a.example"],"look":"desktop"})").as_object());
    REQUIRE_FALSE(twice.is_error);
    CAPTURE(twice.content);
    const auto file_after = [&twice](std::size_t from) {
        const auto at = twice.content.find("\nscreenshot: ", from);
        REQUIRE(at != std::string::npos);
        return twice.content.substr(at, twice.content.find('\n', at + 1) - at);
    };
    CHECK(file_after(0) != file_after(twice.content.rfind("\n## ")));

    // `true`, as a model sends it, is one size: the desktop's (decision 018).
    tools::Registry registry;
    REQUIRE(registry.add(tools::web_tool()));
    tools::LocalExecutor exec{registry};
    const auto yes =
        h.call(exec, "web", boost::json::parse(R"({"urls":["a.example"],"look":true})"));
    REQUIRE_FALSE(yes.is_error);
    CHECK(yes.content.contains("viewport: 1280×800\n"));
    CHECK_FALSE(yes.content.contains("(phone)"));
}

TEST_CASE("web look: a second look under the same call id leaves the first one's picture alone",
          "[tools][web][look]") {
    // Some providers number the calls of each reply anew: the picture from before a change became
    // the one from after it. Two agents that looked at one page at once shared a profile, too.
    lol::test::TempDir bin;
    FakeDevTools devtools;
    (void)devtools.browser(bin.path(), "chromium");
    const lol::test::ScopedEnv env{{"PATH", bin.path().c_str()}};
    test::ToolHarness h;
    h.agent.name = "main";

    struct Seen {
        std::filesystem::path picture;
        std::string profile;
    };

    const auto look = [&] {
        h.calls = 0;
        const auto r =
            h.call(tools::web_tool(),
                   boost::json::parse(R"({"urls":["a.example"],"look":"desktop"})").as_object());
        const auto line_after = [](const std::string& text, std::string_view word) {
            const auto at = text.find(word);
            REQUIRE(at != std::string::npos);
            const auto from = at + word.size();
            return text.substr(from, text.find('\n', from) - from);
        };
        return Seen{.picture = line_after(r.content, "\nscreenshot: "),
                    .profile = line_after(slurp(bin.path() / "argv"), "--user-data-dir=")};
    };
    const auto before = look();
    std::ofstream(before.picture) << "as the page was";
    const auto after = look();
    CHECK(slurp(before.picture) == "as the page was");
    CHECK(slurp(after.picture).starts_with("\x89PNG"));
    CHECK(after.picture == h.dir / "tmp/lol/web/main-call_1-2.png");
    CHECK(before.profile != after.profile);
}

TEST_CASE("web look: through the tool, the text then the picture", "[tools][web][look]") {
    lol::test::TempDir bin;
    FakeDevTools devtools;
    (void)devtools.browser(bin.path(), "chromium");
    const lol::test::ScopedEnv env{{"PATH", bin.path().c_str()}};
    test::ToolHarness h;
    const auto r = h.call( // the URL as typed in a browser
        tools::web_tool(),
        boost::json::parse(R"({"urls":["127.0.0.1:1/"],"look":"phone"})").as_object());
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content.starts_with("## http://127.0.0.1:1/cart\ntitle: Shop\nviewport: 390×844 "
                                "(phone)\n\noutline:\nheading \"Cart\" level=1\n"));
    CHECK(r.content.find("\nconsole errors:\n- cart failed\n- TypeError: total is undefined\n") !=
          std::string::npos);
    CHECK(r.content.find("\nfailed requests:\n- net::ERR_CONNECTION_REFUSED "
                         "http://127.0.0.1:1/app.js\n- 404 http://127.0.0.1:1/a.css\n") !=
          std::string::npos);
    CHECK(r.content.find("\nscreenshot: ") != std::string::npos);
    const auto image = test::must(r.image);
    CHECK(image.media_type == "image/png");
    CHECK(image.base64 == "iVBORw0KGgo=");
}

TEST_CASE("look: the browser's start counts against the one limit of the look",
          "[tools][web][look]") {
    lol::test::TempDir dir;
    FakeDevTools devtools({.load_delay = 400ms});
    Traces traces;
    boost::asio::io_context ioc;
    const auto profile = dir.path() / "profile";
    // Each part alone is under the limit; together they are not.
    auto got =
        lol::test::net::run(ioc,
                            look_once({.exe = browser_script(dir.path(), devtools, "sleep 0.4"),
                                       .profile_dir = profile,
                                       .hooks = traces.hooks(),
                                       .page_limit = 600ms},
                                      "http://127.0.0.1:1/",
                                      tools::web::kDesktop));
    REQUIRE_FALSE(got.has_value());
    CHECK(got.error().find("did not finish loading") != std::string::npos);
    check_nothing_left(traces, profile);
}

TEST_CASE("look: a profile path that already exists is refused and left as it was",
          "[tools][web][look]") {
    lol::test::TempDir dir;
    FakeDevTools devtools;
    boost::asio::io_context ioc;
    const auto profile = dir.path() / "profile";
    std::filesystem::create_directories(profile);
    std::ofstream(profile / "keep") << "not the browser's";
    auto got =
        lol::test::net::run(ioc,
                            look_once({.exe = devtools.browser(dir.path()), .profile_dir = profile},
                                      "http://127.0.0.1:1/",
                                      tools::web::kDesktop));
    REQUIRE_FALSE(got.has_value());
    CHECK(got.error().starts_with("chrome: " + profile.string() + ": "));
    CHECK(slurp(profile / "keep") == "not the browser's");
    CHECK(devtools.calls().empty()); // no browser ran on it
}

TEST_CASE("look: a cancelled look of a browser that never stops printing leaves nothing",
          "[tools][web][look]") {
    // The output reader may have a read completed when the Browser goes: it owns its pipe.
    lol::test::TempDir dir;
    boost::asio::io_context ioc;
    boost::asio::cancellation_signal cancel;
    FakeDevTools devtools({.answer_navigate = false, .on_navigate = [&ioc, &cancel] {
                               boost::asio::post(ioc, [&cancel] {
                                   cancel.emit(boost::asio::cancellation_type::terminal);
                               });
                           }});
    Traces traces;
    const auto profile = dir.path() / "profile";
    bool finished = false;
    boost::asio::co_spawn(
        ioc,
        look_once({.exe = browser_script(dir.path(), devtools, "yes noise >&2 &"),
                   .profile_dir = profile,
                   .hooks = traces.hooks()},
                  "http://127.0.0.1:1/",
                  tools::web::kDesktop),
        boost::asio::bind_cancellation_slot(
            cancel.slot(), [&](const std::exception_ptr&, const auto&) { finished = true; }));
    ioc.run();
    CHECK(finished);
    check_nothing_left(traces, profile);
}

TEST_CASE("look: a browser that never closes its tab still ends the look, at the limit",
          "[tools][web][look]") {
    lol::test::TempDir dir;
    FakeDevTools devtools({.answer_navigate = false, .answer_close = false});
    Traces traces;
    boost::asio::io_context ioc;
    const auto profile = dir.path() / "profile";
    const auto start = std::chrono::steady_clock::now();
    auto got = lol::test::net::run(ioc,
                                   look_once({.exe = devtools.browser(dir.path()),
                                              .profile_dir = profile,
                                              .hooks = traces.hooks(),
                                              .page_limit = 1s},
                                             "http://127.0.0.1:1/",
                                             tools::web::kDesktop));
    REQUIRE_FALSE(got.has_value());
    CHECK(got.error() == "chrome: http://127.0.0.1:1/ did not finish loading within 1 s");
    CHECK(std::chrono::steady_clock::now() - start < 5s);
    check_nothing_left(traces, profile);
}

TEST_CASE("look: a request that redirects and then fails names where it went",
          "[tools][web][look]") {
    lol::test::TempDir dir;
    FakeDevTools devtools({.redirect_to = "http://127.0.0.1:1/moved.js"});
    boost::asio::io_context ioc;
    auto got = lol::test::net::run(
        ioc,
        look_once({.exe = devtools.browser(dir.path()), .profile_dir = dir.path() / "profile"},
                  "http://127.0.0.1:1/",
                  tools::web::kDesktop));
    REQUIRE(got.has_value());
    REQUIRE_FALSE(got->failed.empty());
    CHECK(got->failed.front() == "net::ERR_CONNECTION_REFUSED http://127.0.0.1:1/moved.js");
}

TEST_CASE("look: a login in a URL is told to Chrome and is in nothing that is said of it",
          "[tools][web][look]") {
    lol::test::TempDir bin;
    FakeDevTools devtools({.redirect_to = "http://ci:letmein@127.0.0.1:1/moved.js"});
    (void)devtools.browser(bin.path(), "chromium");
    const lol::test::ScopedEnv env{{"PATH", bin.path().c_str()}};
    test::ToolHarness h;
    const auto r = h.call(
        tools::web_tool(),
        {{"urls", boost::json::array{"http://ci:letmein@127.0.0.1:1/"}}, {"look", "desktop"}});
    INFO(r.content);
    REQUIRE_FALSE(r.is_error);
    CHECK_FALSE(r.content.contains("letmein"));
    CHECK(r.content.starts_with("## http://127.0.0.1:1/cart\n"));
    CHECK(r.content.contains("- net::ERR_CONNECTION_REFUSED http://127.0.0.1:1/moved.js\n"));
    CHECK(r.content.contains("- 404 http://127.0.0.1:1/a.css\n"));
    const auto calls = devtools.calls();
    CHECK(std::ranges::any_of(calls, [](const auto& c) {
        return c.at("method") == "Page.navigate" &&
               c.at("params").at("url") == "http://ci:letmein@127.0.0.1:1/";
    }));
}

TEST_CASE("look: a page that never loads is named without its login", "[tools][web][look]") {
    lol::test::TempDir dir;
    FakeDevTools devtools({.answer_navigate = false});
    boost::asio::io_context ioc;
    auto got = lol::test::net::run(ioc,
                                   look_once({.exe = devtools.browser(dir.path()),
                                              .profile_dir = dir.path() / "profile",
                                              .page_limit = 1s},
                                             "http://ci:letmein@127.0.0.1:1/",
                                             tools::web::kDesktop));
    REQUIRE_FALSE(got.has_value());
    CHECK(got.error() == "chrome: http://127.0.0.1:1/ did not finish loading within 1 s");
}

TEST_CASE("look: a browser that does not start names its page without the login",
          "[tools][web][look]") {
    lol::test::TempDir bin;
    const FakeDevTools devtools;
    (void)devtools.browser(bin.path(), "chromium", true);
    const lol::test::ScopedEnv env{{"PATH", bin.path().c_str()}};
    test::ToolHarness h;
    const auto r = h.call(
        tools::web_tool(),
        {{"urls", boost::json::array{"http://ci:letmein@127.0.0.1:1/"}}, {"look", "desktop"}});
    CHECK(r.is_error);
    CHECK(r.content.starts_with("## http://127.0.0.1:1/\nerror: chrome"));
    CHECK_FALSE(r.content.contains("letmein"));
}
