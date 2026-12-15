#pragma once

#include <string>

namespace lol::ui {

enum class Code {
    io,       // a read or write on the terminal or a file failed
    not_tty,  // an interactive feature was asked for without a terminal
    invalid,  // input could not be parsed (a pulse reply, a key sequence)
    busy,     // a single-owner resource (the line editor) is already owned
    cancelled // the user backed out (Esc in a picker)
};

// The internal error shape of 15-contracts § 13: `lol: <message>` and, when known, `fix: <fix>`.
struct Error {
    Code code{};
    std::string message{};
    std::string fix{};
};

} // namespace lol::ui
