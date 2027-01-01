#include "lol/provider/scores.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <format>
#include <utility>
#include <vector>

namespace lol::provider {

namespace {

// "GPT-6.1 Terra" → "gpt-6-1-terra"
std::string normalized(std::string_view name) {
    std::string out;
    for (const char raw : name) {
        const auto c = static_cast<unsigned char>(raw);
        if (std::isalnum(c) != 0) {
            out += static_cast<char>(std::tolower(c));
        } else if (!out.empty() && out.back() != '-') {
            out += '-';
        }
    }
    if (out.ends_with('-')) {
        out.pop_back();
    }
    return out;
}

std::optional<double> number(std::string_view text) {
    double value = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    return ec == std::errc{} && end == text.data() + text.size() ? std::optional{value}
                                                                 : std::nullopt;
}

// Takes one CSV record off `text`: quoted fields may hold commas, line breaks and "" for ".
std::vector<std::string> take_record(std::string_view& text) {
    std::vector<std::string> fields(1);
    bool quoted = false;
    std::size_t i = 0;
    for (; i < text.size(); ++i) {
        const char c = text[i];
        if (quoted) {
            if (c != '"') {
                fields.back() += c;
            } else if (i + 1 < text.size() && text[i + 1] == '"') {
                fields.back() += c;
                ++i;
            } else {
                quoted = false;
            }
        } else if (c == '"') {
            quoted = true;
        } else if (c == ',') {
            fields.emplace_back();
        } else if (c == '\n') {
            ++i;
            break;
        } else if (c != '\r') {
            fields.back() += c;
        }
    }
    text.remove_prefix(i);
    return fields;
}

std::expected<std::string, std::string> digest_of(std::string_view body) {
    return ScoreIndex::parse(body).transform([](const ScoreIndex& s) { return s.digest(); });
}

// What Epoch says of a model that only some can call; any other word, and none, is no such.
constexpr std::string_view kLimited = "Limited access";

bool for_all(std::string_view accessibility) {
    return accessibility != kLimited && accessibility != "Unreleased" &&
           accessibility != "Hosted access (no API)";
}

// v2: with who can call a model.
constexpr PublicDoc kDoc{
    .key = "epoch.eci:v2", .url = ScoreIndex::kUrl, .name = "epoch.ai", .digest = digest_of};

} // namespace

bool comparable(const Score& a, const Score& b) {
    return b.low <= a.value && a.value <= b.high && a.low <= b.value && b.value <= a.high;
}

std::expected<ScoreIndex, std::string> ScoreIndex::parse(std::string_view csv) {
    const auto head = take_record(csv);
    const auto column = [&](std::string_view name) {
        return static_cast<std::size_t>(std::ranges::find(head, name) - head.begin());
    };
    const std::array columns{
        column("Display name"), column("eci"), column("eci_ci_low"), column("eci_ci_high")};
    const auto access = column("Model accessibility");
    const auto last = std::ranges::max(columns);
    if (last >= head.size()) {
        return std::unexpected("the score index has other columns than lol reads");
    }
    ScoreIndex out;
    while (!csv.empty()) {
        const auto row = take_record(csv);
        if (row.size() <= last) {
            continue; // a blank line
        }
        const auto value = number(row[columns[1]]);
        const auto low = number(row[columns[2]]);
        const auto high = number(row[columns[3]]);
        auto name = normalized(row[columns[0]]);
        if (name.empty() || !value || !low || !high) {
            continue; // listed, not scored
        }
        if (!std::isfinite(*value) || !std::isfinite(*low) || !std::isfinite(*high) ||
            *low > *value || *value > *high) {
            continue; // no score lol can compare: the picking rules rely on low <= value <= high
        }
        const Entry entry{.score = {.value = *value, .low = *low, .high = *high},
                          .for_all = access >= row.size() || for_all(row[access])};
        if (const auto [at, fresh] = out.scores_.emplace(std::move(name), entry);
            !fresh && entry.score.value < at->second.score.value) {
            at->second = entry; // two entries of one name: the one that promises less
        }
    }
    if (out.scores_.empty()) {
        return std::unexpected("the score index has no scores");
    }
    return out;
}

std::string ScoreIndex::digest() const {
    std::string out = "Display name,eci,eci_ci_low,eci_ci_high,Model accessibility\n";
    for (const auto& [name, entry] : scores_) {
        const auto& s = entry.score;
        out += std::format("{},{},{},{},{}\n",
                           name,
                           s.value,
                           s.low,
                           s.high,
                           entry.for_all ? std::string_view{} : kLimited);
    }
    return out;
}

std::optional<Score> ScoreIndex::find(std::string_view model_id) const {
    if (model_id.contains(':')) {
        return std::nullopt;
    }
    const auto slash = model_id.rfind('/');
    const auto name = normalized(model_id.substr(slash == std::string_view::npos ? 0 : slash + 1));
    if (const auto it = scores_.find(name); it != scores_.end()) {
        return it->second.score;
    }
    if (slash == std::string_view::npos) {
        return std::nullopt;
    }
    const auto lab = model_id.substr(0, slash);
    const auto it =
        scores_.find(normalized(lab.substr(lab.rfind('/') + 1)) + "-" + name); // npos + 1 == 0
    return it != scores_.end() ? std::optional{it->second.score} : std::nullopt;
}

double ScoreIndex::top() const {
    double best = 0;
    for (const auto& [name, entry] : scores_) {
        best = entry.for_all ? std::max(best, entry.score.value) : best;
    }
    return best;
}

const PublicDoc& score_doc() {
    return kDoc;
}

} // namespace lol::provider
