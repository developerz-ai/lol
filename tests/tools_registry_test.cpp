// The registry serves every tool schema of docs/idea/15-contracts.md § 3 / § 3b / § 9 verbatim:
// this test parses the contract's argument notation and compares it field by field with the JSON
// Schema each tool registers. Changing a schema means changing the doc in the same PR.

#include "lol/agent/run.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/mcp/gateway.hpp"
#include "lol/tools/mcp/manager.hpp"

#include "support/tools_fakes.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using namespace lol::tools;
namespace json = boost::json;

namespace {

std::filesystem::path repo_root() {
    return std::filesystem::path(__FILE__).parent_path().parent_path();
}

// The contract notation: {a: string, b?: int (note), c: [string] (1–20), d: [{x, y?: bool}], e:
// p|q}
struct Spec {
    std::string type;  // string, integer, boolean, array, object
    bool open = false; // `object`: any object, its properties are not part of the contract
    std::vector<std::string> enum_values;
    std::map<std::string, std::pair<bool, Spec>> fields; // name → (optional, spec)
    std::shared_ptr<Spec> items;
    std::optional<long> min_items;
    std::optional<long> max_items;
};

class Parser {
public:
    explicit Parser(std::string text) : s_(std::move(text)) {}

    Spec object() {
        Spec spec;
        spec.type = "object";
        expect('{');
        while (peek() != '}') {
            std::string name = word();
            bool optional = false;
            if (peek() == '?') {
                ++i_;
                optional = true;
            }
            Spec field;
            field.type = "string"; // `{path}`: an untyped field is a string
            if (peek() == ':') {
                ++i_;
                field = type();
            }
            note(field);
            spec.fields.emplace(name, std::make_pair(optional, field));
            if (peek() == ',') {
                ++i_;
            }
        }
        expect('}');
        return spec;
    }

private:
    Spec type() {
        if (peek() == '{') {
            return object();
        }
        if (peek() == '[') {
            ++i_;
            Spec arr;
            arr.type = "array";
            arr.items = std::make_shared<Spec>(type());
            expect(']');
            return arr;
        }
        std::vector<std::string> alts{word()};
        while (peek() == '|' || (peek() == '\\' && s_.at(i_ + 1) == '|')) {
            i_ += peek() == '\\' ? 2U : 1U;
            alts.push_back(word());
        }
        Spec t;
        if (alts.size() > 1) {
            t.type = "string";
            t.enum_values = alts;
        } else if (alts[0] == "object") {
            t.type = "object";
            t.open = true;
        } else if (alts[0] == "int") {
            t.type = "integer";
        } else if (alts[0] == "bool" || alts[0] == "false" || alts[0] == "true") {
            t.type = "boolean"; // `draft?: false` = a bool defaulting to false
        } else {
            t.type = "string"; // string, glob, ref: strings on the wire
        }
        return t;
    }

    // "(default 2000)", "(1–20)", "(1-based line)": only an array's item range is checked.
    void note(Spec& field) {
        if (peek() != '(') {
            return;
        }
        const auto close = s_.find(')', i_);
        const auto inner = s_.substr(i_ + 1, close - i_ - 1);
        i_ = close + 1;
        const auto dash = inner.find("–");
        if (field.type == "array" && dash != std::string::npos &&
            std::isdigit(static_cast<unsigned char>(inner.front())) != 0) {
            field.min_items = std::stol(inner.substr(0, dash));
            field.max_items = std::stol(inner.substr(dash + std::string("–").size()));
        }
    }

    std::string word() {
        skip();
        const auto start = i_;
        while (i_ < s_.size() &&
               (std::isalnum(static_cast<unsigned char>(s_[i_])) != 0 || s_[i_] == '_')) {
            ++i_;
        }
        REQUIRE(i_ > start);
        return s_.substr(start, i_ - start);
    }

    char peek() {
        skip();
        return i_ < s_.size() ? s_[i_] : '\0';
    }

    void expect(char c) {
        REQUIRE(peek() == c);
        ++i_;
    }

    void skip() {
        while (i_ < s_.size() && s_[i_] == ' ') {
            ++i_;
        }
    }

    std::string s_;
    std::size_t i_ = 0;
};

// | `name` | `{args}` | result | rows of the § 3, § 3b and § 9 tables.
std::map<std::string, std::string> contract_rows() {
    std::ifstream f(repo_root() / "docs" / "idea" / "15-contracts.md");
    REQUIRE(f);
    std::map<std::string, std::string> rows;
    std::string line;
    while (std::getline(f, line)) {
        if (!line.starts_with("| `")) {
            continue;
        }
        const auto name_end = line.find('`', 3);
        const auto name = line.substr(3, name_end - 3);
        const auto args_start = line.find("| `{", name_end);
        if (args_start == std::string::npos) {
            continue;
        }
        // the args cell is the first backticked {...} of column 2
        const auto open = args_start + 3;
        const auto close = line.find("}`", open);
        REQUIRE(close != std::string::npos);
        rows.emplace(name, line.substr(open, close - open + 1));
    }
    return rows;
}

void compare(const Spec& want, const json::object& got, const std::string& where) {
    INFO(where << ": " << json::serialize(got));
    REQUIRE(got.contains("type"));
    CHECK(got.at("type").as_string() == want.type);
    if (!want.enum_values.empty()) {
        REQUIRE(got.contains("enum"));
        std::vector<std::string> have;
        for (const auto& v : got.at("enum").as_array()) {
            have.emplace_back(v.as_string());
        }
        CHECK(have == want.enum_values);
    }
    if (want.type == "array") {
        REQUIRE(got.contains("items"));
        compare(*want.items, got.at("items").as_object(), where + "[]");
        if (want.min_items) {
            CHECK(got.contains("minItems"));
            CHECK(got.at("minItems").to_number<long>() == lol::test::must(want.min_items));
            CHECK(got.at("maxItems").to_number<long>() == lol::test::must(want.max_items));
        }
    }
    if (want.type == "object" && !want.open) {
        const auto& props =
            got.contains("properties") ? got.at("properties").as_object() : json::object{};
        std::set<std::string> want_names;
        std::set<std::string> want_required;
        for (const auto& [name, f] : want.fields) {
            want_names.insert(name);
            if (!f.first) {
                want_required.insert(name);
            }
        }
        std::set<std::string> have_names;
        for (const auto& [k, v] : props) {
            have_names.emplace(k);
        }
        CHECK(have_names == want_names);
        std::set<std::string> have_required;
        if (got.contains("required")) {
            for (const auto& r : got.at("required").as_array()) {
                have_required.emplace(r.as_string());
            }
        }
        CHECK(have_required == want_required);
        for (const auto& [name, f] : want.fields) {
            if (props.contains(name)) {
                compare(f.second, props.at(name).as_object(), where + "." + name);
            }
        }
    }
}

} // namespace

TEST_CASE("every built-in schema matches the contract", "[tools][registry]") {
    Registry registry;
    REQUIRE(register_builtins(registry, {.forge = true}));
    boost::asio::io_context io;
    mcp::Manager manager(io.get_executor(), mcp::ManagerOptions{}, nullptr, nullptr);
    for (auto& t : mcp::gateway_tools(manager, Tier::main)) {
        const auto added = registry.add(std::move(t));
        REQUIRE(added);
    }
    const auto rows = contract_rows();
    // task, send and ask belong to the agent (slice 07); done_when too, checked below.
    const std::set<std::string> agent_owned{"task", "send", "ask"};
    std::set<std::string> covered;
    for (const auto& [name, args] : rows) {
        if (agent_owned.contains(name)) {
            continue;
        }
        if (name == "done_when") {
            lol::agent::Goal goal("contract");
            const auto tool = lol::agent::done_when_tool(goal);
            CHECK(tool.def.name == name);
            compare(Parser(args).object(), tool.def.schema, name);
            CHECK_FALSE(tool.def.description.empty());
            continue;
        }
        const auto* tool = registry.find(name);
        INFO("tool " << name << " from the contract");
        REQUIRE(tool != nullptr);
        compare(Parser(args).object(), tool->schema, name);
        CHECK_FALSE(tool->description.empty());
        covered.insert(name);
    }
    // and nothing is registered that the contract does not describe
    for (const auto& t : registry.all()) {
        INFO("registered tool " << t.name);
        CHECK(covered.contains(t.name));
    }
}

TEST_CASE("built-in registration order is stable", "[tools][registry]") {
    Registry a;
    Registry b;
    REQUIRE(register_builtins(a, {}));
    REQUIRE(register_builtins(b, {}));
    CHECK(json::serialize(a.definitions()) == json::serialize(b.definitions()));
    CHECK(a.names().front() == "bash");
    CHECK(a.find("done_when") == nullptr);
    CHECK(a.find("pr") == nullptr);
}

TEST_CASE("the read-only tier registers read tools only", "[tools][registry]") {
    Registry r;
    REQUIRE(register_builtins(r, {.forge = true, .tier = Tier::read_only}));
    for (const auto* write : {"bash", "edit", "write", "todo", "done_when", "pr_write"}) {
        INFO(write);
        CHECK(r.find(write) == nullptr);
    }
    for (const auto* read : {"read", "grep", "glob", "web", "skill", "pr"}) {
        INFO(read);
        CHECK(r.find(read) != nullptr);
    }
}

TEST_CASE("resolve_action: unknown, missing, and refused for the tier", "[tools][registry]") {
    constexpr std::array<Action, 3> actions{Action{.name = "status", .read_only = true},
                                            Action{.name = "list", .read_only = true},
                                            Action{.name = "merge", .read_only = false}};
    const auto ro = allowed_actions(actions, Tier::read_only);
    const auto all = allowed_actions(actions, Tier::main);
    CHECK(ro.size() == 2);
    CHECK(all.size() == 3);

    const auto unknown = resolve_action({{"action", "nope"}}, "t", actions, all, "status");
    REQUIRE_FALSE(unknown);
    CHECK(unknown.error().find("unknown action `nope`: one of status, list, merge") !=
          std::string::npos);

    const auto refused = resolve_action({{"action", "merge"}}, "t", actions, ro, "status");
    REQUIRE_FALSE(refused);
    CHECK(refused.error().find("not available to a read-only agent") != std::string::npos);
    CHECK(refused.error().find("main agent") != std::string::npos);

    const auto required = resolve_action({}, "t", actions, all, "");
    REQUIRE_FALSE(required);
    CHECK(required.error().find("`action` is required") != std::string::npos);

    CHECK(resolve_action({}, "t", actions, all, "status") == std::string("status"));
    CHECK(resolve_action({{"action", nullptr}}, "t", actions, all, "list") == std::string("list"));
    CHECK(resolve_action({{"action", "merge"}}, "t", actions, all, "status") ==
          std::string("merge"));

    auto schema = lol::tools::schema(
        R"json({"type":"object","properties":{"action":{"type":"string","description":"d"}}})json");
    set_action_enum(schema, ro);
    CHECK(json::serialize(schema.at("properties").at("action")) ==
          R"({"type":"string","description":"d","enum":["status","list"]})");
}
