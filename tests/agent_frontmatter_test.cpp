#include "lol/agent/frontmatter.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using lol::agent::parse_frontmatter;

TEST_CASE("frontmatter: block scalars are one value, never invented fields",
          "[agent][frontmatter]") {
    // Failure first: `>` was the description, and `Use when: …` a field of its own.
    const auto fm = parse_frontmatter("---\n"
                                      "name: verify\n"
                                      "description: >\n"
                                      "  Prove a change.\n"
                                      "  Use when: before a commit.\n"
                                      "\n"
                                      "  Second paragraph.\n"
                                      "notes: |-\n"
                                      "  line one\n"
                                      "    indented two\n"
                                      "tools: [read]\n"
                                      "---\nbody");
    CHECK(fm.get("description") == "Prove a change. Use when: before a commit.\nSecond paragraph.");
    CHECK(fm.get("notes") == "line one\n  indented two");
    CHECK_FALSE(fm.get("Use when").has_value());
    CHECK(fm.list("tools") == std::vector<std::string>{"read"});
    CHECK(fm.get("name") == "verify");
    CHECK(fm.body == "body");
}

TEST_CASE("frontmatter: a plain scalar carried on to an indented line stays one value",
          "[agent][frontmatter]") {
    const auto fm = parse_frontmatter("---\ndescription: Use this skill\n  when: tests fail\n"
                                      "model: m\n---\n");
    CHECK(fm.get("description") == "Use this skill when: tests fail");
    CHECK_FALSE(fm.get("when").has_value());
    CHECK(fm.get("model") == "m");
}

TEST_CASE("frontmatter: an empty block scalar and a block list still read",
          "[agent][frontmatter]") {
    const auto fm = parse_frontmatter("---\ndescription: |\nglobs:\n  - a/**\n  - b/**\n---\n");
    CHECK_FALSE(fm.get("description").has_value());
    CHECK(fm.list("globs") == std::vector<std::string>{"a/**", "b/**"});
}

TEST_CASE("frontmatter: an indented --- inside a block scalar is its text, not the closing fence",
          "[agent][frontmatter]") {
    const auto fm = parse_frontmatter("---\n"
                                      "description: |\n"
                                      "  Before.\n"
                                      "  ---\n"
                                      "  After.\n"
                                      "model: m\n"
                                      "---\nbody");
    CHECK(fm.get("description") == "Before.\n---\nAfter.");
    CHECK(fm.get("model") == "m");
    CHECK(fm.body == "body");
}
