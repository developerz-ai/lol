#include "lol/app/log.hpp"

#include "lol/config/scrub.hpp"

#include <spdlog/async.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace lol::app::log {

namespace {

constexpr std::size_t kFileBytes = 5UZ * 1024 * 1024;
constexpr std::size_t kFiles = 5;

using Scrubbers = std::vector<config::Scrubber>;

std::mutex g_mutex;
std::shared_ptr<spdlog::logger> g_logger;     // guarded by g_mutex
std::shared_ptr<const Scrubbers> g_scrubbers; // guarded by g_mutex; replaced, never changed

// Every scrubber sees the original line: after another one's cut, a longer key that holds a
// shorter one would no longer be recognised.
std::string scrub(const Scrubbers& scrubbers, std::string_view line) {
    std::vector<config::Scrubber::Span> spans;
    for (const auto& scrubber : scrubbers) {
        const auto found = scrubber.find(line);
        spans.insert(spans.end(), found.spans.begin(), found.spans.end());
    }
    std::ranges::sort(spans, {}, &config::Scrubber::Span::begin);
    std::string out;
    std::size_t at = 0; // everything before it is written or redacted
    for (const auto& span : spans) {
        if (span.begin >= at) {
            out.append(line.substr(at, span.begin - at));
            out.append(config::kRedacted);
        }
        at = std::max(at, span.end);
    }
    out.append(line.substr(at));
    return out;
}

} // namespace

std::expected<void, std::string> open(const std::filesystem::path& dir,
                                      const config::Scrubber& scrubber) {
    const std::lock_guard lock(g_mutex);
    // Copies, and all of them: /resume opens a session beside the one that opened the log, and
    // either may outlive the other or still log the other's key.
    auto all = g_scrubbers ? *g_scrubbers : Scrubbers{};
    if (!std::ranges::contains(all, scrubber)) {
        all.push_back(scrubber);
    }
    auto shared = std::make_shared<const Scrubbers>(std::move(all));
    if (g_logger) {
        g_scrubbers = std::move(shared);
        return {};
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        return std::unexpected(std::format("cannot create {}: {}", dir.string(), ec.message()));
    }
    try {
        // spdlog reports failures by exception; this is the startup boundary.
        spdlog::init_thread_pool(8192, 1);
        auto sink = std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
            (dir / "lol.log").string(), kFileBytes, kFiles - 1);
        g_logger = std::make_shared<spdlog::async_logger>(
            "lol", std::move(sink), spdlog::thread_pool(), spdlog::async_overflow_policy::block);
        g_logger->set_pattern("%Y-%m-%dT%H:%M:%S.%e %P %v");
        g_logger->flush_on(spdlog::level::warn);
        // flush_every reaches registered loggers only.
        spdlog::register_logger(g_logger);
        spdlog::flush_every(std::chrono::seconds{1}); // a hung or killed lol still leaves its log
    } catch (const std::exception& e) {
        g_logger.reset();
        return std::unexpected(
            std::format("cannot open the log in {}: {}", dir.string(), e.what()));
    }
    g_scrubbers = std::move(shared);
    return {};
}

void close() {
    const std::lock_guard lock(g_mutex);
    if (!g_logger) {
        return;
    }
    g_logger->flush();
    g_logger.reset();
    g_scrubbers.reset();
    spdlog::shutdown();
}

void write(std::string_view level, std::string_view line) {
    std::shared_ptr<spdlog::logger> logger;
    std::shared_ptr<const Scrubbers> scrubbers;
    {
        const std::lock_guard lock(g_mutex);
        logger = g_logger;
        scrubbers = g_scrubbers;
    }
    if (!logger || !scrubbers) {
        return;
    }
    logger->info("{} {}", level, scrub(*scrubbers, line));
}

} // namespace lol::app::log
