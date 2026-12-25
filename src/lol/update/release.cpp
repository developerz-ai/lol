#include "lol/update/release.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/value.hpp>

#include <algorithm>
#include <format>
#include <ranges>
#include <vector>

namespace lol::update {

namespace {

namespace json = boost::json;

Error malformed(std::string_view what) {
    return Error{.code = Code::bad_release,
                 .message = std::format("malformed release data: {}", what),
                 .fix = {}};
}

std::expected<json::value, Error> parse_json(std::string_view text) {
    boost::system::error_code ec;
    auto value = json::parse(text, ec);
    if (ec) {
        return std::unexpected(malformed(ec.message()));
    }
    return value;
}

std::expected<std::string, Error> string_field(const json::object& obj, std::string_view key) {
    const auto* v = obj.if_contains(key);
    if (v == nullptr || !v->is_string()) {
        return std::unexpected(malformed(std::format("missing string \"{}\"", key)));
    }
    return std::string{v->get_string()};
}

bool bool_field(const json::object& obj, std::string_view key) {
    const auto* v = obj.if_contains(key);
    return v != nullptr && v->is_bool() && v->get_bool();
}

std::expected<Release, Error> release_of(const json::value& value) {
    const auto* obj = value.if_object();
    if (obj == nullptr) {
        return std::unexpected(malformed("release is not an object"));
    }
    auto tag = string_field(*obj, "tag_name");
    if (!tag) {
        return std::unexpected(tag.error());
    }
    auto version = parse_semver(*tag);
    if (!version) {
        return std::unexpected(malformed(std::format("tag {} is not a version", *tag)));
    }
    Release release{
        .tag = std::move(*tag), .version = std::move(*version), .notes = {}, .assets = {}};
    if (const auto* body = obj->if_contains("body"); body != nullptr && body->is_string()) {
        release.notes = std::string{body->get_string()};
    }
    const auto* assets = obj->if_contains("assets");
    if (assets == nullptr || !assets->is_array()) {
        return std::unexpected(malformed("missing \"assets\""));
    }
    for (const auto& a : assets->get_array()) {
        const auto* ao = a.if_object();
        if (ao == nullptr) {
            return std::unexpected(malformed("asset is not an object"));
        }
        auto name = string_field(*ao, "name");
        auto url = string_field(*ao, "browser_download_url");
        if (!name || !url) {
            return std::unexpected(name ? url.error() : name.error());
        }
        release.assets.push_back(Asset{.name = std::move(*name), .url = std::move(*url)});
    }
    return release;
}

bool is_hex(std::string_view s) {
    return std::ranges::all_of(
        s, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

} // namespace

const Asset* Release::asset(std::string_view name) const {
    const auto it = std::ranges::find(assets, name, &Asset::name);
    return it == assets.end() ? nullptr : &*it;
}

std::string binary_asset_name(std::string_view target) {
    return std::format("lol-{}.gz", target);
}

std::expected<Release, Error> parse_release(std::string_view json) {
    auto value = parse_json(json);
    if (!value) {
        return std::unexpected(value.error());
    }
    return release_of(*value);
}

std::expected<Release, Error> parse_newest_release(std::string_view json) {
    auto value = parse_json(json);
    if (!value) {
        return std::unexpected(value.error());
    }
    const auto* list = value->if_array();
    if (list == nullptr) {
        return std::unexpected(malformed("release list is not an array"));
    }
    std::optional<Release> newest;
    for (const auto& item : *list) {
        if (const auto* obj = item.if_object(); obj != nullptr && bool_field(*obj, "draft")) {
            continue;
        }
        auto release = release_of(item);
        if (!release) {
            return std::unexpected(release.error());
        }
        if (!newest || std::is_gt(compare(release->version, newest->version))) {
            newest = std::move(*release);
        }
    }
    if (!newest) {
        return std::unexpected(
            Error{.code = Code::no_asset, .message = "no published release yet", .fix = {}});
    }
    return std::move(*newest);
}

std::expected<std::optional<std::string>, Error> find_checksum(std::string_view sums,
                                                               std::string_view name) {
    for (const auto raw : std::views::split(sums, '\n')) {
        std::string_view line{raw.begin(), raw.end()};
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        if (line.empty()) {
            continue;
        }
        // `sha256sum` format: 64 hex chars, a space, then ' ' (text) or '*' (binary), then the
        // name.
        if (line.size() < 67 || line[64] != ' ' || (line[65] != ' ' && line[65] != '*') ||
            !is_hex(line.substr(0, 64))) {
            return std::unexpected(malformed(std::format("SHA256SUMS line \"{}\"", line)));
        }
        if (line.substr(66) == name) {
            return std::string{line.substr(0, 64)};
        }
    }
    return std::nullopt;
}

namespace {

struct NoteLine {
    std::string_view text;
    bool starts_block; // a heading, a list item, or the first line after a blank one
    bool after_blank;
};

bool is_heading(std::string_view line) {
    const auto indent = line.find_first_not_of(' ');
    return indent <= 3 && line.substr(indent).starts_with('#'); // an ATX heading
}

bool is_list_item(std::string_view line) {
    if (line.starts_with("- ") || line.starts_with("* ") || line.starts_with("+ ")) {
        return true;
    }
    const auto digits = line.find_first_not_of("0123456789");
    return digits != 0 && digits != std::string_view::npos && line.substr(digits).starts_with(". ");
}

} // namespace

std::string notes_head(std::string_view notes, std::size_t max_lines, std::string_view page) {
    std::vector<NoteLine> lines;
    bool after_blank = false;
    for (const auto raw : std::views::split(notes, '\n')) {
        std::string_view line{raw.begin(), raw.end()};
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        if (line.find_first_not_of(" \t") == std::string_view::npos) {
            after_blank = true;
            continue;
        }
        // An indented line after a blank one continues the list item above it.
        const bool paragraph = after_blank && !line.starts_with(' ') && !line.starts_with('\t');
        lines.push_back({.text = line,
                         .starts_block = paragraph || is_heading(line) || is_list_item(line),
                         .after_blank = after_blank});
        after_blank = false;
    }
    std::size_t keep = lines.size();
    if (keep > max_lines) {
        // The last block start within the limit whose line before is not a heading: the message
        // ends on a whole paragraph or item, never on a title with nothing under it.
        keep = max_lines;
        for (std::size_t k = max_lines; k > 0; --k) {
            if (lines[k].starts_block && !is_heading(lines[k - 1].text)) {
                keep = k;
                break;
            }
        }
        while (keep > 0 && is_heading(lines[keep - 1].text)) {
            --keep;
        }
    }
    std::string out;
    for (std::size_t i = 0; i < keep; ++i) {
        out += lines[i].after_blank && i > 0 ? "\n" : ""; // markdown still: a blank line means one
        out += lines[i].text;
        out += '\n';
    }
    if (keep < lines.size()) {
        out += std::format("\n…full notes: {}\n", page);
    }
    return out;
}

} // namespace lol::update
