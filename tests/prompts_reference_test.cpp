// Reference lint (findings/tests.md PS-lint): every `tool {param}` and `tool {param: "value"}`
// that prompts/ and skills/ write in backticks names a tool, a parameter and an enum value of
// docs/idea/15-contracts.md (which tools_registry_test.cpp holds equal to the registry); every
// `/command` is one lol has; every `skill <name>` is a built-in skill. A prompt that promises
// what is not there costs a refused call each time a model believes it.

#include "lol/tools/skill.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;

namespace {

fs::path repo_root() {
    return LOL_SOURCE_DIR;
}

std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())) != 0) {
        s.remove_prefix(1);
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())) != 0) {
        s.remove_suffix(1);
    }
    return s;
}

std::string ident(std::string_view s) {
    std::string out;
    for (const char c : s) {
        if (std::isalnum(static_cast<unsigned char>(c)) == 0 && c != '_') {
            break;
        }
        out += c;
    }
    return out;
}

// The top-level pieces of "{a: x, b?: p|q, c: [{d}]}", split at depth-1 commas.
std::vector<std::string_view> fields(std::string_view object) {
    std::vector<std::string_view> out;
    if (object.size() < 2) {
        return out;
    }
    object = object.substr(1, object.size() - 2);
    int depth = 0;
    bool quoted = false;
    std::size_t start = 0;
    for (std::size_t i = 0; i < object.size(); ++i) {
        const char c = object[i];
        if (c == '"') {
            quoted = !quoted;
        } else if (!quoted && (c == '{' || c == '[' || c == '(')) {
            ++depth;
        } else if (!quoted && (c == '}' || c == ']' || c == ')')) {
            --depth;
        } else if (!quoted && c == ',' && depth == 0) {
            out.push_back(trim(object.substr(start, i - start)));
            start = i + 1;
        }
    }
    if (const auto last = trim(object.substr(start)); !last.empty()) {
        out.push_back(last);
    }
    return out;
}

struct Param {
    std::set<std::string> values; // enum values; empty = any
};

using Tools = std::map<std::string, std::map<std::string, Param>>;

// | `name` | `{args}` | … rows of 15-contracts.md: tool → param → enum values.
Tools contract() {
    std::ifstream f(repo_root() / "docs" / "idea" / "15-contracts.md");
    REQUIRE(f);
    Tools tools;
    for (std::string line; std::getline(f, line);) {
        if (!line.starts_with("| `")) {
            continue;
        }
        const auto name_end = line.find('`', 3);
        const auto args = line.find("| `{", name_end);
        if (args == std::string::npos) {
            continue;
        }
        const auto close = line.find("}`", args);
        REQUIRE(close != std::string::npos);
        std::string row = line.substr(args + 3, close - args - 2);
        for (auto at = row.find("\\|"); at != std::string::npos; at = row.find("\\|", at)) {
            row.replace(at, 2, "|");
        }
        auto& params = tools[line.substr(3, name_end - 3)];
        for (const auto field : fields(row)) {
            Param p;
            const auto colon = field.find(':');
            if (colon != std::string_view::npos) {
                auto type = trim(field.substr(colon + 1));
                type = type.substr(0, type.find_first_of(" ("));
                if (type.contains('|')) {
                    for (std::size_t s = 0; s <= type.size();) {
                        const auto bar = std::min(type.find('|', s), type.size());
                        p.values.emplace(trim(type.substr(s, bar - s)));
                        s = bar + 1;
                    }
                }
            }
            params.emplace(ident(field), std::move(p));
        }
    }
    return tools;
}

struct Source {
    fs::path path;
    std::string text;
};

std::vector<Source> prompt_files() {
    std::vector<Source> out;
    for (const auto* dir : {"prompts", "skills"}) {
        for (const auto& e : fs::recursive_directory_iterator(repo_root() / dir)) {
            if (e.is_regular_file() && e.path().extension() == ".md") {
                out.push_back({fs::relative(e.path(), repo_root()), slurp(e.path())});
            }
        }
    }
    return out;
}

// Every `…` span of a markdown text (fenced code blocks are examples, not promises: skipped).
std::vector<std::string_view> code_spans(std::string_view text) {
    std::vector<std::string_view> out;
    std::size_t i = 0;
    while (i < text.size()) {
        if (text.substr(i).starts_with("```")) {
            const auto end = text.find("```", i + 3);
            i = end == std::string_view::npos ? text.size() : end + 3;
            continue;
        }
        if (text[i] != '`') {
            ++i;
            continue;
        }
        const auto end = text.find('`', i + 1);
        if (end == std::string_view::npos) {
            break;
        }
        out.push_back(text.substr(i + 1, end - i - 1));
        i = end + 1;
    }
    return out;
}

// The problems in one `tool {…}` span; empty when it is not a tool reference at all.
std::vector<std::string> check_span(std::string_view span, const Tools& tools) {
    const auto brace = span.find(" {");
    if (brace == std::string_view::npos || !span.ends_with('}')) {
        return {};
    }
    const auto name = std::string{span.substr(0, brace)};
    if (name.empty() || ident(name) != name) {
        return {};
    }
    const auto tool = tools.find(name);
    if (tool == tools.end()) {
        return {"no tool `" + name + "`"};
    }
    std::vector<std::string> problems;
    for (const auto field : fields(span.substr(brace + 1))) {
        const auto param = ident(field);
        if (param.empty()) {
            continue;
        }
        const auto p = tool->second.find(param);
        if (p == tool->second.end()) {
            problems.push_back("`" + name + "` has no parameter `" + param + "`");
            continue;
        }
        const auto colon = field.find(':');
        if (colon == std::string_view::npos || p->second.values.empty()) {
            continue;
        }
        auto value = trim(field.substr(colon + 1));
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
            value = value.substr(1, value.size() - 2);
            if (!p->second.values.contains(std::string{value})) {
                problems.push_back("`" + name + " {" + param + "}` has no value `" +
                                   std::string{value} + "`");
            }
        }
    }
    return problems;
}

std::set<std::string> commands() {
    // The seven of CLAUDE.md (four have a prompt), and the REPL's own.
    std::set<std::string> out{"model", "effort", "resume", "exit", "clear"};
    for (const auto& e : fs::directory_iterator(repo_root() / "prompts" / "commands")) {
        out.insert(e.path().stem().string());
    }
    return out;
}

// What the skill tool loads: a built-in skill, else the prompt of one of the commands it knows
// (src/lol/tools/skill.cpp, command_body): not every command, so asked, not listed from disk.
std::set<std::string> skills() {
    std::set<std::string> out;
    for (const auto& c : lol::tools::command_skills()) {
        out.emplace(c.name);
    }
    for (const auto& e : fs::directory_iterator(repo_root() / "skills")) {
        if (fs::exists(e.path() / "SKILL.md")) {
            out.insert(e.path().filename().string());
        }
    }
    return out;
}

// Every problem in `text`, each as "<what>".
std::vector<std::string> lint(std::string_view text,
                              const Tools& tools,
                              const std::set<std::string>& known_commands,
                              const std::set<std::string>& known_skills) {
    std::vector<std::string> problems;
    for (const auto span : code_spans(text)) {
        for (auto& p : check_span(span, tools)) {
            problems.push_back(std::move(p));
        }
        if (span.size() > 1 && span.front() == '/' && span.find('/', 1) == std::string_view::npos) {
            const auto name = ident(span.substr(1));
            if (!name.empty() && name.size() == span.substr(1, span.find(' ') - 1).size() &&
                !known_commands.contains(name)) {
                problems.push_back("no command `/" + name + "`");
            }
        }
        if (span.starts_with("skill ") && !span.contains('{')) {
            // The skill tool's rule (src/lol/tools/skill.cpp): the first word is the name, the
            // rest the args ("planx ship the v2 api").
            const auto words = trim(span.substr(6));
            const auto name = std::string{words.substr(0, words.find(' '))};
            if (!name.empty() && !name.starts_with('<') && !known_skills.contains(name)) {
                problems.push_back("no skill `" + name + "`");
            }
        }
    }
    return problems;
}

} // namespace

TEST_CASE("reference lint: a wrong tool, parameter, value, command or skill is caught",
          "[prompts]") {
    const Tools tools{{"bash", {{"command", {}}, {"background", {}}}},
                      {"pr", {{"action", {.values = {"status", "wait"}}}}}};
    const std::set<std::string> cmds{"feature"};
    const std::set<std::string> sks{"review"};
    CHECK(lint("use `bash {until}` here", tools, cmds, sks) ==
          std::vector<std::string>{"`bash` has no parameter `until`"});
    CHECK(lint("`wait {seconds: 3}`", tools, cmds, sks) ==
          std::vector<std::string>{"no tool `wait`"});
    CHECK(lint(R"(`pr {action:"merge"}`)", tools, cmds, sks) ==
          std::vector<std::string>{"`pr {action}` has no value `merge`"});
    CHECK(lint("run `/ship` then `skill land`", tools, cmds, sks) ==
          std::vector<std::string>{"no command `/ship`", "no skill `land`"});
    // Taken: what exists, paths, prose in backticks, examples in fences.
    CHECK(
        lint(R"(`bash {command, background: true}` `pr {action:"wait"}` `/feature` `skill review`)",
             tools,
             cmds,
             sks)
            .empty());
    CHECK(lint("`/usr/bin` `.env*`/vault `a {b}` is not a tool? `x`", tools, cmds, sks) ==
          std::vector<std::string>{"no tool `a`"});
    CHECK(lint("```\nbash {nope}\n```", tools, cmds, sks).empty());
    // The skill tool's own rule: the name is the first word, the rest is the args.
    CHECK(lint("`skill review the v2 api`", tools, cmds, sks).empty());
    CHECK(lint("`skill land the v2 api`", tools, cmds, sks) ==
          std::vector<std::string>{"no skill `land`"});
}

TEST_CASE("reference lint: a built-in command loads by the skill tool too", "[prompts]") {
    // src/lol/tools/skill.cpp falls back to prompts/commands/<name>.md.
    const auto sks = skills();
    CHECK(sks.contains("planx"));
    CHECK(sks.contains("feature"));
    CHECK(sks.contains("init"));
}

TEST_CASE("reference lint: prompts and skills name only what lol has", "[prompts]") {
    const auto tools = contract();
    REQUIRE(tools.contains("bash"));
    REQUIRE(tools.at("pr").at("action").values.contains("wait"));
    const auto cmds = commands();
    const auto sks = skills();
    for (const auto& file : prompt_files()) {
        INFO(file.path.string());
        CHECK(lint(file.text, tools, cmds, sks) == std::vector<std::string>{});
    }
}
