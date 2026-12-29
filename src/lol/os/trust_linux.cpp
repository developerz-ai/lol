#include "lol/os/trust.hpp"

#if defined(__linux__)

namespace lol::os {

std::expected<std::vector<TrustRecord>, std::string> trust_records() {
    return {};
}

} // namespace lol::os

#endif
