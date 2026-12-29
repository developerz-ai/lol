#pragma once

// Where each platform keeps what lol looks for. See process.hpp for the rule.

#include <array>
#include <string_view>

namespace lol::os {

#if defined(__APPLE__)

// The machine's shared temp dir by its real name: /tmp is a symlink here.
inline constexpr const char* kTmp = "/private/tmp";

// Browsers that are not on PATH.
inline constexpr std::array<std::string_view, 2> kBrowsers{
    "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
    "/Applications/Chromium.app/Contents/MacOS/Chromium",
};

// Playwright's downloads below $HOME, and the program in each `chromium-<n>/`.
inline constexpr std::string_view kPlaywrightCache = "Library/Caches/ms-playwright";
inline constexpr std::array<std::string_view, 3> kPlaywrightChrome{
    "chrome-mac-arm64/Google Chrome for Testing.app/Contents/MacOS/Google Chrome for Testing",
    "chrome-mac-arm64/Chromium.app/Contents/MacOS/Chromium",
    "chrome-mac/Chromium.app/Contents/MacOS/Chromium",
};
inline constexpr bool kBrowserNeedsRoot = false; // `playwright install` finds all it needs

// Opens a link in the user's browser, and what in the environment says there is a screen for it.
inline constexpr std::string_view kOpener = "open";
inline constexpr std::array<const char*, 0> kScreens{}; // a Mac has one

// Below $HOME, the user-level MCP servers of VS Code.
inline constexpr std::string_view kVsCodeMcp = "Library/Application Support/Code/User/mcp.json";

#else

inline constexpr const char* kTmp = "/tmp";

inline constexpr std::array<std::string_view, 0> kBrowsers{};

inline constexpr std::string_view kPlaywrightCache = ".cache/ms-playwright";
inline constexpr std::array<std::string_view, 2> kPlaywrightChrome{
    "chrome-linux64/chrome",
    "chrome-linux/chrome",
};
inline constexpr bool kBrowserNeedsRoot = true; // the system libraries it links to

inline constexpr std::string_view kOpener = "xdg-open";
inline constexpr std::array<const char*, 2> kScreens{"WAYLAND_DISPLAY", "DISPLAY"};

inline constexpr std::string_view kVsCodeMcp = ".config/Code/User/mcp.json";

#endif

} // namespace lol::os
