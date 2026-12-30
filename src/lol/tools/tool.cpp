#include "lol/tools/tool.hpp"

#include "lol/config/scrub.hpp"
#include "lol/tools/fs.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <format>
#include <print>
#include <utility>

namespace lol::tools {

boost::json::object schema(std::string_view json_text) {
    boost::system::error_code ec;
    auto v = boost::json::parse(json_text, ec);
    if (ec || !v.is_object()) {
        std::println(stderr, "lol: bad built-in tool schema: {}", json_text);
        std::abort();
    }
    return std::move(v.get_object());
}

namespace json = boost::json;

std::filesystem::path Ctx::resolve(std::string_view path) const {
    std::filesystem::path p(path);
    // Only `~` and `~/…`: `~notes` is a relative file name (and `~user` is not expanded).
    if (path == "~" || path.starts_with("~/")) {
        // lol never calls setenv once its threads run, so this read cannot race a write.
        // NOLINTNEXTLINE(concurrency-mt-unsafe)
        if (const char* home = std::getenv("HOME"); home != nullptr) {
            p = path == "~" ? std::filesystem::path(home)
                            : std::filesystem::path(home) / std::string(path.substr(2));
        }
    }
    if (p.is_relative()) {
        p = cwd / p;
    }
    // Directories resolve the kernel's way (a symlink before a later `..`), so `alias/../file`
    // names the file read, edit and write all reach; the last name stays as given (a symlink there
    // is followed by the write itself). Never lexically: that would pick a different file.
    const auto name = p.filename();
    const bool dir_like = name.empty() || name == "." || name == "..";
    if (auto dir = resolve_dirs(dir_like ? p : p.parent_path())) {
        return dir_like ? *dir : *dir / name;
    }
    return p; // `missing/..`: left as given, so the filesystem call fails as the kernel would
}

std::expected<void, std::string> Registry::add(Tool tool) {
    if (find(tool.name) != nullptr) {
        return std::unexpected(std::format("tool {} is already registered", tool.name));
    }
    tools_.push_back(std::move(tool));
    return {};
}

const Tool* Registry::find(std::string_view name) const {
    const auto it = std::ranges::find(tools_, name, &Tool::name);
    return it == tools_.end() ? nullptr : &*it;
}

std::vector<std::string> Registry::names() const {
    std::vector<std::string> out;
    out.reserve(tools_.size());
    for (const auto& t : tools_) {
        out.push_back(t.name);
    }
    return out;
}

json::array Registry::definitions() const {
    json::array out;
    out.reserve(tools_.size());
    for (const auto& t : tools_) {
        out.push_back(json::object{
            {"name", t.name}, {"description", t.description}, {"input_schema", t.schema}});
    }
    return out;
}

namespace {

struct Alias {
    std::string_view from;
    std::string_view to;
};

// Names models carry over from other harnesses (contracts § 3).
constexpr std::array kToolAliases{
    Alias{"shell", "bash"},
    Alias{"run_shell_command", "bash"},
    Alias{"run_terminal_cmd", "bash"},
    Alias{"execute_command", "bash"},
    Alias{"exec_command", "bash"},
    Alias{"read_file", "read"},
    Alias{"view", "read"},
    Alias{"ls", "read"}, // a directory reads as its listing
    Alias{"list_dir", "read"},
    Alias{"list_directory", "read"},
    Alias{"grep_search", "grep"},
    Alias{"search_file_content", "grep"},
    Alias{"str_replace", "edit"},
    Alias{"replace", "edit"},
    Alias{"search_replace", "edit"},
    Alias{"MultiEdit", "edit"},
    Alias{"write_file", "write"},
    Alias{"create_file", "write"},
    Alias{"WebFetch", "web"},
    Alias{"WebSearch", "web"},
    Alias{"TodoWrite", "todo"},
    Alias{"update_plan", "todo"},
};

// Argument names from the same harnesses; applied only when the schema lacks the alias itself.
constexpr std::array kArgAliases{
    Alias{"file_path", "path"},
    Alias{"filePath", "path"},
    Alias{"absolute_path", "path"},
    Alias{"target_file", "path"},
    Alias{"dir_path", "path"},
    Alias{"directory", "path"},
    Alias{"cmd", "command"},
    Alias{"old_string", "old"},
    Alias{"oldString", "old"},
    Alias{"old_str", "old"},
    Alias{"new_string", "new"},
    Alias{"newString", "new"},
    Alias{"new_str", "new"},
    Alias{"replace_all", "all"},
    Alias{"replaceAll", "all"},
    Alias{"run_in_background", "background"},
    Alias{"is_background", "background"},
    Alias{"explanation", "description"},
    Alias{"-i", "case_insensitive"},
    Alias{"-C", "context"},
    Alias{"-A", "context"}, // the wider of the two when -B is there too
    Alias{"-B", "context"},
    Alias{"include", "glob"},
    Alias{"head_limit", "max"},
    Alias{"max_results", "max"},
    Alias{"limit", "max"},
    Alias{"start_line", "offset"},
    Alias{"url", "urls"},
    Alias{"query", "queries"},
    Alias{"prompt", "question"},
    Alias{"skill", "name"},
    Alias{"todos", "items"},
    Alias{"plan", "items"},
    Alias{"step", "text"},
    Alias{"content", "text"},
    Alias{"subagent_type", "role"},
};

// Enum values from the same harnesses (TodoWrite's statuses), where the schema's enum lacks them.
constexpr std::array kValueAliases{
    Alias{"completed", "done"},
    Alias{"cancelled", "dropped"},
    Alias{"mobile", "phone"},
};

// Arguments other harnesses send that lol has no use for, on a tool whose schema has `instead`:
// dropped, and the result says why.
struct Dropped {
    std::string_view from;
    std::string_view instead;
    std::string_view why;
};

constexpr std::array kDroppedArgs{
    Dropped{"timeout",
            "silence_ms",
            "no wall-clock limit: a command is killed only when silent and idle for silence_ms"},
    Dropped{"output_mode", "case_insensitive", "the matching lines are always given, by file"},
    Dropped{"-n", "case_insensitive", "lines are always numbered"},
    Dropped{"multiline", "case_insensitive", "a match never crosses a line break"},
};

std::string fold(std::string_view s, bool drop_separators) {
    std::string out;
    out.reserve(s.size());
    for (const char c : s) {
        if (drop_separators && (c == '_' || c == '-' || c == ' ')) {
            continue;
        }
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

std::string listed(std::span<const std::string> names) {
    std::string out;
    for (const auto& n : names) {
        out += out.empty() ? "" : ", ";
        out += n;
    }
    return out;
}

std::expected<const Tool*, std::string> resolve_name(const Registry& registry,
                                                     std::string_view name) {
    if (const auto* t = registry.find(name)) {
        return t;
    }
    return meant_name(registry.names(), name).transform([&registry](const std::string& meant) {
        return registry.find(meant);
    });
}

std::string_view type_of(const json::object& schema) {
    if (const auto* t = schema.if_contains("type"); t != nullptr && t->is_string()) {
        return t->get_string();
    }
    return {};
}

std::optional<json::value> parse_json(std::string_view text) {
    boost::system::error_code ec;
    auto v = json::parse(text, ec);
    if (ec) {
        return std::nullopt;
    }
    return v;
}

json::value coerce(json::value v, const json::object& schema);

// [INT64_MIN, 2^63): the doubles that convert to int64 without undefined behaviour.
constexpr double kInt64Min = -9223372036854775808.0;
constexpr double kInt64End = 9223372036854775808.0;

// A whole number (1e30, inf) that no int64 holds.
bool whole_out_of_range(double d) {
    return d == std::trunc(d) && !(d >= kInt64Min && d < kInt64End);
}

json::object coerce_object(json::object obj, const json::object& schema) {
    const auto* props = schema.if_contains("properties");
    if (props == nullptr || !props->is_object()) {
        return obj;
    }
    const auto& p = props->get_object();
    for (const auto& a : kArgAliases) {
        if (!p.contains(a.from) && p.contains(a.to) && obj.contains(a.from) && a.to == "context" &&
            obj.contains(a.to) && obj[a.from].is_int64() && obj[a.to].is_int64()) {
            obj[a.to] = std::max(obj[a.from].get_int64(), obj[a.to].get_int64());
            obj.erase(a.from);
        }
        if (!p.contains(a.from) && p.contains(a.to) && obj.contains(a.from) &&
            !obj.contains(a.to)) {
            // take the value out first: inserting a.to may grow obj and move every element
            json::value value = std::move(obj[a.from]);
            obj.erase(a.from);
            obj[a.to] = std::move(value);
        }
    }
    // null means "not given" for an optional field (contracts § 3c); at a required one it stays, so
    // validation names the field instead of reporting it merely missing
    const auto* req = schema.if_contains("required");
    const auto required = [req](std::string_view k) {
        return req != nullptr && req->is_array() &&
               std::ranges::any_of(req->get_array(), [k](const json::value& r) {
                   return r.is_string() && r.get_string() == k;
               });
    };
    json::object out;
    for (auto& [k, v] : obj) {
        if (v.is_null() && !required(k)) {
            continue;
        }
        const auto* sub = p.if_contains(k);
        out[k] = (sub != nullptr && sub->is_object()) ? coerce(v, sub->get_object()) : v;
    }
    return out;
}

json::value coerce(json::value v, const json::object& schema) {
    const auto type = type_of(schema);
    if (const auto* e = schema.if_contains("enum");
        e != nullptr && e->is_array() && v.is_string()) {
        const auto& values = e->get_array();
        for (const auto& a : kValueAliases) {
            if (v.get_string() == a.from &&
                std::ranges::find(values, json::value(a.from)) == values.end() &&
                std::ranges::find(values, json::value(a.to)) != values.end()) {
                return json::value(a.to);
            }
        }
    }
    if (v.is_string()) {
        const std::string_view s = v.get_string();
        if (type == "integer") {
            std::int64_t n = 0;
            const auto r = std::from_chars(s.data(), s.data() + s.size(), n);
            if (r.ec == std::errc{} && r.ptr == s.data() + s.size()) {
                return n;
            }
        } else if (type == "number") {
            double d = 0;
            const auto r = std::from_chars(s.data(), s.data() + s.size(), d);
            if (r.ec == std::errc{} && r.ptr == s.data() + s.size()) {
                return d;
            }
        } else if (type == "boolean") {
            if (s == "true" || s == "True") {
                return true;
            }
            if (s == "false" || s == "False") {
                return false;
            }
        } else if (type == "array" || type == "object") {
            // Only JSON of that shape replaces the string: "2026" stays a string (and an array
            // of strings wraps it below), never the number 2026.
            if (auto parsed = parse_json(s);
                parsed && (type == "array" ? parsed->is_array() : parsed->is_object())) {
                v = std::move(*parsed);
            }
        }
    }
    if (type == "integer" && v.is_double()) {
        // 20.0 → 20; anything outside int64 or fractional stays a double and fails validation
        const double d = v.get_double();
        if (d >= kInt64Min && d < kInt64End && d == std::trunc(d)) {
            return static_cast<std::int64_t>(d);
        }
    }
    if (type == "array" && !v.is_array() && !v.is_null()) {
        // A lone item where a list is expected: ["x"], not an error.
        if (const auto* items = schema.if_contains("items");
            items != nullptr && items->is_object() && (type_of(items->get_object()) != "array")) {
            json::array one;
            one.push_back(coerce(std::move(v), items->get_object()));
            return one;
        }
    }
    if (v.is_array()) {
        if (const auto* items = schema.if_contains("items");
            items != nullptr && items->is_object()) {
            const bool texts = type_of(items->get_object()) == "string";
            json::array out;
            for (auto& e : v.get_array()) {
                // A list of texts sent in the todo list's shape ({"text": …}): the text is meant.
                const auto* o = texts ? e.if_object() : nullptr;
                const auto* text = o == nullptr ? nullptr : o->if_contains("text");
                out.push_back(
                    text != nullptr && text->is_string() ? *text : coerce(e, items->get_object()));
            }
            return out;
        }
    }
    if (v.is_object() && type == "object") {
        return coerce_object(std::move(v.get_object()), schema);
    }
    return v;
}

bool matches(const json::value& v, std::string_view type) {
    if (type == "string") {
        return v.is_string();
    }
    if (type == "integer") {
        return v.is_int64(); // a uint64 is past INT64_MAX: no tool takes it
    }
    if (type == "number") {
        return v.is_number();
    }
    if (type == "boolean") {
        return v.is_bool();
    }
    if (type == "array") {
        return v.is_array();
    }
    if (type == "object") {
        return v.is_object();
    }
    return true;
}

std::expected<void, std::string>
check(const json::value& v, const json::value& schema_value, const std::string& where);

std::expected<void, std::string>
check(const json::value& v, const json::object& schema, const std::string& where) {
    const auto type = type_of(schema);
    if (v.is_null() && !type.empty() && type != "null") {
        return std::unexpected(std::format(
            "{} is null, but it is required: give a {} (null means absent)", where, type));
    }
    if (type == "integer" &&
        (v.is_uint64() || (v.is_double() && whole_out_of_range(v.get_double())))) {
        return std::unexpected(std::format("{} is out of range (a 64-bit signed integer)", where));
    }
    if (!type.empty() && !matches(v, type)) {
        return std::unexpected(std::format("{} must be {}", where, type));
    }
    if (const auto* e = schema.if_contains("enum"); e != nullptr && e->is_array()) {
        if (std::ranges::find(e->get_array(), v) == e->get_array().end()) {
            return std::unexpected(std::format("{} must be one of {}", where, json::serialize(*e)));
        }
    }
    if (v.is_array()) {
        const auto n = static_cast<std::int64_t>(v.get_array().size());
        if (const auto* m = schema.if_contains("minItems");
            m != nullptr && n < m->to_number<std::int64_t>()) {
            return std::unexpected(
                std::format("{} needs at least {} items", where, m->to_number<std::int64_t>()));
        }
        if (const auto* m = schema.if_contains("maxItems");
            m != nullptr && n > m->to_number<std::int64_t>()) {
            return std::unexpected(
                std::format("{} takes at most {} items", where, m->to_number<std::int64_t>()));
        }
        if (const auto* items = schema.if_contains("items"); items != nullptr) {
            std::size_t i = 0;
            for (const auto& e : v.get_array()) {
                if (auto r = check(e, *items, std::format("{}[{}]", where, i++)); !r) {
                    return r;
                }
            }
        }
    }
    if (v.is_object() && type == "object") {
        const auto& obj = v.get_object();
        const auto* props = schema.if_contains("properties");
        if (const auto* req = schema.if_contains("required"); req != nullptr && req->is_array()) {
            for (const auto& r : req->get_array()) {
                if (r.is_string() && !obj.contains(r.get_string())) {
                    return std::unexpected(std::format("{}missing required field {}",
                                                       where.empty() ? "" : where + ": ",
                                                       std::string_view(r.get_string())));
                }
            }
        }
        // Undeclared fields: refused (a typo the model can fix) unless the schema opens them up
        // with additionalProperties, as MCP servers do.
        // A schema without `properties` declares no field: every field is an extra one, held to
        // additionalProperties when it is given (JSON Schema allows any field when it is not).
        const auto* extra = schema.if_contains("additionalProperties");
        const bool open = extra != nullptr && !(extra->is_bool() && !extra->get_bool());
        const bool declared = props != nullptr && props->is_object();
        if (declared || extra != nullptr) {
            static const json::object kNone;
            const auto& named = declared ? props->get_object() : kNone;
            for (const auto& [k, sub] : obj) {
                const auto* ps = named.if_contains(k);
                const auto field = where.empty() ? std::string(k)
                                                 : std::format("{}.{}", where, std::string_view(k));
                if (ps == nullptr && open) {
                    if (auto r = check(sub, *extra, field); !r) {
                        return r;
                    }
                    continue;
                }
                if (ps == nullptr) {
                    std::string known;
                    for (const auto& [pk, unused] : named) {
                        known += known.empty() ? "" : ", ";
                        known += pk;
                    }
                    return std::unexpected(
                        known.empty() ? std::format("unknown field {}; it takes no fields", field)
                                      : std::format("unknown field {}; fields: {}", field, known));
                }
                if (auto r = check(sub, *ps, field); !r) {
                    return r;
                }
            }
        }
    }
    return {};
}

// A subschema may be an object or a boolean (true: anything, false: nothing).
std::expected<void, std::string>
check(const json::value& v, const json::value& schema_value, const std::string& where) {
    if (schema_value.is_object()) {
        return check(v, schema_value.get_object(), where);
    }
    if (schema_value.is_bool() && !schema_value.get_bool()) {
        return std::unexpected(std::format("{} is not allowed", where));
    }
    return {};
}

} // namespace

std::expected<std::string, std::string> meant_name(std::span<const std::string> names,
                                                   std::string_view called) {
    const auto is_one = [names](std::string_view name) {
        return std::ranges::contains(names, name);
    };
    if (is_one(called)) {
        return std::string(called);
    }
    for (const auto& a : kToolAliases) {
        if (fold(a.from, true) == fold(called, true) && is_one(a.to)) {
            return std::string(a.to);
        }
    }
    for (const bool drop : {false, true}) {
        const auto same = [&](const std::string& n) { return fold(n, drop) == fold(called, drop); };
        const auto hits = std::ranges::count_if(names, same);
        if (hits == 1) {
            return *std::ranges::find_if(names, same);
        }
        if (hits > 1) {
            return std::unexpected(
                std::format("tool name {} is ambiguous; available: {}", called, listed(names)));
        }
    }
    return std::unexpected(std::format("unknown tool {}; available: {}", called, listed(names)));
}

std::vector<std::string_view> allowed_actions(std::span<const Action> actions, Tier tier) {
    std::vector<std::string_view> out;
    for (const auto& a : actions) {
        if (tier == Tier::main || a.read_only) {
            out.push_back(a.name);
        }
    }
    return out;
}

void set_action_enum(json::object& schema, std::span<const std::string_view> allowed) {
    json::array values;
    for (const auto a : allowed) {
        values.emplace_back(a);
    }
    schema["properties"].as_object()["action"].as_object()["enum"] = std::move(values);
}

std::expected<std::string, std::string> resolve_action(const Args& args,
                                                       std::string_view tool,
                                                       std::span<const Action> actions,
                                                       std::span<const std::string_view> allowed,
                                                       std::string_view fallback) {
    std::string list;
    for (const auto a : allowed) {
        list += list.empty() ? "" : ", ";
        list += a;
    }
    const auto* given = args.if_contains("action");
    if (given == nullptr || given->is_null()) {
        if (fallback.empty()) {
            return std::unexpected(std::format("{}: `action` is required: one of {}", tool, list));
        }
        return std::string(fallback);
    }
    if (!given->is_string()) {
        return std::unexpected(std::format("{}: `action` must be a string: one of {}", tool, list));
    }
    const std::string_view name = given->get_string();
    if (std::ranges::find(allowed, name) != allowed.end()) {
        return std::string(name);
    }
    if (std::ranges::any_of(actions, [name](const Action& a) { return a.name == name; })) {
        return std::unexpected(std::format(
            "{}: `{}` is not available to a read-only agent (it changes state): report what "
            "you would do to the main agent, which can run it; available here: {}",
            tool,
            name,
            list));
    }
    return std::unexpected(std::format("{}: unknown action `{}`: one of {}", tool, name, list));
}

std::expected<void, std::string> validate(const json::object& schema, const Args& args) {
    return check(json::value(args), schema, "");
}

namespace {

// The JSON kind a schema type takes, for matching a stray value to a missing field.
bool fits(const json::value& v, std::string_view type) {
    return (type == "string" && v.is_string()) || (type == "integer" && v.is_int64()) ||
           (type == "boolean" && v.is_bool()) || (type == "array" && v.is_array()) ||
           (type == "object" && v.is_object());
}

constexpr std::string_view kMadeUp = "…"; // the text placeholder of a suggestion

json::value placeholder(const json::object& schema);
json::object example_of(const json::object& schema, const json::object& sent);

// A sent value that fits its field, repaired inside: an object (or each object of an array) keeps
// what of it is valid and gets placeholders for what it lacks.
json::value example_value(const json::value& v, const json::object& schema) {
    const auto type = type_of(schema);
    if (type == "object" && v.is_object()) {
        return example_of(schema, v.get_object());
    }
    const auto* items = schema.if_contains("items");
    if (type == "array" && v.is_array() && items != nullptr && items->is_object() &&
        type_of(items->get_object()) == "object") {
        json::array out;
        for (const auto& item : v.get_array()) {
            out.push_back(item.is_object()
                              ? json::value(example_of(items->get_object(), item.get_object()))
                              : placeholder(items->get_object()));
        }
        return out;
    }
    return v;
}

// The smallest valid call: every required field, from what was sent when it fits (a stray key
// whose value fits a missing field is taken as that field: `file` → `path`), else a placeholder;
// then every optional field that was sent valid (the PR a merge names), so the retry still means
// what the call meant.
json::object example_of(const json::object& schema, const json::object& sent) {
    json::object out;
    const auto* props = schema.if_contains("properties");
    if (props == nullptr || !props->is_object()) {
        return out;
    }
    static const json::array kNoneRequired; // web, pr, mcp, task: what was sent valid still counts
    const auto* req = schema.if_contains("required");
    const auto& required = req != nullptr && req->is_array() ? req->get_array() : kNoneRequired;
    const auto& declared = props->get_object();
    std::vector<std::string_view> strays;
    for (const auto& [k, v] : sent) {
        if (!declared.contains(k)) {
            strays.push_back(k);
        }
    }
    for (const auto& r : required) {
        if (!r.is_string() || !declared.contains(r.get_string())) {
            continue;
        }
        const auto name = std::string_view(r.get_string());
        const auto& field = declared.at(name);
        const json::object empty;
        const auto& sub = field.is_object() ? field.get_object() : empty;
        const auto type = type_of(sub);
        if (const auto* v = sent.if_contains(name); v != nullptr && fits(*v, type)) {
            out[name] = example_value(*v, sub);
            continue;
        }
        const auto stray = std::ranges::find_if(
            strays, [&](std::string_view k) { return fits(sent.at(k), type); });
        if (stray != strays.end()) {
            out[name] = sent.at(*stray);
            strays.erase(stray);
            continue;
        }
        out[name] = placeholder(sub);
    }
    for (const auto& [k, v] : sent) {
        if (const auto* field = declared.if_contains(k);
            field != nullptr && !out.contains(k) && check(v, *field, std::string(k))) {
            out[k] = v;
        }
    }
    return out;
}

constexpr std::size_t kShownString = 120;
constexpr std::size_t kShownItems = 8;
constexpr int kDeepest = 8;

// What was sent, small enough to show: strings past kShownString bytes cut (on a character
// boundary, then …), arrays past kShownItems items cut. Built without copying what is cut, so a
// call with megabytes of content costs a preview, not a copy. For showing only: a cut value is
// never offered back as an argument.
json::value preview(const json::value& v, const config::Scrubber* known, int depth = 0) {
    if (v.is_string()) {
        const std::string_view s = v.get_string();
        return s.size() <= kShownString
                   ? v
                   : json::value(std::string(config::first_bytes(s, kShownString, known)) + "…");
    }
    if (depth >= kDeepest && (v.is_array() || v.is_object())) {
        return "…";
    }
    if (v.is_array()) {
        json::array out;
        for (const auto& item : v.get_array()) {
            if (out.size() == kShownItems) {
                out.emplace_back("…");
                break;
            }
            out.push_back(preview(item, known, depth + 1));
        }
        return out;
    }
    if (v.is_object()) {
        json::object out;
        for (const auto& [k, item] : v.get_object()) {
            out[k] = preview(item, known, depth + 1);
        }
        return out;
    }
    return v;
}

// Would preview() cut it?
bool cut(const json::value& v, int depth = 0) {
    if (v.is_string()) {
        return v.get_string().size() > kShownString;
    }
    if (v.is_array() || v.is_object()) {
        if (depth >= kDeepest) {
            return true;
        }
    }
    if (v.is_array()) {
        return v.get_array().size() > kShownItems ||
               std::ranges::any_of(v.get_array(),
                                   [depth](const json::value& i) { return cut(i, depth + 1); });
    }
    if (v.is_object()) {
        return std::ranges::any_of(v.get_object(),
                                   [depth](const auto& kv) { return cut(kv.value(), depth + 1); });
    }
    return false;
}

json::value placeholder(const json::object& schema) {
    const auto type = type_of(schema);
    if (type == "integer") {
        return 1;
    }
    if (type == "boolean") {
        return true;
    }
    if (type == "array") {
        const auto* items = schema.if_contains("items");
        return items != nullptr && items->is_object()
                   ? json::array{placeholder(items->get_object())}
                   : json::array{};
    }
    if (type == "object") {
        return example_of(schema, {});
    }
    if (const auto* e = schema.if_contains("enum");
        e != nullptr && e->is_array() && !e->get_array().empty()) {
        return e->get_array().front();
    }
    return json::string(kMadeUp);
}

// Whether a suggestion holds a text no one sent (kMadeUp): run as it stands it would write that
// placeholder (an edit's missing `new` put an ellipsis over the match), so it is not offered.
bool made_up(const json::value& v) {
    if (v.is_string()) {
        return v.get_string() == kMadeUp;
    }
    if (v.is_array()) {
        return std::ranges::any_of(v.get_array(), made_up);
    }
    if (v.is_object()) {
        return std::ranges::any_of(
            v.get_object(), [](const json::key_value_pair& kv) { return made_up(kv.value()); });
    }
    return false;
}

// "<tool>: <why>; you sent <args>. Try: <tool> <a valid call>": the fix, not the schema.
std::string corrected(const Tool& t,
                      std::string_view why,
                      const json::value& sent,
                      const config::Scrubber* known) {
    constexpr std::size_t kShownArgs = 300;
    auto shown = json::serialize(preview(sent, known));
    if (shown.size() > kShownArgs) {
        shown = std::string(config::first_bytes(shown, kShownArgs, known)) + "…";
    }
    // The suggested call is runnable, so it never holds a value it could not show whole: a big
    // field is left out of it and named, to be sent again as it was.
    json::object small;
    std::vector<std::string_view> as_sent;
    const auto* props = t.schema.if_contains("properties");
    if (sent.is_object()) {
        for (const auto& [k, v] : sent.get_object()) {
            if (!cut(v)) {
                small[k] = v;
            } else if (props != nullptr && props->is_object() && props->get_object().contains(k)) {
                as_sent.push_back(k);
            }
        }
    }
    auto example = example_of(t.schema, small);
    // A declared field sent with a bad value is left out of the suggestion: named, so the model
    // does not think it was kept (an unknown field is named in `why` already).
    std::string dropped;
    for (const auto& [k, v] : small) {
        if (props != nullptr && props->is_object() && props->get_object().contains(k) &&
            !example.contains(k)) {
            dropped += std::format("{}{}", dropped.empty() ? "" : ", ", std::string_view(k));
        }
    }
    // A suggestion that would fail again, is the call that just failed, holds a text made up for a
    // field never sent, or keeps nothing of what was asked, is no help: then the field list in
    // `why` is the whole answer.
    // Checked with the big fields as they were sent.
    auto whole = example;
    for (const auto k : as_sent) {
        whole[k] = sent.get_object().at(k);
    }
    if (!validate(t.schema, whole) || json::value(whole) == sent || made_up(whole) ||
        (whole.empty() && !dropped.empty())) {
        return std::format("{}: {}; you sent {}", t.name, why, shown);
    }
    std::string rest;
    for (const auto k : as_sent) {
        example.erase(k);
        rest += std::format("{}{}", rest.empty() ? "" : ", ", k);
    }
    if (!rest.empty()) {
        rest = std::format(", with {} as you sent {}", rest, as_sent.size() == 1 ? "it" : "them");
    }
    if (!dropped.empty()) {
        rest += std::format(" ({} left out: the value sent was not valid)", dropped);
    }
    return std::format("{}: {}; you sent {}. Try: {} {}{}",
                       t.name,
                       why,
                       shown,
                       t.name,
                       json::serialize(example),
                       rest);
}

} // namespace

const Tool* resolve_tool(const Registry& registry, std::string_view name) {
    auto tool = resolve_name(registry, name);
    return tool ? *tool : nullptr;
}

std::expected<Repaired, std::string> repair(const Registry& registry,
                                            std::string_view name,
                                            const json::value& raw_args,
                                            const config::Scrubber* known) {
    auto tool = resolve_name(registry, name);
    if (!tool) {
        return std::unexpected(tool.error());
    }
    auto args = repair_args(**tool, raw_args, known);
    if (!args) {
        return std::unexpected(std::move(args.error()));
    }
    return Repaired{.tool = *tool, .args = std::move(args->args), .note = std::move(args->note)};
}

namespace {

// web's `look` as models send it: true, a list of sizes, or the address, which belongs into `urls`.
void repair_look(json::object& args) {
    const auto* look = args.if_contains("look");
    if (look == nullptr) {
        return;
    }
    if (const auto* sizes = look->if_array(); sizes != nullptr && !sizes->empty()) {
        args["look"] = sizes->size() == 1 ? sizes->front() : json::value("both");
    }
    if (look->is_bool()) {
        if (look->get_bool()) {
            args["look"] = "desktop";
        } else {
            args.erase("look");
        }
        return;
    }
    const auto* text = look->if_string();
    if (text == nullptr || text->find_first_of(".:/") == json::string::npos) {
        return;
    }
    json::value address = *text;
    args["look"] = "desktop";
    auto* urls = args.if_contains("urls");
    if (urls == nullptr) {
        args["urls"] = json::array{std::move(address)};
    } else if (auto* list = urls->if_array();
               list != nullptr && !std::ranges::contains(*list, address)) {
        list->push_back(std::move(address));
    }
}

} // namespace

std::expected<RepairedArgs, std::string>
repair_args(const Tool& t, const json::value& raw_args, const config::Scrubber* known) {
    json::value v = raw_args;
    if (v.is_string()) {
        auto parsed = parse_json(v.get_string());
        if (!parsed) {
            return std::unexpected(
                corrected(t, "the arguments are not JSON", json::object{}, known));
        }
        v = std::move(*parsed);
    }
    if (v.is_null()) {
        v = json::object{};
    }
    if (!v.is_object()) {
        return std::unexpected(corrected(t, "the arguments must be an object", v, known));
    }
    auto& raw = v.get_object();
    // edit called in the single str_replace shape → edits:[{old,new,all}] (item aliases are
    // mapped by the items schema below)
    if (t.name == "edit" && !raw.contains("edits")) {
        json::object e;
        for (const auto* k : {"old", "new", "all"}) {
            for (const auto& a : kArgAliases) {
                if (a.to == k && raw.contains(a.from)) {
                    e[a.from] = raw[a.from];
                    raw.erase(a.from);
                }
            }
            if (raw.contains(k)) {
                e[k] = raw[k];
                raw.erase(k);
            }
        }
        if (!e.empty()) {
            raw["edits"] = json::array{std::move(e)};
        }
    }
    std::string note;
    if (const auto* props = t.schema.if_contains("properties");
        props != nullptr && props->is_object()) {
        for (const auto& d : kDroppedArgs) {
            if (raw.contains(d.from) && !props->get_object().contains(d.from) &&
                props->get_object().contains(d.instead)) {
                raw.erase(d.from);
                note += std::format("{}[{} ignored: {}]", note.empty() ? "" : "\n", d.from, d.why);
            }
        }
    }
    auto args = coerce_object(std::move(raw), t.schema);
    if (t.name == "web") {
        repair_look(args);
        args = coerce_object(std::move(args), t.schema); // out of its list, "mobile" is "phone"
    }
    if (auto valid = validate(t.schema, args); !valid) {
        return std::unexpected(corrected(t, valid.error(), json::value(args), known));
    }
    return RepairedArgs{.args = std::move(args), .note = std::move(note)};
}

} // namespace lol::tools
