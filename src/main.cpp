#include "lol/cli.hpp"
#include "lol/version.hpp"

#include <print>
#include <string_view>
#include <vector>

namespace {

template <class... Ts>
struct Overloaded : Ts... {
    using Ts::operator()...;
};

int not_built_yet(std::string_view what) {
    std::println(stderr, "lol: {} is not built yet (see docs/idea/13-roadmap.md)", what);
    return 1;
}

} // namespace

int main(int argc, char** argv) {
    const std::vector<std::string_view> args(argv + 1, argv + argc);
    const auto command = lol::cli::parse(args);
    if (!command) {
        std::println(stderr, "lol: {}", command.error().message);
        return 2;
    }
    return std::visit(Overloaded{
                          [](const lol::cli::Help&) {
                              std::print("{}", lol::cli::help_text());
                              return 0;
                          },
                          [](const lol::cli::Version&) {
                              std::println("lol {}", lol::kVersion);
                              return 0;
                          },
                          [](const lol::cli::Update&) { return not_built_yet("lol update"); },
                          [](const lol::cli::Init&) { return not_built_yet("lol init"); },
                          [](const lol::cli::Models&) { return not_built_yet("lol models"); },
                          [](const lol::cli::Run&) { return not_built_yet("the agent"); },
                      },
                      *command);
}
