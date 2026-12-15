// lol-bench-kernels: throughput of the byte-crunching hot paths (16 § SIMD), on every kernel
// implementation this CPU runs (the scalar reference and each SIMD target), in GB/s.
//
//   lol_bench_kernels [--check <kernels.json>] [--mib N]
//
// --check fails (exit 1) when the default implementation is not at least `min_speedup` times the
// scalar reference on a case, or when a case listed there is not measured. A ratio, not an
// absolute number: it holds on any CPU and any load, so it is a budget CI and a busy box can grade.
// Built by CMake from lol_core (release preset); bench/run.sh runs it.

#include "lol/config/scrub.hpp"
#include "lol/net/sse.hpp"
#include "lol/simd/simd.hpp"
#include "lol/ui/text.hpp"

#include <boost/json/parse.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <expected>
#include <format>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <print>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace simd = lol::simd;
using Clock = std::chrono::steady_clock;

// Something the optimiser cannot drop.
std::size_t g_sink = 0;

struct Case {
    std::string name;
    std::size_t bytes; // per run
    std::function<std::size_t()> run;
    // What run() must return; unset: whatever the scalar reference returns. A kernel that does
    // less work is a wrong answer, never a speedup.
    std::optional<std::size_t> expect = std::nullopt;
};

// Best of `rounds` timed runs, each repeated until it takes at least 20 ms: the minimum is the
// least disturbed by other load on the box.
double gbps(const Case& c, int rounds) {
    double best = 0;
    for (int r = 0; r < rounds; ++r) {
        std::size_t reps = 0;
        const auto start = Clock::now();
        auto now = start;
        do {
            g_sink += c.run();
            ++reps;
            now = Clock::now();
        } while (now - start < std::chrono::milliseconds(20));
        const double secs = std::chrono::duration<double>(now - start).count();
        best = std::max(best, static_cast<double>(c.bytes * reps) / secs / 1e9);
    }
    return best;
}

std::string prose(std::size_t n, std::mt19937& rng) {
    static constexpr std::array<std::string_view, 16> kWords{"the",
                                                             "parser",
                                                             "returns",
                                                             "a",
                                                             "view",
                                                             "into",
                                                             "buffer",
                                                             "when",
                                                             "line",
                                                             "fits",
                                                             "**bold**",
                                                             "`code`",
                                                             "and",
                                                             "tests",
                                                             "pass",
                                                             "-"};
    std::uniform_int_distribution<std::size_t> pick(0, kWords.size() - 1);
    std::string s;
    s.reserve(n + 16);
    std::size_t col = 0;
    while (s.size() < n) {
        const auto w = kWords.at(pick(rng));
        s += w;
        col += w.size() + 1;
        if (col > 72) {
            s += '\n';
            col = 0;
        } else {
            s += ' ';
        }
    }
    s.resize(n);
    return s;
}

// An OpenAI-style chat completion stream: one small JSON delta per event (prose has no quotes,
// so each line stays one valid event), and the total `data` bytes a parser must return.
std::pair<std::string, std::size_t> sse_stream(std::size_t n, std::mt19937& rng) {
    constexpr std::string_view kField = "data: ";
    std::string s;
    std::size_t payload = 0;
    s.reserve(n + 512);
    while (s.size() < n) {
        std::string data =
            R"({"id":"chatcmpl-1","object":"chat.completion.chunk","choices":[{"index":0,"delta":{"content":")";
        auto words = prose(24 + rng() % 40, rng);
        std::ranges::replace(words, '\n', ' ');
        data += words;
        data += R"("},"finish_reason":null}]})";
        payload += data.size();
        s += kField;
        s += data;
        s += "\n\n";
    }
    return {s, payload};
}

std::vector<Case> cases(std::size_t mib) {
    std::mt19937 rng(42);
    const std::size_t n = mib << 20U;
    // Kept alive by the lambdas through shared copies.
    const auto text = std::make_shared<std::string>(prose(n, rng));
    auto flat = std::make_shared<std::string>(*text);
    std::ranges::replace(*flat, '\n', ' ');
    const auto cjk = std::make_shared<std::string>();
    while (cjk->size() < n) {
        *cjk += "日本語のテキスト and some ASCII words, ";
    }
    const auto ansi = std::make_shared<std::string>();
    while (ansi->size() < n) {
        *ansi += "\x1b[1mbold\x1b[22m plain words in between escapes \x1b[2mdim\x1b[22m ";
    }
    auto [stream, payload] = sse_stream(n, rng);
    const auto sse = std::make_shared<std::string>(std::move(stream));
    const auto secrets =
        std::make_shared<simd::MultiLiteral>(std::vector<std::string>{"sk-",
                                                                      "mar_live_",
                                                                      "ghp_",
                                                                      "gho_",
                                                                      "ghu_",
                                                                      "ghs_",
                                                                      "ghr_",
                                                                      "github_pat_",
                                                                      "-----BEGIN ",
                                                                      "Ab3xQ9zLm0PqRs",
                                                                      "zz9Yt7Vw2Ux1"});

    std::vector<Case> out;
    out.push_back({"find_byte", flat->size(), [flat] { return simd::find_byte(*flat, '\x01'); }});
    out.push_back({"memchr (libc)", flat->size(), [flat] {
                       return static_cast<std::size_t>(
                           std::memchr(flat->data(), '\x01', flat->size()) != nullptr);
                   }});
    out.push_back(
        {"find_either", flat->size(), [flat] { return simd::find_either(*flat, '\x01', '\x02'); }});
    out.push_back({"find_non_text", flat->size(), [flat] { return simd::find_non_text(*flat); }});
    out.push_back({"find_literal", text->size(), [text] {
                       return simd::find_literal(*text, "needle-not-there");
                   }});
    out.push_back({"string_view::find", text->size(), [text] {
                       return std::string_view(*text).find("needle-not-there");
                   }});
    out.push_back({"multi_literal", text->size(), [text, secrets] {
                       std::size_t hits = 0;
                       for (auto at = secrets->find(*text); at != simd::kNpos;
                            at = secrets->find(*text, at + 1)) {
                           ++hits;
                       }
                       return hits;
                   }});
    // Two configured keys plus the built-in shapes, over prose with no key in it: the scrubber's
    // common case, every byte of model and tool output.
    const auto scrubber = std::make_shared<lol::config::Scrubber>(
        std::vector<std::string>{"Ab3xQ9zLm0PqRsTu", "zz9Yt7Vw2Ux1Kk"});
    out.push_back({"scrub",
                   text->size(),
                   [text, scrubber] { return scrubber->scrub(*text).size(); },
                   text->size()});
    out.push_back({"sse_parse",
                   sse->size(),
                   [sse] {
                       lol::net::SseParser parser;
                       std::size_t bytes = 0;
                       constexpr std::size_t kChunk = 16 * 1024;
                       for (std::size_t at = 0; at < sse->size(); at += kChunk) {
                           parser.feed(std::string_view(*sse).substr(at, kChunk));
                           while (true) {
                               auto ev = parser.next();
                               if (!ev) {
                                   return std::numeric_limits<std::size_t>::max(); // wrong
                               }
                               if (!*ev) {
                                   break;
                               }
                               bytes += (*ev)->data.size();
                           }
                       }
                       return bytes;
                   },
                   payload});
    out.push_back(
        {"ui_sanitize", text->size(), [text] { return lol::ui::text::sanitize(*text).size(); }});
    out.push_back(
        {"ui_sanitize_cjk", cjk->size(), [cjk] { return lol::ui::text::sanitize(*cjk).size(); }});
    out.push_back({"ui_width", flat->size(), [flat] { return lol::ui::text::width(*flat); }});
    out.push_back({"ui_strip_ansi", ansi->size(), [ansi] {
                       return lol::ui::text::strip_ansi(*ansi).size();
                   }});
    return out;
}

struct Budget {
    double min_speedup;
    std::vector<std::string> except; // default implementations the budget does not apply to
};

// bench/kernels.json: {"case": {"min_speedup": x, "except": ["SSE2", …]}, …}. Anything else (a
// string, a zero, a missing key) is an error, never a budget that passes everything.
std::expected<std::map<std::string, Budget>, std::string> read_budgets(const std::string& path) {
    std::ifstream in(path);
    if (!in) {
        return std::unexpected("cannot read " + path);
    }
    std::stringstream ss;
    ss << in.rdbuf();
    boost::system::error_code ec;
    const auto doc = boost::json::parse(ss.str(), ec);
    if (ec || !doc.is_object() || doc.get_object().empty()) {
        return std::unexpected(path + ": not a non-empty JSON object");
    }
    std::map<std::string, Budget> out;
    for (const auto& [key, entry] : doc.get_object()) {
        const auto* obj = entry.if_object();
        const auto* min = obj != nullptr ? obj->if_contains("min_speedup") : nullptr;
        if (min == nullptr || !min->is_number()) {
            return std::unexpected(std::format("{}: {}: min_speedup must be a number", path, key));
        }
        Budget b{.min_speedup = min->to_number<double>(), .except = {}};
        if (!std::isfinite(b.min_speedup) || b.min_speedup <= 0) {
            return std::unexpected(std::format("{}: {}: min_speedup must be > 0", path, key));
        }
        if (const auto* except = obj->if_contains("except")) {
            if (!except->is_array()) {
                return std::unexpected(std::format("{}: {}: except must be a list", path, key));
            }
            for (const auto& name : except->get_array()) {
                if (!name.is_string()) {
                    return std::unexpected(std::format("{}: {}: except lists names", path, key));
                }
                b.except.emplace_back(name.get_string());
            }
        }
        out.emplace(std::string(key), std::move(b));
    }
    return out;
}

} // namespace

int main(int argc, char** argv) {
    std::string check;
    std::size_t mib = 4;
    const std::vector<std::string_view> args(argv + 1, argv + argc);
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--check" && i + 1 < args.size()) {
            check = args[++i];
        } else if (args[i] == "--mib" && i + 1 < args.size()) {
            mib = std::strtoul(std::string(args[++i]).c_str(), nullptr, 10);
        } else {
            std::println(stderr, "usage: lol_bench_kernels [--check <kernels.json>] [--mib N]");
            return 2;
        }
    }
    const auto impls = simd::implementations();
    const auto all = cases(mib);
    std::print("{:<18}", "GB/s");
    for (const auto& name : impls) {
        std::print(" {:>9}", name);
    }
    std::println(" {:>8}", "speedup");
    std::map<std::string, double> speedup;
    for (const auto& c : all) {
        std::print("{:<18}", c.name);
        double scalar = 0;
        double best = 0;
        auto expect = c.expect;
        for (const auto& name : impls) {
            simd::use_implementation(name);
            const auto got = c.run();
            if (!expect) {
                expect = got; // the scalar reference comes first
            } else if (got != *expect) {
                std::println(stderr,
                             "\nlol_bench_kernels: {} on {}: returned {}, expected {}",
                             c.name,
                             name,
                             got,
                             *expect);
                return 1;
            }
            const double v = gbps(c, 5);
            if (name == "scalar") {
                scalar = v;
            }
            best = v; // the default implementation is the last
            std::print(" {:>9.2f}", v);
        }
        simd::use_implementation({});
        speedup[c.name] = scalar > 0 ? best / scalar : 0;
        std::println(" {:>7.1f}x", speedup[c.name]);
    }
    std::println(stderr, "(sink {})", g_sink % 2);
    if (check.empty()) {
        return 0;
    }
    const auto budgets = read_budgets(check);
    if (!budgets) {
        std::println(stderr, "lol_bench_kernels: {}", budgets.error());
        return 1;
    }
    const auto chosen = simd::implementation();
    int failures = 0;
    for (const auto& [name, budget] : *budgets) {
        const auto it = speedup.find(name);
        const auto min = budget.min_speedup;
        if (it == speedup.end()) {
            std::println(stderr, "lol_bench_kernels: {}: not measured", name);
            ++failures;
        } else if (std::ranges::contains(budget.except, chosen)) {
            std::println(stderr, "lol_bench_kernels: {}: no budget on {}", name, chosen);
        } else if (it->second < min) {
            std::println(stderr,
                         "lol_bench_kernels: {}: {:.2f}x the scalar reference, budget {:.2f}x",
                         name,
                         it->second,
                         min);
            ++failures;
        }
    }
    return failures == 0 ? 0 : 1;
}
