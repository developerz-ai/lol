// A minimal MCP stdio server (JSON-RPC 2.0, one message per line) for the e2e tests. It
// answers initialize, tools/list (one tool, `ping`) and tools/call. With --linger it keeps
// running after stdin closes, like a sloppy real server: only a kill stops it, which is what
// the zero-leftovers test needs to prove lol kills it.
#include <unistd.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

namespace {

// The raw JSON text of "id" (a number or a string), or empty for a notification.
std::string id_of(std::string_view line) {
    const auto key = line.find("\"id\"");
    if (key == std::string_view::npos) {
        return {};
    }
    auto at = line.find(':', key);
    if (at == std::string_view::npos) {
        return {};
    }
    ++at;
    while (at < line.size() && line[at] == ' ') {
        ++at;
    }
    auto end = at;
    if (end < line.size() && line[end] == '"') {
        end = line.find('"', end + 1);
        end = end == std::string_view::npos ? line.size() : end + 1;
    } else {
        while (end < line.size() && line[end] != ',' && line[end] != '}') {
            ++end;
        }
    }
    return std::string{line.substr(at, end - at)};
}

void reply(const std::string& id, std::string_view result) {
    std::printf("{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":%.*s}\n",
                id.c_str(),
                static_cast<int>(result.size()),
                result.data());
    std::fflush(stdout);
}

} // namespace

int main(int argc, char** argv) {
    const bool linger = argc > 1 && std::string_view{argv[1]} == "--linger";
    char* buf = nullptr;
    std::size_t cap = 0;
    while (::getline(&buf, &cap, stdin) >= 0) {
        const std::string line{buf};
        const auto id = id_of(line);
        if (id.empty()) {
            continue; // notification
        }
        if (line.find("\"initialize\"") != std::string::npos) {
            reply(id,
                  R"({"protocolVersion":"2025-06-18","capabilities":{"tools":{}},)"
                  R"("serverInfo":{"name":"fake","version":"1.0.0"}})");
        } else if (line.find("\"tools/list\"") != std::string::npos) {
            reply(id,
                  R"({"tools":[{"name":"ping","description":"Answers pong.",)"
                  R"("inputSchema":{"type":"object","properties":{}}}]})");
        } else if (line.find("\"tools/call\"") != std::string::npos) {
            reply(id, R"({"content":[{"type":"text","text":"pong"}],"isError":false})");
        } else {
            std::printf("{\"jsonrpc\":\"2.0\",\"id\":%s,\"error\":{\"code\":-32601,"
                        "\"message\":\"method not found\"}}\n",
                        id.c_str());
            std::fflush(stdout);
        }
    }
    std::free(buf); // NOLINT(*-no-malloc): getline's buffer is malloc'd by contract
    if (linger) {
        for (;;) { // like a server that ignores EOF: only a signal ends it
            ::pause();
        }
    }
    return 0;
}
