#pragma once

// The receipt a PR body ends with (contracts § 3b): the checks of this run as lol recorded them,
// so a reviewer who was not there need not take the model's word.

#include "lol/tools/forge/gh.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/tool.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace lol::tools::forge {

// At most this many rows, in the order given (the full gate first); the rest is counted.
inline constexpr std::size_t kReceiptRows = 8;

// A collapsed table between two markers. Empty when there is no check. A command that may not go
// on a public page (guards::scan_public_text) keeps its row, without its text.
[[nodiscard]] std::string render_receipt(std::span<const CheckRecord> checks,
                                         const config::Scrubber* known = nullptr);

// `body` with this receipt in the place of the one it holds, else at its end; an empty receipt
// takes the old one out. Every other byte stays.
[[nodiscard]] std::string with_receipt(std::string_view body, std::string_view receipt);

// Brings the receipt of a PR up to date with the record: only one of the gh login's own, and only
// when the record says something new. What went wrong, in words for the result; empty when nothing
// did. Never a reason to fail the call that asked.
[[nodiscard]] boost::asio::awaitable<std::string>
refresh_receipt(GhRunner& gh, std::int64_t pr, const Ctx& ctx);

} // namespace lol::tools::forge
