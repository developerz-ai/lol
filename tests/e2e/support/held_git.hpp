#pragma once

#include "lol.hpp"

#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>

namespace lol::e2e {

// A program of lol's (git, gh), first on its PATH. While hold() is on, a call whose arguments hold
// `what` waits; then it does `then`. Any other call goes to the real one. Held from the start.
class HeldProgram {
public:
    HeldProgram(LolWorld& world,
                std::string_view program,
                std::string_view what,
                std::string_view then)
        : dir_(world.home() / std::format("held-{}", program)) {
        std::filesystem::create_directories(dir_);
        const auto script = dir_ / program;
        std::ofstream(script) << std::format("#!/bin/sh\n"
                                             "case \" $* \" in *' {1} '*)\n"
                                             "  if [ -e '{0}/hold' ]; then touch '{0}/held'; fi\n"
                                             "  while [ -e '{0}/hold' ]; do sleep 0.02; done\n"
                                             "  {2} ;;\n"
                                             "esac\n"
                                             "exec /usr/bin/{3} \"$@\"\n",
                                             dir_.string(),
                                             what,
                                             then,
                                             program);
        std::filesystem::permissions(script, std::filesystem::perms::owner_all);
        world.set("PATH=" + dir_.string() + ":/usr/bin:/bin");
        hold();
    }

    void hold() const { std::ofstream(dir_ / "hold") << ""; }

    void release() const { std::filesystem::remove(dir_ / "hold"); }

    [[nodiscard]] bool held() const { return std::filesystem::exists(dir_ / "held"); }

private:
    std::filesystem::path dir_;
};

class HeldGit : public HeldProgram {
public:
    HeldGit(LolWorld& world, std::string_view what, std::string_view then = "exec /usr/bin/git")
        : HeldProgram(world, "git", what, std::string{then} + " \"$@\"") {}
};

} // namespace lol::e2e
