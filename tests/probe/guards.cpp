// bin/fuzz-guards asks this what the guard on the user's uncommitted work says to a command, then
// runs it for real. argv: the checkout. Input, each ended by \x1e: first the user's files, by \x1f
// (`u` or `t` for untracked or tracked, then the path), then commands. A line for each command: `-`
// (it may run) or `R` and the refusal.

#include "lol/guards/guards.hpp"

#include "lol/guards/user_work.hpp"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <span>
#include <sstream>
#include <string>
#include <variant>

int main(int argc, char** argv) {
    const std::span args(argv, static_cast<std::size_t>(argc));
    if (args.size() != 2) {
        std::cerr << "usage: lol_guard_probe <checkout>\n";
        return 64;
    }
    lol::guards::UserWork work;
    work.root = std::filesystem::canonical(args[1]);
    std::string text;
    std::getline(std::cin, text, '\x1e');
    std::istringstream files(text);
    for (std::string file; std::getline(files, file, '\x1f');) {
        work.files.push_back({.path = file.substr(1), .hash = 1, .untracked = file[0] == 'u'});
    }
    while (std::getline(std::cin, text, '\x1e')) {
        const auto verdict = lol::guards::inspect_command(text,
                                                          {.repo_root = work.root,
                                                           .cwd = work.root,
                                                           .scratch = work.root / "tmp" / "lol",
                                                           .user_work = &work});
        const auto* const refused = std::get_if<lol::guards::Redirect>(&verdict);
        auto said = refused == nullptr ? std::string("-") : "R " + refused->message;
        std::ranges::replace(said, '\n', ' ');
        std::cout << said << std::endl; // the reader waits for each
    }
    return 0;
}
