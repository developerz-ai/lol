#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

// Clickable output (10-ui § Scrollback): OSC 8 hyperlinks around the URLs, the `path:line`s and the
// PR numbers in a line, for a terminal known to handle them. The text stays as it is, so nothing
// that measures or cuts a line knows of them: they go on last, as the line is written.
namespace lol::ui {

// What the terminal does with a link.
struct LinkSupport {
    bool urls = false;
    bool files = false; // `file://` opens a file of this machine
    bool lines = false; // and goes to the line behind the `#`

    friend bool operator==(const LinkSupport&, const LinkSupport&) = default;
};

// `env` is getenv, or a test's. Unknown terminals get none: some print what they do not know.
[[nodiscard]] LinkSupport link_support(const std::function<const char*(const char*)>& env);

// Whether the terminal wraps its rows anew when the window becomes narrower. xterm, the Linux
// console and GNU screen cut them.
[[nodiscard]] bool wraps_anew(const std::function<const char*(const char*)>& env);

class Links {
public:
    Links() = default; // none: linked() changes nothing
    // Paths are relative to `cwd`, or to the repository around it.
    Links(LinkSupport support, const std::filesystem::path& cwd);

    // `#12` is this from now on: only what lol saw a forge say, never a number in a text alone.
    void learn(std::string name, std::string url);

    // `line`, plain or with colours, with its links.
    [[nodiscard]] std::string linked(std::string_view line) const;

private:
    [[nodiscard]] std::string target_of(std::string_view word) const;

    LinkSupport support_{};
    std::vector<std::filesystem::path> roots_;
    std::map<std::string, std::string, std::less<>> known_;
};

} // namespace lol::ui
