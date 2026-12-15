#pragma once

// The request headers of a current desktop Chrome on Linux, in the order Chrome sends them
// (contracts § 3a): sites that sniff header order or the client hints see a browser.

#include "lol/tools/web/http.hpp"

namespace lol::tools::web {

// Navigation headers for a top-level document fetch.
[[nodiscard]] Headers chrome_headers();

// For JSON APIs (search backends): Chrome's UA and language, Accept: application/json.
[[nodiscard]] Headers api_headers();

} // namespace lol::tools::web
