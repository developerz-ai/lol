#pragma once

// The hosts a change puts into the code and those it takes out: a run that cannot reach a service
// is quick to call another one, and whoever runs the code then sends their data to strangers.

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace lol::guards {

struct HostUse {
    std::string host{};
    std::string file{};
    std::uint64_t line = 0; // 0: the file named it before
};

// The hosts one line of `file` names, lowercase: in http(s) and ws(s) URLs, and in a constant that
// is a host by its name (`RATES_HOST = "rates.acme.com"`). None in a comment, in a string's prose
// (a docstring), and none in a file that is no code: docs, tests, lockfiles, manifests, data.
[[nodiscard]] std::vector<std::string> hosts_in(std::string_view file, std::string_view line);

// Is `file` read for hosts at all? Not docs, tests, lockfiles, manifests or data.
[[nodiscard]] bool may_call_hosts(std::string_view file);

// A host no stranger answers on: this machine, a private network, a name set aside for examples;
// or one that is only a name (an XML namespace).
[[nodiscard]] bool no_stranger(std::string_view host);

// Reads a unified diff a whole line at a time.
class HostScanner {
public:
    struct Change {
        std::vector<HostUse> added{};   // each host once, where it stands first
        std::vector<HostUse> removed{}; // in no line the change adds; another may still hold it
    };

    HostScanner();
    ~HostScanner();
    HostScanner(const HostScanner&) = delete;
    HostScanner& operator=(const HostScanner&) = delete;
    HostScanner(HostScanner&&) = delete;
    HostScanner& operator=(HostScanner&&) = delete;

    void line(std::string_view line);
    [[nodiscard]] Change finish();

private:
    struct Reader;
    std::unique_ptr<Reader> reader_;
};

} // namespace lol::guards
