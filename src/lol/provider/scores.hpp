#pragma once

// How capable a model is: the Epoch Capabilities Index (Epoch AI, CC BY 4.0,
// https://epoch.ai/benchmarks). General capability, not a coding score; every score has an
// interval. Why this source and no other: docs/decisions/012-auto-staff-on-an-open-index.md.

#include "lol/provider/public_doc.hpp"

#include <expected>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace lol::provider {

struct Score {
    double value = 0;
    double low = 0;
    double high = 0;

    bool operator==(const Score&) const = default;
};

// Each lies inside the other's interval. Overlapping intervals are not enough: along a chain of
// them everything would equal everything.
[[nodiscard]] bool comparable(const Score& a, const Score& b);

class ScoreIndex {
public:
    // Where the index shows, so does this.
    static constexpr std::string_view kCredit = "scores: Epoch AI, CC BY 4.0";
    static constexpr std::string_view kUrl = "https://epoch.ai/data/eci_scores.csv";

    // The CSV as Epoch publishes it, or digest()'s. An error when a column of the scores is gone;
    // without the one that says who can call a model, anybody can call them all.
    [[nodiscard]] static std::expected<ScoreIndex, std::string> parse(std::string_view csv);
    // The same CSV with only the columns and rows lol reads.
    [[nodiscard]] std::string digest() const;

    // By name, exactly, with or without the lab in front ("z-ai/glm-5.4" is "GLM-5.4",
    // "tencent/hy4" is "Tencent Hy4"). Another version, a dated snapshot or a ":variant" is
    // another model: no score.
    [[nodiscard]] std::optional<Score> find(std::string_view model_id) const;

    // The best score of a model that anybody can call, 0 when there is none: what a lab gives to a
    // few sets no floor for the others.
    [[nodiscard]] double top() const;

    [[nodiscard]] std::size_t size() const { return scores_.size(); }

private:
    struct Entry {
        Score score;
        bool for_all = true; // anybody can call it
    };

    std::map<std::string, Entry, std::less<>> scores_; // by normalized name
};

[[nodiscard]] const PublicDoc& score_doc();

} // namespace lol::provider
