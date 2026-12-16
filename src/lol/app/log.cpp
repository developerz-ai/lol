#include "lol/app/log.hpp"

#include "lol/config/scrub.hpp"

#include <spdlog/async.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/spdlog.h>

#include <memory>
#include <mutex>

namespace lol::app::log {

namespace {

constexpr std::size_t kFileBytes = 5UZ * 1024 * 1024;
constexpr std::size_t kFiles = 5;

std::mutex g_mutex;
std::shared_ptr<spdlog::logger> g_logger;           // guarded by g_mutex
std::shared_ptr<const config::Scrubber> g_scrubber; // guarded by g_mutex

} // namespace

std::expected<void, std::string> open(const std::filesystem::path& dir,
                                      const config::Scrubber& scrubber) {
    const std::lock_guard lock(g_mutex);
    // A copy: /resume opens a session beside the one that opened the log, and outlives it.
    auto copy = std::make_shared<const config::Scrubber>(scrubber);
    if (g_logger) {
        g_scrubber = std::move(copy);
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
    g_scrubber = std::move(copy);
    return {};
}

void close() {
    const std::lock_guard lock(g_mutex);
    if (!g_logger) {
        return;
    }
    g_logger->flush();
    g_logger.reset();
    g_scrubber.reset();
    spdlog::shutdown();
}

void write(std::string_view level, std::string_view line) {
    std::shared_ptr<spdlog::logger> logger;
    std::shared_ptr<const config::Scrubber> scrubber;
    {
        const std::lock_guard lock(g_mutex);
        logger = g_logger;
        scrubber = g_scrubber;
    }
    if (!logger || !scrubber) {
        return;
    }
    logger->info("{} {}", level, scrubber->scrub(line));
}

} // namespace lol::app::log
