#pragma once

#include "lol/ui/model_list.hpp"
#include "lol/ui/style.hpp"

#include <cstddef>
#include <span>
#include <string>
#include <vector>

// The first level of `/model`: whose accounts there are, over all profiles, in groups by how they
// are paid, and how each stands. Pure (docs/idea/10-ui.md § The model list).
namespace lol::ui {

class SourceList {
public:
    // One source at one provider of one profile.
    struct Row {
        std::string profile{};
        std::string provider{};
        std::string id{};
        std::string name{};
        std::string billing{}; // of most of its models, else of its accounts
        std::string state{};
        std::vector<std::size_t> models{}; // indices into the models given
        bool idle = false;
        bool current = false; // has the model in use
        bool cut_off = false; // Source::cut_off
        std::string fix{};
    };

    // What is paid for already first, then what each token costs, then free; what gave no list
    // last. In a group who can serve now first, then the profiles in the order they come, then by
    // name. A source without models is in it when `sources` says how it stands.
    SourceList(std::span<const ModelChoice> models, std::span<const Source> sources);

    [[nodiscard]] std::span<const Row> rows() const noexcept { return rows_; }

    [[nodiscard]] bool one_profile() const noexcept { return one_profile_; }

    // The source of the model in use, else the first.
    [[nodiscard]] std::size_t current() const noexcept;

    // `head`, then at most `max_rows` rows around the marked one, each group under its heading;
    // beside the names their profiles, when there are several.
    [[nodiscard]] std::vector<std::string> render(std::string head,
                                                  std::size_t marked,
                                                  std::size_t width,
                                                  std::size_t max_rows,
                                                  const Style& style) const;

private:
    std::vector<Row> rows_;
    bool one_profile_ = true;
};

} // namespace lol::ui
