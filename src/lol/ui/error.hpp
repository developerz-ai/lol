#pragma once

#include <cstdint>
#include <string>

namespace lol::ui {

enum class Code : std::uint8_t {
    io,       // a read or write on the terminal or a file failed
    not_tty,  // an interactive feature was asked for without a terminal
    invalid,  // input could not be parsed (a pulse reply, a key sequence)
    busy,     // a single-owner resource (the line editor) is already owned
    cancelled // the user backed out (Esc in a picker)
};

// The internal error shape of 15-contracts § 13: `lol: <message>` and, when known, `fix: <fix>`.
// `{}` keeps GCC's -Wmissing-field-initializers quiet for designated initializers that
// leave fields out; clang-tidy calls it redundant.
// NOLINTBEGIN(readability-redundant-member-init)
struct Error {
    Code code{};
    std::string message{};
    std::string fix{};
};

// NOLINTEND(readability-redundant-member-init)

} // namespace lol::ui
