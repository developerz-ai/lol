#pragma once

// The machine's Chrome or Chromium, headless, driven over the DevTools protocol on a pair of pipes
// (decision 018). One Browser is one process with its own temp profile, owned here: its
// own process group, the tree killed and the profile removed when the Browser goes. Pages open in
// tabs side by side (at most kTabs at once), each with a limit. Two uses:
// - web {urls, look}: a page as text (title, an outline of roles and names, console errors, failed
//   requests), then a screenshot.
// - fetch's fallback: a page that is blocked or builds itself with JavaScript, loaded for real and
//   read back as its rendered HTML.
// No stealth: `--headless=new` is the real browser; what still blocks it is a browser MCP's job.

#include "lol/tools/process.hpp"
#include "lol/tools/tool.hpp"
#include "lol/tools/web/limiter.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/json/array.hpp>

#include <chrono>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools::web {

struct Viewport {
    int width = 1280;
    int height = 800;
    bool mobile = false;
};

inline constexpr Viewport kDesktop{.width = 1280, .height = 800, .mobile = false};
inline constexpr Viewport kPhone{.width = 390, .height = 844, .mobile = true};

struct Look {
    std::string final_url;
    std::string title;
    std::string outline;             // one line per role "name", indented by nesting
    std::vector<std::string> errors; // console errors and uncaught exceptions
    std::vector<std::string> failed; // requests that failed or answered >= 400
    std::string png_base64;          // the screenshot
};

struct Rendered {
    std::string final_url;
    std::string html; // the DOM after the page's scripts ran
    int status = 0;   // the page's own answer; 0 = not seen
};

class Browser {
public:
    static constexpr std::size_t kTabs = 4;
    static constexpr std::chrono::milliseconds kPageLimit{20'000};

    struct Spec {
        std::filesystem::path exe;
        std::filesystem::path profile_dir; // created here, removed when the Browser goes
        SpawnHooks hooks{};
        std::vector<std::string> secret_env{};             // env variables the browser does not get
        std::chrono::milliseconds page_limit = kPageLimit; // one page: load, read, picture
        // Whose keys no cut line of what a page says goes through (Services::known()).
        const config::Scrubber* known = nullptr;
    };

    // Starts the browser and connects to it.
    [[nodiscard]] static boost::asio::awaitable<
        std::expected<std::unique_ptr<Browser>, std::string>>
    launch(Spec spec);

    Browser(const Browser&) = delete;
    Browser& operator=(const Browser&) = delete;
    Browser(Browser&&) = delete;
    Browser& operator=(Browser&&) = delete;
    // The tree killed (blocking, bounded) unless close() ran; the profile removed.
    ~Browser();

    // One page, ended at `deadline`: a look's whole limit, its browser's start included.
    [[nodiscard]] boost::asio::awaitable<std::expected<Look, std::string>>
    look(std::string url, Viewport viewport, std::chrono::steady_clock::time_point deadline);

    [[nodiscard]] boost::asio::awaitable<std::expected<Rendered, std::string>>
    render(std::string url);

    // Kills the tree without blocking a thread.
    boost::asio::awaitable<void> close();

    struct Impl;

private:
    explicit Browser(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> impl_;
};

// A Browser::Spec::profile_dir below <scratch>/web that no other browser has: the agents of a
// session look at pages side by side, and some providers give their calls the same ids.
[[nodiscard]] std::filesystem::path fresh_profile(const std::filesystem::path& scratch);

// Chrome or Chromium on PATH, then Playwright's download (what `npx playwright install chromium`
// puts in ~/.cache/ms-playwright); empty when there is none.
[[nodiscard]] std::filesystem::path find_browser();

// Can this run install what a browser needs: it is root, `sudo` works without a password, or, on
// macOS, neither is needed?
[[nodiscard]] boost::asio::awaitable<bool> has_root(SpawnHooks hooks,
                                                    std::vector<std::string> secret_env);

// Why there is no browser that runs, and the way out in one line, so an agent decides in one turn.
// Playwright's download alone is no way: it needs system libraries, which need root. Without it
// (`rooted`) no install is named: an agent put a browser together by hand, for 60 turns.
[[nodiscard]] std::string no_browser(std::string_view why = "no Chrome or Chromium",
                                     std::string_view fix = "install --with-deps chromium",
                                     bool rooted = true);

// The DevTools accessibility tree (Accessibility.getFullAXTree's `nodes`) as an outline: one line
// per node that has a role worth naming, at most `max` bytes. `known` as in Browser::Spec.
[[nodiscard]] std::string ax_outline(const boost::json::array& nodes,
                                     std::size_t max,
                                     const config::Scrubber* known = nullptr);

struct LookAt {
    std::string url;
    Viewport viewport;
};

// web with `urls` and `look`: what each of `pages` (at least one) showed as one tool result, the
// screenshots saved under <scratch>/web and the first four attached.
[[nodiscard]] boost::asio::awaitable<ToolResult> run_look(std::vector<LookAt> pages, Ctx& ctx);

} // namespace lol::tools::web
