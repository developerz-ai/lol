// lol-bench-kernels: throughput of the byte-crunching hot paths (16 § SIMD), on every kernel
// implementation this CPU runs (the scalar reference and each SIMD target), in GB/s.
//
//   lol_bench_kernels [--check <kernels.json>] [--floor X] [--rounds N] [--summary <file>] [--mib
//   N]
//
// Each case is timed in --rounds rounds (default 9). A round times every implementation once,
// scalar first on even rounds and last on odd ones, so drift on a shared box hits both ends of the
// ratio alike. Reported: the median GB/s per implementation, and the speedup = the median over
// rounds of (default implementation / scalar reference) in the same round.
//
// --check grades the speedups against `min_speedup` per case in kernels.json, and fails when the
// default implementation is the scalar one although SIMD targets exist (a lost dispatch).
//   without --floor  strict: any case under its budget fails (bench/run.sh, a quiet box);
//   with --floor X   only a case under X fails (dispatch lost or a kernel gone scalar); a case
//                    between X and its budget is a warning (CI on shared runners).
// --summary appends the verdicts as a Markdown table (CI passes $GITHUB_STEP_SUMMARY).
// A ratio, not an absolute number: it holds on any CPU. Built by CMake from lol_kernels (release
// preset); bench/run.sh and CI run it.

#include "lol/config/scrub.hpp"
#include "lol/guards/guards.hpp"
#include "lol/net/sse.hpp"
#include "lol/simd/simd.hpp"
#include "lol/tools/output.hpp"
#include "lol/ui/text.hpp"

#include <boost/json/parse.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <expected>
#include <filesystem>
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
#include <system_error>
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

// One timed sample: `c` repeated until it has run for at least 20 ms, in GB/s.
double gbps(const Case& c) {
    std::size_t reps = 0;
    const auto start = Clock::now();
    auto now = start;
    do {
        g_sink += c.run();
        ++reps;
        now = Clock::now();
    } while (now - start < std::chrono::milliseconds(20));
    const double secs = std::chrono::duration<double>(now - start).count();
    return static_cast<double>(c.bytes * reps) / secs / 1e9;
}

double median(std::vector<double> v) {
    std::ranges::sort(v);
    const auto n = v.size();
    return n % 2 == 1 ? v[n / 2] : (v[(n / 2) - 1] + v[n / 2]) / 2;
}

struct Measured {
    std::vector<double> gbps; // median per implementation, in implementations() order
    double speedup;           // median over rounds of default / scalar
};

// Times `c` on every implementation in `rounds` alternating rounds (see the file comment).
Measured measure(const Case& c, const std::vector<std::string>& impls, int rounds) {
    std::vector<std::vector<double>> samples(impls.size());
    std::vector<double> ratios;
    for (int r = 0; r < rounds; ++r) {
        std::vector<double> round(impls.size());
        for (std::size_t k = 0; k < impls.size(); ++k) {
            const auto i = r % 2 == 0 ? k : impls.size() - 1 - k;
            simd::use_implementation(impls[i]);
            round[i] = gbps(c);
            samples[i].push_back(round[i]);
        }
        ratios.push_back(round.back() / round.front()); // default (widest) over scalar
    }
    simd::use_implementation({});
    Measured m{.gbps = {}, .speedup = median(ratios)};
    for (auto& s : samples) {
        m.gbps.push_back(median(std::move(s)));
    }
    return m;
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
    std::mt19937 rng(42); // NOLINT(bugprone-random-generator-seed): the same input every run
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
                       constexpr std::size_t kChunk = 16UZ * 1024;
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
    // A commit's diff with no key in it, every line added: the secret scan's common case. Only
    // lines holding a key prefix reach the regexes.
    auto diff = std::make_shared<std::string>("diff --git a/f.md b/f.md\n--- /dev/null\n"
                                              "+++ b/f.md\n@@ -0,0 +1 @@\n+");
    for (const char ch : *text) {
        diff->push_back(ch);
        if (ch == '\n') {
            diff->push_back('+');
        }
    }
    out.push_back(
        {"guards_scan", diff->size(), [diff] { return lol::guards::scan_diff(*diff).size(); }, 0});
    // A command's output through the bash tool's capture, limits wide enough that nothing
    // spills to disk: the per-byte sanitizer is what is timed.
    const auto spill = std::filesystem::temp_directory_path() / "lol-bench-capture.log";
    out.push_back({"output_capture", text->size(), [text, spill] {
                       lol::tools::OutputCapture cap(spill,
                                                     {.head_bytes = text->size() * 2,
                                                      .tail_bytes = text->size() * 2,
                                                      .tail_lines = text->size(),
                                                      .log_bytes = text->size() * 2,
                                                      .always_spill = false,
                                                      .fresh_log = false});
                       constexpr std::size_t kChunk = 64UZ * 1024;
                       for (std::size_t at = 0; at < text->size(); at += kChunk) {
                           (void)cap.feed(std::string_view(*text).substr(at, kChunk));
                       }
                       cap.finish();
                       return cap.lines();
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

// Appends `text` to the file at `path`. False, with the reason on stderr, unless every byte was
// written and the file closed cleanly: a full disk shows up at the write or only at the close.
bool append(const std::string& path, std::string_view text) {
    const auto fail = [&](int err) {
        std::println(stderr,
                     "lol_bench_kernels: cannot write the summary to {}: {}",
                     path,
                     std::generic_category().message(err));
        return false;
    };

    struct Close {
        void operator()(std::FILE* f) const noexcept { (void)std::fclose(f); } // error path only
    };

    std::unique_ptr<std::FILE, Close> file(std::fopen(path.c_str(), "ae"));
    if (!file) {
        return fail(errno);
    }
    if (std::fwrite(text.data(), 1, text.size(), file.get()) != text.size()) {
        return fail(errno); // the destructor still closes it
    }
    if (std::fclose(file.release()) != 0) {
        return fail(errno);
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    std::string check;
    std::string summary;
    std::optional<double> floor;
    std::size_t mib = 4;
    int rounds = 9;
    const std::vector<std::string_view> args(argv + 1, argv + argc);
    const auto number = [](std::string_view v) {
        return std::strtod(std::string(v).c_str(), nullptr);
    };
    for (std::size_t i = 0; i < args.size(); ++i) {
        const bool value = i + 1 < args.size();
        if (args[i] == "--check" && value) {
            check = args[++i];
        } else if (args[i] == "--summary" && value) {
            summary = args[++i];
        } else if (args[i] == "--floor" && value) {
            floor = number(args[++i]);
        } else if (args[i] == "--rounds" && value) {
            rounds = static_cast<int>(number(args[++i]));
        } else if (args[i] == "--mib" && value) {
            mib = static_cast<std::size_t>(number(args[++i]));
        } else {
            std::println(stderr,
                         "usage: lol_bench_kernels [--check <kernels.json>] [--floor X] "
                         "[--rounds N] [--summary <file>] [--mib N]");
            return 2;
        }
    }
    if (rounds < 1 || mib < 1 || (floor && !(*floor > 0))) {
        std::println(stderr, "lol_bench_kernels: --rounds, --mib and --floor must be positive");
        return 2;
    }
    const auto impls = simd::implementations();
    const auto all = cases(mib);
    std::print("{:<18}", "GB/s (median)");
    for (const auto& name : impls) {
        std::print(" {:>9}", name);
    }
    std::println(" {:>8}", "speedup");
    std::map<std::string, double> speedup;
    for (const auto& c : all) {
        // Correctness first, on every implementation: a kernel that does less work fails here.
        auto expect = c.expect;
        for (const auto& name : impls) {
            simd::use_implementation(name);
            const auto got = c.run();
            if (!expect) {
                expect = got; // the scalar reference comes first
            } else if (got != *expect) {
                std::println(stderr,
                             "lol_bench_kernels: {} on {}: returned {}, expected {}",
                             c.name,
                             name,
                             got,
                             *expect);
                return 1;
            }
        }
        simd::use_implementation({});
        const auto m = measure(c, impls, rounds);
        std::print("{:<18}", c.name);
        for (const auto v : m.gbps) {
            std::print(" {:>9.2f}", v);
        }
        speedup[c.name] = m.speedup;
        std::println(" {:>7.1f}x", m.speedup);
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
    int warnings = 0;
    std::string table = std::format(
        "\n#### SIMD kernels on {} ({} rounds{})\n\n| case | speedup | budget | verdict |\n"
        "| --- | --- | --- | --- |\n",
        chosen,
        rounds,
        floor ? std::format(", fails below {:.2f}x", *floor) : std::string{", strict"});
    if (impls.size() > 1 && chosen == "scalar") {
        std::println(stderr, "lol_bench_kernels: dispatch lost: the default is the scalar path");
        table += "| dispatch | - | a SIMD target | **FAIL**: the default is the scalar path |\n";
        ++failures;
    }
    for (const auto& [name, budget] : *budgets) {
        const auto it = speedup.find(name);
        const auto min = budget.min_speedup;
        std::string verdict = "ok";
        if (it == speedup.end()) {
            verdict = "**FAIL**: not measured";
            ++failures;
        } else if (std::ranges::contains(budget.except, chosen)) {
            verdict = std::format("no budget on {}", chosen);
        } else if (floor && it->second < *floor) {
            verdict = std::format("**FAIL**: under the {:.2f}x floor", *floor);
            ++failures;
        } else if (it->second < min) {
            if (floor) {
                verdict = "warning: under budget, over the floor";
                ++warnings;
            } else {
                verdict = "**FAIL**: under budget";
                ++failures;
            }
        }
        const double got = it == speedup.end() ? 0.0 : it->second;
        if (verdict != "ok" && !verdict.starts_with("no budget")) {
            std::println(stderr,
                         "lol_bench_kernels: {}: {:.2f}x the scalar reference, budget {:.2f}x: {}",
                         name,
                         got,
                         min,
                         verdict);
        }
        table += std::format("| {} | {:.2f}x | {:.2f}x | {} |\n", name, got, min, verdict);
    }
    if (!summary.empty() && !append(summary, table)) {
        return 1;
    }
    std::println(stderr, "lol_bench_kernels: {} failure(s), {} warning(s)", failures, warnings);
    return failures == 0 ? 0 : 1;
}
