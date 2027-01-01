#include "lol/simd/utf8.hpp"
#include "lol/tools/web/host.hpp"
#include "lol/tools/web/html.hpp"

#include "support/tools_web_fakes.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <ctime>
#include <format>
#include <limits>
#include <random>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace lol::tools::web;

TEST_CASE("malformed HTML never crashes and keeps its text", "[tools][web][html]") {
    CHECK(extract("", "https://a.example/", false).markdown.empty());
    CHECK(extract("<p>unclosed <b>bold <i>both", "https://a.example/", false).markdown ==
          "unclosed **bold *both***");
    CHECK(extract("a < b and <3 hearts", "https://a.example/", false).markdown ==
          "a < b and <3 hearts");
    CHECK(extract("<div attr='x' other=\"y\" bare>text</span></div>", "https://a.example/", false)
              .markdown == "text");
    std::string deep;
    for (int i = 0; i < 5000; ++i) {
        deep += "<div>";
    }
    deep += "bottom";
    CHECK(extract(deep, "https://a.example/", false).markdown == "bottom");
}

TEST_CASE("a page nested deeper than any is followed fits the stack a thread has by default",
          "[tools][web][html]") {
    // lol reads pages on threads: 8 MiB of stack on Linux, 512 KiB on macOS, and nobody asked.
    const auto* level = GENERATE("<div>",
                                 "<blockquote>",
                                 "<ul><li>",
                                 "<ol><li><p>",
                                 "<b><i>",
                                 "<a href=x>",
                                 "<table><tr><td>",
                                 "<h2><code>",
                                 "<section><details>");
    INFO(level);
    std::string deep = "<body>";
    for (int i = 0; i < 2000; ++i) {
        deep += level;
    }
    deep += "bottom";
    std::string whole;
    std::jthread([&] {
        whole = extract(deep, "https://a.example/", false).markdown;
        (void)extract(deep, "https://a.example/", true);
    }).join();
    // Text that the deepest level leaves in a table outside any cell is none of the page's.
    CHECK((whole.contains("bottom") || std::string_view(level).starts_with("<table>")));
}

TEST_CASE("entities decode, unknown ones stay literal", "[tools][web][html]") {
    CHECK(decode_entities("a &amp; b &lt;c&gt; &quot;d&quot; &#39;e&#39; &#x41;&#66;") ==
          "a & b <c> \"d\" 'e' AB");
    CHECK(decode_entities("&mdash;&nbsp;&hellip;") == "— …");
    CHECK(decode_entities("&nosuch; & alone &#xZZ;") == "&nosuch; & alone &#xZZ;");
    CHECK(decode_entities("&#0;") == "\xEF\xBF\xBD");
}

TEST_CASE("a hidden article never beats a visible main", "[tools][web][html]") {
    const auto page = extract("<body><div hidden><article><p>hidden text that must not show up "
                              "anywhere</p></article></div><main><p>the visible main text of "
                              "this page</p></main></body>",
                              "https://a.example/");
    CHECK(page.markdown == "the visible main text of this page");
}

TEST_CASE("one very wide row cuts the table instead of padding every row", "[tools][web][html]") {
    std::string html = "<table><tr>";
    for (int i = 0; i < 1000; ++i) {
        html += "<td>c</td>";
    }
    html += "</tr>";
    for (int i = 0; i < 1000; ++i) {
        html += "<tr><td>r</td></tr>";
    }
    html += "</table>";
    const auto md = extract(html, "https://a.example/", false).markdown;
    CHECK(md.ends_with("[table cut at 64 columns]"));
    CHECK(md.size() < 1001UZ * 64 * 5); // 64 columns of " x |" per row, not 1000
}

TEST_CASE("bare ampersands decode in one pass and keep their text", "[tools][web][html]") {
    std::string text;
    for (int i = 0; i < 20000; ++i) {
        text += "a & b ";
    }
    CHECK(decode_entities(text) == text);
    CHECK(decode_entities("&amp;" + std::string(40, 'x') + ";") ==
          "&" + std::string(40, 'x') + ";");
}

TEST_CASE("relative URLs resolve against the base", "[tools][web][html]") {
    CHECK(resolve_url("https://a.example/x/y", "z") == "https://a.example/x/z");
    CHECK(resolve_url("https://a.example/x/y", "/root") == "https://a.example/root");
    CHECK(resolve_url("https://a.example/x/y", "//cdn.example/p") == "https://cdn.example/p");
    CHECK(resolve_url("https://a.example/x/y", "http://b.example/") == "http://b.example/");
    CHECK(resolve_url("https://a.example/x/y", "../up?q=1") == "https://a.example/up?q=1");
    CHECK_FALSE(resolve_url("not a url", "rel"));
}

TEST_CASE("the article is extracted and page chrome dropped", "[tools][web][html]") {
    const auto html = lol::test::web_fixture("article.html");
    const auto doc = parse_html(html);
    REQUIRE_FALSE(find_all(*doc, "title").empty());
    CHECK(text_of(*find_all(*doc, "title").front()) == "Ring buffers in practice — Example Blog");
    const auto page = extract(html, "https://blog.example/posts/ring");
    CHECK(page.title == "Ring buffers in practice — Example Blog");
    CHECK(page.markdown == lol::test::web_fixture("article.md"));
    CHECK(page.markdown.find("cookies") == std::string::npos);
    CHECK(page.markdown.find("Archive") == std::string::npos);
    CHECK(page.markdown.find("Share") == std::string::npos);
    CHECK(page.markdown.find("window.track") == std::string::npos);
}

TEST_CASE("without an article the densest text block wins", "[tools][web][html]") {
    const auto page = extract(lol::test::web_fixture("densest.html"), "https://a.example/");
    CHECK(page.markdown.starts_with("This is the first paragraph"));
    CHECK(page.markdown.find("[A](") == std::string::npos);
    const auto whole = extract(lol::test::web_fixture("densest.html"), "https://a.example/", false);
    CHECK(whole.markdown.find("[A](/a)") != std::string::npos);
}

TEST_CASE("titles fall back to og:title, then the first h1", "[tools][web][html]") {
    CHECK(extract("<meta property=\"og:title\" content=\" OG  title \"><h1>H</h1>", "https://a/")
              .title == "OG title");
    CHECK(extract("<h1>The <b>h1</b></h1>", "https://a/").title == "The h1");
}

TEST_CASE("markdown covers headings, lists, code, quotes, tables and links", "[tools][web][html]") {
    const auto md = [](std::string_view html) {
        return extract(html, "https://a.example/d/", false).markdown;
    };
    CHECK(md("<h3>Three</h3><p>x</p>") == "### Three\n\nx");
    CHECK(md("<ul><li>a<li>b</ul>") == "- a\n- b");
    CHECK(md("<ol><li>one</li><li>two<ol><li>inner</li></ol></li></ol>") ==
          "1. one\n2. two\n   1. inner");
    CHECK(md("<pre class=\"lang-py\">x = 1\n\n  y</pre>") == "```py\nx = 1\n\n  y\n```");
    CHECK(md("<blockquote>q<p>r</p></blockquote>") == "> q\n>\n> r");
    CHECK(md("<table><tr><td>a</td><td>b|c</td></tr><tr><td>1</td></tr></table>") ==
          "| a | b\\|c |\n| --- | --- |\n| 1 |  |");
    CHECK(md("<p><a href=\"x\">rel</a> <a href=\"#top\">anchor</a> <a "
             "href=\"javascript:void(0)\">js</a></p>") == "[rel](/d/x) anchor js");
    CHECK(md("<p>a<br>b</p><hr><p>c</p>") == "a\nb\n\n---\n\nc");
    CHECK(md("<base href=\"https://cdn.example/\"><a href=\"f\">f</a>") ==
          "[f](https://cdn.example/f)");
    CHECK(md("<dl><dt>term</dt><dd>def</dd></dl>") == "**term**\ndef");
    CHECK(md("<p hidden>no</p><p style=\"display: none\">no</p><p>yes</p>") == "yes");
    // a code delimiter outlasts the backticks inside; a sample keeps its blank lines
    CHECK(md("<p><code>a`b</code></p>") == "``a`b``");
    CHECK(md("<pre>```\nx\n```</pre>") == "````\n```\nx\n```\n````");
    CHECK(md("<pre>s = \"\"\"a\n\n\n\nb\"\"\"</pre>") == "```\ns = \"\"\"a\n\n\n\nb\"\"\"\n```");
    // colspan keeps the cells after it under their own headers
    CHECK(md("<table><tr><th>A</th><th>B</th><th>C</th></tr><tr><td colspan=2>Group</td>"
             "<td>9</td></tr></table>") == "| A | B | C |\n| --- | --- | --- |\n| Group |  | 9 |");
}

TEST_CASE("a link is written once, short, and only when it leads somewhere", "[tools][web][html]") {
    const auto md = [](std::string_view html) {
        return extract(html, "https://a.example/d/page?v=1#part", false).markdown;
    };
    // the page's own host is in the heading above the text; another host is not
    CHECK(md("<p><a href=\"/x\">x</a> <a href=\"https://b.example/x\">bx</a></p>") ==
          "[x](/x) [bx](https://b.example/x)");
    // `a.example` as a prefix of another host is another host
    CHECK(md("<a href=\"https://a.example.org/x\">x</a>") == "[x](https://a.example.org/x)");
    // what a <base> moves to another host stays whole
    CHECK(md("<base href=\"https://b.example/\"><a href=\"f\">f</a>") ==
          "[f](https://b.example/f)");
    CHECK(md("<p><a href=\"/x\">the lock</a>, again <a href=\"/x\">lock</a></p>") ==
          "[the lock](/x), again lock");
    CHECK(md("<p><a href=\"/d/page?v=1#other\">below</a></p>") == "below");
    CHECK(md("<a href=\"/new?body=" + std::string(400, 'x') + "\">Report</a>") == "Report");
    CHECK(md("<h2>Usage<a class=\"headerlink\" href=\"#usage\">\u00B6</a></h2>") == "## Usage");
    CHECK(md("<h2>Root <a href=\"#root\">\u200B</a></h2>") == "## Root");
    CHECK(md("<p>as shown<a href=\"#fn1\">1</a></p>") == "as shown1"); // a footnote's mark is text
}

TEST_CASE("a badge is its text, and a picture's bytes are never text", "[tools][web][html]") {
    const auto md = [](std::string_view html) {
        return extract(html, "https://a.example/", false).markdown;
    };
    CHECK(md("<p><a href=\"https://ci.example/run\"><img src=\"https://proxy.example/68747470\" "
             "alt=\"Build Status\"></a></p>") == "[Build Status](https://ci.example/run)");
    CHECK(md("<img alt=\"a chart\" src=\"data:image/png;base64,iVBORw0KGgo\">") ==
          "[picture: a chart]");
    CHECK(md("<p><a href=\"/ann\"><img class=\"avatar\" src=\"/u/1\" alt=\"@ann\"></a> "
             "<a href=\"/ann\">ann</a> wrote</p>") == "[ann](/ann) wrote");
}

TEST_CASE("tables that only lay a page out are not written as tables", "[tools][web][html]") {
    const auto md = [](std::string_view html) {
        return extract(html, "https://a.example/", false).markdown;
    };
    // a highlighter's line numbers beside the code
    CHECK(md("<table><tr><td class=\"linenos\"><pre>1\n2</pre></td><td><pre>a = 1\nb = 2</pre></td>"
             "</tr></table>") == "```\na = 1\nb = 2\n```");
    // a spacer column and a spacer row
    CHECK(md("<table><tr><td></td><td>a</td><td>b</td></tr><tr><td></td><td></td><td></td></tr>"
             "<tr><td></td><td>1</td><td>2</td></tr></table>") ==
          "| a | b |\n| --- | --- |\n| 1 | 2 |");
    // nor is what they hide
    CHECK(md("<table><tr "
             "hidden><td><pre>no</pre></td></tr><tr><td><pre>yes</pre></td></tr></table>") ==
          "```\nyes\n```");
    CHECK(md("<table><tr hidden><td class=\"blob-code\"><span>no</span></td></tr><tr>"
             "<td class=\"blob-code\"><span>yes</span></td></tr></table>") == "```diff\n yes\n```");
    // a table with headers is one, code in its cells or not
    CHECK(md("<table><tr><th>Command</th><th>Effect</th></tr><tr><td><pre>ls -a</pre></td>"
             "<td>lists</td></tr></table>") ==
          "| Command | Effect |\n| --- | --- |\n| `ls -a` | lists |");
    // whatever hides in it
    const std::string hidden = "<pre>a\nb</pre>";
    CHECK(md("<table><tr><th>Command</th><th>Effect</th></tr><tr hidden><td>" + hidden +
             "</td></tr><tr><td><pre>ls -a</pre></td><td>lists<div hidden>" + hidden +
             "</div></td></tr></table>") ==
          "| Command | Effect |\n| --- | --- |\n| `ls -a` | lists |");
    // but a row cannot hold lines
    CHECK(md("<table><tr><th>Code</th></tr><tr><td><pre>if a:\n  b</pre></td></tr></table>") ==
          "Code\n\n```\nif a:\n  b\n```");
    // GitHub's review thread: the sign is a class name
    CHECK(md("<table><tr><td class=\"blob-num\" data-line-number=\"7\"></td>"
             "<td class=\"blob-code blob-code-context\">\n   <span>if (x) {</span>\n</td></tr>"
             "<tr><td class=\"blob-num\"></td><td class=\"blob-code blob-code-deletion\">\n   "
             "<span>\ta();</span>\n</td></tr><tr><td class=\"blob-num\"></td>"
             "<td class=\"blob-code blob-code-addition\">\n   <span>\tb();</span>\n</td></tr>"
             "</table>") == "```diff\n if (x) {\n-\ta();\n+\tb();\n```");
    // or code beside the marks in it
    CHECK(
        md("<table><tr><td class=\"blob-code blob-code-addition\">return <span>1</span>;</td></tr>"
           "<tr><td class=\"blob-code\">\n    if <b>a</b> <b>b</b>\n  </td></tr></table>") ==
        "```diff\n+return 1;\n if a b\n```");
}

TEST_CASE("a link's path is never one that names another host", "[tools][web][html]") {
    CHECK(extract("<p><a href=\"https://a.example//docs.example/x\">x</a> <a href=\"/y\">y</a></p>",
                  "https://a.example/",
                  false)
              .markdown == "[x](https://a.example//docs.example/x) [y](/y)");
}

TEST_CASE("a code sample without <pre> keeps its lines", "[tools][web][html]") {
    const auto md = [](std::string_view html) {
        return extract(html, "https://a.example/", false).markdown;
    };
    CHECK(md("<div><code class=\"language-sh\">curl -L \\\n  https://api.example</code></div>") ==
          "```sh\ncurl -L \\\n  https://api.example\n```");
    CHECK(md("<div>set <code>a\nb</code> here</div>") == "set `a b` here"); // a wrapped line
}

TEST_CASE("blocks inside a page's own element or a <span> keep their lines", "[tools][web][html]") {
    const auto md = [](std::string_view html) {
        return extract(html, "https://a.example/", false).markdown;
    };
    CHECK(md("<x-app><h2>One</h2><p>first</p><p>second</p></x-app>") ==
          "## One\n\nfirst\n\nsecond");
    CHECK(md("<span><p>first</p><pre>a\nb</pre></span>") == "first\n\n```\na\nb\n```");
    CHECK(md("<p>a <span>b</span> c</p>") == "a b c");
}

TEST_CASE("menus of the sites developers read are chrome", "[tools][web][html]") {
    const auto page = extract(
        "<body><main><div class=\"toc\"><ul><li>1 Contents</li></ul></div><p>The article itself, "
        "long enough to be the page.</p><clipboard-copy>Copy link</clipboard-copy>"
        "<span class=\"d-none\">Loading</span><span class=\"d-none d-md-block\">Wide too</span>"
        "<div class=\"navbox\">Every other article</div></main></body>",
        "https://a.example/");
    CHECK(page.markdown.contains("The article itself"));
    CHECK(page.markdown.contains("Wide too"));
    CHECK_FALSE(page.markdown.contains("Contents"));
    CHECK_FALSE(page.markdown.contains("Copy link"));
    CHECK_FALSE(page.markdown.contains("Loading"));
    CHECK_FALSE(page.markdown.contains("Every other"));
}

TEST_CASE("a row of wide colspans stops at the column budget", "[tools][web][html]") {
    std::string row;
    for (int i = 0; i < 20'000; ++i) {
        row += "<td colspan=64>c</td>";
    }
    const auto out =
        extract("<table><tr>" + row + "</tr></table>", "https://a.example/", false).markdown;
    CHECK(out.find("[table cut at") != std::string::npos);
    CHECK(out.size() < 4096); // one row of the budget, not 20,000 cells of 64 columns
}

TEST_CASE("an article's own header is content; the site header is chrome", "[tools][web][html]") {
    const auto page = extract("<body><header><p>Site banner menu</p></header><article><header>"
                              "<h1>The headline</h1><p>The opening paragraph of the story.</p>"
                              "</header><p>The body of the story continues here.</p></article>"
                              "</body>",
                              "https://a.example/");
    CHECK(page.markdown.find("The headline") != std::string::npos);
    CHECK(page.markdown.find("The opening paragraph") != std::string::npos);
    CHECK(page.markdown.find("Site banner") == std::string::npos);
}

TEST_CASE("a script's raw text ends only at its own end tag", "[tools][web][html]") {
    const auto md = extract("<script>var s = \"</scripture> more code();\";</script><p>visible</p>",
                            "https://a.example/",
                            false)
                        .markdown;
    CHECK(md == "visible");
}

TEST_CASE("meta refresh targets are found", "[tools][web][html]") {
    CHECK(meta_refresh("<meta http-equiv=\"Refresh\" content=\"0; URL='/next?a=1'\">") ==
          "/next?a=1");
    CHECK(meta_refresh("<meta http-equiv=refresh content=\"5;url=https://b.example/\">") ==
          "https://b.example/");
    CHECK_FALSE(meta_refresh("<meta http-equiv=\"refresh\" content=\"30\">"));
    // a target without `url=` whose path holds "url" is kept whole
    CHECK(meta_refresh("<meta http-equiv=\"refresh\" content=\"0; /url-guide\">") == "/url-guide");
    CHECK_FALSE(meta_refresh("<p>no meta</p>"));
}

TEST_CASE("the DOM exposes classes and attributes for the search parsers", "[tools][web][html]") {
    const auto doc =
        parse_html("<a class=\"x result__a y\" href='h'>T</a><script>if (a<b) {}</script>");
    const auto links = find_all(*doc, "a");
    REQUIRE(links.size() == 1);
    CHECK(links[0]->has_class("result__a"));
    CHECK_FALSE(links[0]->has_class("result"));
    CHECK(links[0]->attr("href") == "h");
    CHECK(text_of(*doc) == "T");
}

TEST_CASE("a template inside a template stays inert to the outer end tag", "[tools][web][html]") {
    const auto md = extract("<template x-for=\"a in b\"><template x-if=\"a\"></template>"
                            "<p>Draft</p></template><p>real</p>",
                            "https://a.example/",
                            false)
                        .markdown;
    CHECK(md == "real");
}

TEST_CASE("only real template tags nest", "[tools][web][html]") {
    const auto md = [](std::string_view inert) {
        return extract(std::format("<div><template>{}</template><p>real</p></div>", inert),
                       "https://a.example/",
                       false)
            .markdown;
    };
    CHECK(md("<!-- <template> -->") == "real");
    CHECK(md("<i title=\"<template>\">x</i>") == "real");
    CHECK(md("<script>var t = '<template>';</script>") == "real");
    CHECK(md("<script>var t = '</script-x><template>';</script>") == "real");
    CHECK(md("<iframe><template></iframe>") == "real"); // an iframe's fallback is raw text
    CHECK(md("<!-- </template> --><p>Draft</p>") == "real");
    CHECK(md("</div><p>Draft</p>") == "real");
}

TEST_CASE("links in dropped chrome do not count against the block around them",
          "[tools][web][html]") {
    std::string toc;
    for (int i = 0; i < 40; ++i) {
        toc += "<a href=\"/s\">A section of this long guide</a> ";
    }
    const auto page =
        extract("<body><div><div><nav>" + toc +
                    "</nav><p>The guide itself, which is long, detailed, and what the reader came "
                    "for, with several clauses, so it wins the vote.</p></div></div><section><div>"
                    "<p>A short teaser for something else entirely.</p></div></section></body>",
                "https://a.example/");
    CHECK(page.markdown.find("The guide itself") != std::string::npos);
}

TEST_CASE("hidden text casts no vote", "[tools][web][html]") {
    constexpr std::string_view kList = "a, b, c, d, e, f, g, h, i, j, k, l, m, n, o, p, q, r, s, t";
    for (const auto& hidden :
         {std::format("<p hidden>{}</p>", kList),
          std::format("<p>And a second one.<span hidden>{}</span></p>", kList)}) {
        CAPTURE(hidden);
        const auto page = extract(
            std::format("<body><section><div><p>A short visible teaser line here.</p>{}</div>"
                        "</section><article-body><div><p>The real text of the page, in one longer "
                        "visible paragraph.</p></div></article-body></body>",
                        hidden),
            "https://a.example/");
        CHECK(page.markdown.find("The real text of the page") != std::string::npos);
    }
}

TEST_CASE("hidden list items, rows, cells and code parts are dropped", "[tools][web][html]") {
    const auto md = [](std::string_view html) {
        return extract(html, "https://a.example/", false).markdown;
    };
    CHECK(md("<ul><li>a</li><li hidden>no</li><li>b</li></ul>") == "- a\n- b");
    CHECK(md("<table><tr><td>a</td><td style=\"display:none\">no</td><td>b</td></tr>"
             "<tr hidden><td>no</td><td>no</td></tr></table>") == "| a | b |\n| --- | --- |");
    CHECK(md("<table><tbody><tr><td>a</td></tr></tbody><tbody hidden><tr><td>no</td></tr></tbody>"
             "</table>") == "| a |\n| --- |");
    // aria-hidden hides a cell from readers, not from the layout: the next one keeps its column
    CHECK(md("<table><tr><th>a</th><th>b</th><th>c</th></tr><tr><td>1</td>"
             "<td aria-hidden=\"true\">no</td><td>3</td></tr></table>") ==
          "| a | b | c |\n| --- | --- | --- |\n| 1 |  | 3 |");
    CHECK(md("<pre><button>Copy</button>x = 1</pre>") == "```\nx = 1\n```");
    CHECK(md("<pre><span aria-hidden=\"true\">12</span>x = 1</pre>") == "```\nx = 1\n```");
    CHECK(md("<p><code>a<span hidden>no</span>b</code></p>") == "`ab`");
    // a highlighter's class names are not chrome
    CHECK(md("<pre><span class=\"related\">kept</span></pre>") == "```\nkept\n```");
}

TEST_CASE("a layout class that only contains a boilerplate word keeps the page",
          "[tools][web][html]") {
    // `has-sidebar` says the page has a sidebar; it is not one.
    const auto page = extract("<body class=\"has-sidebar\"><div class=\"no-ads wrap\"><p>the one "
                              "paragraph of this page, long enough to count</p></div>"
                              "<div class=\"sidebar\"><p>links to the rest of the site, also "
                              "long enough</p></div></body>",
                              "https://a.example/");
    CHECK(page.markdown == "the one paragraph of this page, long enough to count");
}

TEST_CASE("a page inside a form is still the page", "[tools][web][html]") {
    // ASP.NET wraps every page in one <form>.
    const auto page = extract("<body><form id=\"aspnetForm\" action=\"/\"><main><p>the main "
                              "text of a page in a form</p></main><input name=\"q\"></form></body>",
                              "https://a.example/");
    CHECK(page.markdown == "the main text of a page in a form");
}

TEST_CASE("rows of divs are not lost to a small paragraph elsewhere", "[tools][web][html]") {
    std::string html = "<body><div class=\"grid\">";
    for (int i = 0; i < 20; ++i) {
        html += std::format(
            "<div class=\"row\"><div>row {} holds a line of the page's real text</div></div>", i);
    }
    html +=
        "</div><div class=\"teaser\"><p>a short teaser paragraph somewhere else</p></div></body>";
    const auto page = extract(html, "https://a.example/");
    CHECK(page.markdown.find("row 0 holds") != std::string::npos);
    CHECK(page.markdown.find("row 19 holds") != std::string::npos);
}

TEST_CASE("a meta refresh is followed only when it is soon", "[tools][web][html]") {
    CHECK_FALSE(meta_refresh("<meta http-equiv=refresh content=\"1800;url=/later\">"));
    CHECK(meta_refresh("<meta http-equiv=refresh content=\"5; url=/soon\">") == "/soon");
}

namespace {

// Nested comment threads: each level a paragraph with links and a reply below it, `depth` deep,
// `threads` side by side. What a forum or an issue page with a long discussion looks like.
std::string threads_page(int threads, int depth) {
    std::string html = "<html><body><nav><a href=\"/\">home</a></nav>";
    for (int t = 0; t < threads; ++t) {
        for (int d = 0; d < depth; ++d) {
            html +=
                std::format("<div class=\"comment\"><p>reply {} of thread {}, with a comma, and "
                            "<a href=\"/u/{}\">a link</a> to someone</p>",
                            d,
                            t,
                            d);
        }
        for (int d = 0; d < depth; ++d) {
            html += "</div>";
        }
    }
    return html + "</body></html>";
}

// In CPU time: a busy machine counts for nothing.
std::clock_t time_extract(const std::string& html) {
    auto best = std::numeric_limits<std::clock_t>::max();
    for (int i = 0; i < 3; ++i) {
        const auto start = std::clock();
        const auto page = extract(html, "https://a.example/");
        best = std::min(best, std::clock() - start);
        REQUIRE_FALSE(page.markdown.empty());
    }
    return best;
}

} // namespace

TEST_CASE("extraction grows with the page, not with its square", "[tools][web][html]") {
    // Four times the depth is four times the page: a pass per node and per vote keeps it linear.
    const auto small = time_extract(threads_page(4, 50));
    const auto large = time_extract(threads_page(4, 200));
    INFO("small " << small << ", large " << large);
    CHECK(large < small * 8); // linear is 4 times, the square 16
}

TEST_CASE("a stopped extraction returns at once with nothing", "[tools][web][html]") {
    std::stop_source stop;
    stop.request_stop();
    const auto page = extract(threads_page(1, 10), "https://a.example/", true, stop.get_token());
    CHECK(page.markdown.empty());
}

namespace {

std::string times(std::string_view s, std::size_t n) {
    std::string out;
    out.reserve(s.size() * n);
    for (std::size_t i = 0; i < n; ++i) {
        out += s;
    }
    return out;
}

std::string md(std::string_view html) {
    return extract(html, "https://a.example/d/", false).markdown;
}

} // namespace

TEST_CASE("the named characters of HTML 4 decode, with or without their semicolon",
          "[tools][web][html]") {
    CHECK(decode_entities(
              "Caf&eacute; &Uuml;ber &szlig; &ntilde; &alpha;&le;&infin; &lbrace;x&rbrace;") ==
          "Café Über ß ñ α≤∞ {x}");
    CHECK(decode_entities("&copy 2020 &amp more &#8217s &#x2019t") == "© 2020 & more ’s ’t");
    // Not a character: a query's parameters, a name that needs its semicolon.
    CHECK(decode_entities("/x?a=1&copy=2&lang=en&alpha") == "/x?a=1&copy=2&lang=en&alpha");
    CHECK(decode_entities("AT&T &; &# &#; &#x;") == "AT&T &; &# &#; &#x;");
}

TEST_CASE("a numeric character past Unicode, a surrogate or a C1 control reads as browsers read it",
          "[tools][web][html]") {
    CHECK(decode_entities("&#x110000;&#xD800;&#99999999999999999999;") == "\uFFFD\uFFFD\uFFFD");
    CHECK(decode_entities("&#147;it&#146;s&#148; &#150; &#128;5") == "“it’s” – €5"); // Windows-1252
    CHECK(decode_entities("a&#160;b") == decode_entities("a&nbsp;b"));
}

TEST_CASE("a comment ends where a browser ends it", "[tools][web][html]") {
    CHECK(md("<!--><p>after an empty one</p><!-- x --><p>b</p>") == "after an empty one\n\nb");
    CHECK(md("<!---><p>c</p><!-- x --><p>d</p>") == "c\n\nd");
    CHECK(md("<!-- x --!><p>e</p><!-- y -->") == "e");
    CHECK(md("<p>a</p><!-- a > b -- c --><p>b</p>") == "a\n\nb");
    CHECK(md("<p>a</p><!-- never closed <p>b</p>") == "a");
}

TEST_CASE("text after </body> is still the page", "[tools][web][html]") {
    const auto page = extract("<html><body><p>the first half of the page</p></body></html>"
                              "<p>the second half, after an early end tag</p>",
                              "https://a.example/");
    CHECK(page.markdown == "the first half of the page\n\nthe second half, after an early end tag");
}

TEST_CASE("a stray end tag breaks the line it breaks in a browser", "[tools][web][html]") {
    CHECK(md("<p>a</br>b</p>") == "a\nb");
    CHECK(md("<div>a</p>b</div>") == "a\n\nb");
}

TEST_CASE("an end tag does not reach out of its table cell", "[tools][web][html]") {
    CHECK(md("<div><table><tr><th>K</th><th>V</th></tr><tr><td>a</div></span></td><td>b</td></tr>"
             "</table></div>") == "| K | V |\n| --- | --- |\n| a | b |");
}

TEST_CASE("an <a> that is never closed does not swallow the page", "[tools][web][html]") {
    // Old manuals: <a name=…> without an end tag before every heading.
    const auto page = md("<a name=one><h1>One</h1><p>first</p><pre>if x:\n    y</pre>"
                         "<a name=two><h1>Two</h1><p>second</p>");
    CHECK(page == "# One\n\nfirst\n\n```\nif x:\n    y\n```\n\n# Two\n\nsecond");
    CHECK(md("<p><a href=/1>one<a href=/2>two</a></p>") == "[one](/1)[two](/2)");
}

TEST_CASE("a space at the end of marked text is still a space", "[tools][web][html]") {
    CHECK(md("<p><b>Note: </b>read<a href=/x> this </a>now, <code>x </code>and<i> y</i></p>") ==
          "**Note:** read [this](/x) now, `x` and *y*");
}

TEST_CASE("a mark within the same mark is not marked again", "[tools][web][html]") {
    CHECK(md("<p><b>all <strong>bold</strong> <i>both <b>here</b></i></b></p>") ==
          "**all bold *both here***");
}

TEST_CASE("lists and quotes nested past any page's depth keep their text, without more indent",
          "[tools][web][html]") {
    const auto deepest = [](std::string_view open) {
        const auto page = md(times(open, 100) + "one<br>two");
        return page.substr(page.rfind('\n') + 1);
    };
    CHECK(deepest("<ul><li>x") == std::string(32, ' ') + "two");
    CHECK(deepest("<blockquote>") == times("> ", 16) + "two");
}

TEST_CASE("a power is not a digit more", "[tools][web][html]") {
    CHECK(md("<p>10<sup>6</sup> of 2<sup>-32</sup>, the 21<sup>st</sup> H<sub>2</sub>O</p>") ==
          "10^6 of 2^-32, the 21st H2O");
}

TEST_CASE("a heading in a link is the link's text", "[tools][web][html]") {
    CHECK(md("<h2><a href=/x>Post</a></h2>") == "## [Post](/x)");
    CHECK(md("<a href=/x><h3>Post</h3><p>what it says</p></a>") == "[Post what it says](/x)");
}

TEST_CASE("a page inside a form without <main> is still the page", "[tools][web][html]") {
    const auto page =
        extract("<body><form id=\"aspnetForm\"><div><p>The text of a page that a server framework "
                "wraps in one form, some of it here,</p><p>and the rest of it in a second "
                "paragraph.</p></div><select><option>en<option>fr</select></form></body>",
                "https://a.example/");
    CHECK(page.markdown.starts_with("The text of a page"));
    CHECK(page.markdown.ends_with("in a second paragraph."));
    // A search box on a page is not the page.
    const auto with_box = extract("<body><form><label>Search this site</label></form><div><p>A "
                                  "paragraph that is longer than the label of the search box above "
                                  "it, by far.</p></div></body>",
                                  "https://a.example/");
    CHECK_FALSE(with_box.markdown.contains("Search this site"));
}

TEST_CASE("a list keeps its numbers and what stands in it outside an item", "[tools][web][html]") {
    CHECK(md("<ol start=3><li>three<li>four<li value=9>nine<li>ten</ol>") ==
          "3. three\n4. four\n9. nine\n10. ten");
    CHECK(md("<ul><li>a</li><ul><li>under a</li></ul><li>b</li></ul>") == "- a\n  - under a\n- b");
    CHECK(md("<ul><div><li>a</li><li>b</li></div>tail</ul>") == "- a\n- b\n  tail");
}

TEST_CASE("rowspan keeps the cells of the rows below under their headers", "[tools][web][html]") {
    CHECK(md("<table><tr><th>K</th><th>V</th><th>N</th></tr>"
             "<tr><td rowspan=2>k</td><td>v1</td><td rowspan=0>n</td></tr>"
             "<tr><td>v2</td></tr><tr><td>k3</td><td>v3</td></tr></table>") ==
          "| K | V | N |\n| --- | --- | --- |\n| k | v1 | n |\n|  | v2 |  |\n| k3 | v3 |  |");
    CHECK(md("<table><tr><th rowspan=2>Name</th><th colspan=2>Size</th></tr>"
             "<tr><th>W</th><th>H</th></tr><tr><td>a</td><td>1</td><td>2</td></tr></table>") ==
          "| Name | Size |  |\n| --- | --- | --- |\n|  | W | H |\n| a | 1 | 2 |");
}

TEST_CASE("a table's caption is kept", "[tools][web][html]") {
    CHECK(md("<table><caption>Limits per <b>plan</b></caption><tr><th>K</th></tr><tr><td>v</td>"
             "</tr></table>") == "Limits per **plan**\n\n| K |\n| --- |\n| v |");
}

TEST_CASE("a code block has line feeds alone and a language of one word", "[tools][web][html]") {
    CHECK(md("<pre>\r\na\r\n  b\r\n</pre>") == "```\na\n  b\n```");
    CHECK(md("<pre class=\"language-js\nline-numbers\">x</pre>") == "```js\nx\n```");
    CHECK(md("<ul><li>x<pre>a\n\n\n\nb</pre></li></ul>").contains("a\n  \n  \n  \n  b"));
}

TEST_CASE("a NUL in a page is no text", "[tools][web][html]") {
    CHECK(md(std::string("<p>a\0b</p>", 10)) == "ab");
}

TEST_CASE("a URL as pages write it resolves as in a browser", "[tools][web][html]") {
    const auto at = [](std::string_view ref) {
        return resolve_url("https://a.example/d/page?q[]=1", ref).value_or("none");
    };
    CHECK(at("my file.pdf") == "https://a.example/d/my%20file.pdf");
    CHECK(at("/s?f[state]=open&n[]=2") == "https://a.example/s?f%5Bstate%5D=open&n%5B%5D=2");
    CHECK(at("/sale?off=100%&x=%20y") == "https://a.example/sale?off=100%25&x=%20y");
    CHECK(at("/x#a#b") == "https://a.example/x#a%23b");
    CHECK(at("\n  /a\n/b ") == "https://a.example/a/b");
    CHECK(at("https://[::1]:80/x[1]") == "https://[::1]:80/x%5B1%5D");
    CHECK(at("//b.example/y") == "https://b.example/y");
    CHECK(at("../../../up") == "https://a.example/up"); // nothing is above the root
    CHECK(md("<p><a href=\"my file.pdf\">f</a></p>") == "[f](/d/my%20file.pdf)");
    CHECK(md("<p><a href=\" javascript:void(0)\">open</a></p>") == "open");
    // A browser drops a tab and a line end anywhere in an address, and so does lol's own: neither
    // hides a script.
    for (const auto* script : {"java&#9;script:alert(1)",
                               "JAVA&#10;SCRIPT:alert(1)",
                               "&#13;j\ravascript\n:alert(1)",
                               "da&#9;ta:text/html,x",
                               "DATA:text/html,x"}) {
        CAPTURE(script);
        CHECK(md(std::format("<p><a href=\"{}\">open</a></p>", script)) == "open");
    }
}

TEST_CASE("a host outside ASCII is named as the DNS has it", "[tools][web][html]") {
    // `b%C3%BCcher.example` was asked for, a name no server has. The answers are Python's
    // encoder's.
    CHECK(ascii_host("bücher.example") == "xn--bcher-kva.example");
    CHECK(ascii_host("b%C3%BCcher.example") == "xn--bcher-kva.example");
    CHECK(ascii_host("BÜCHER.Example") == "xn--bcher-kva.example");
    CHECK(ascii_host("münchen-ost.example") == "xn--mnchen-ost-9db.example");
    CHECK(ascii_host("faß.example") == "xn--fa-hia.example");
    CHECK(ascii_host("ŻÓŁĆ.example") == "xn--kda4b0koi.example");
    CHECK(ascii_host("ПРИМЕР.РФ") == "xn--e1afmkfd.xn--p1ai");
    CHECK(ascii_host("例え。テスト") == "xn--r8jz45g.xn--zckzah");
    CHECK(ascii_host("他们为什么不说中文") == "xn--ihqwcrb4cv8a8dqg056pqjye");
    CHECK(ascii_host("3年b組金八先生") == "xn--3b-ww4c5e180e575a65lsy2b");
    for (const auto* same : {"", "a.example", "A.example", "a%20b", "[::1]"}) {
        CAPTURE(same);
        CHECK_FALSE(ascii_host(same));
    }
    std::string long_label;
    for (int i = 0; i < 64; ++i) {
        long_label += "ü";
    }
    for (const auto& no_name : {std::string("ü b"),
                                std::string("ü/b"),
                                std::string("\xFC.example"),
                                std::string("\xC3"),
                                long_label}) {
        CAPTURE(no_name);
        CHECK_FALSE(ascii_host(no_name));
    }
    CHECK(encode_url("https://ü:ö@bücher.example:8080/ü?q=ü#ü") ==
          "https://%C3%BC:%C3%B6@xn--bcher-kva.example:8080/%C3%BC?q=%C3%BC#%C3%BC");
    CHECK(encode_url("bücher.example/x") == "b%C3%BCcher.example/x"); // no host: a path
    CHECK(resolve_url("https://a.example/", "//bücher.example/x") ==
          "https://xn--bcher-kva.example/x");
    CHECK(md("<p><a href=\"https://bücher.example/\">b</a></p>") ==
          "[b](https://xn--bcher-kva.example/)");
}

TEST_CASE("only a page's head is searched for a refresh", "[tools][web][html]") {
    const std::string refresh = "<meta http-equiv=refresh content=\"0;url=/b\">";
    CHECK(meta_refresh("<html><head><title>t</title>" + refresh) == "/b");
    CHECK_FALSE(meta_refresh("<p>" + std::string(200'000, 'x') + "</p>" + refresh));
}

namespace {

// CPU time of `f`, the best of three.
template <typename F>
std::clock_t cpu(const F& f) {
    auto best = std::numeric_limits<std::clock_t>::max();
    for (int i = 0; i < 3; ++i) {
        const auto start = std::clock();
        f();
        best = std::min(best, std::clock() - start);
    }
    return std::max<std::clock_t>(best, 1);
}

struct Shape {
    std::string_view name;
    std::string before;
    std::string_view part; // repeated
    std::string after;
};

// Markup that costs a naive reader a pass over the rest of the page for every part of it.
std::vector<Shape> hostile_shapes() {
    return {
        {"line feeds before code", "<pre>", "\n", "x</pre>"},
        {"line feeds in a diff",
         "<table><tr><td class=\"blob-code\">",
         "\n+a",
         "</td></tr></table>"},
        {"spaces before a link", "<a href=\"", " ", "/x\">y</a>"},
        {"steps up in a link", "<a href=\"", "../", "x\">y</a>"},
        {"unclosed comments", "", "<!-- a --", ""},
        {"unclosed tags", "", "<a href=\"x", ""},
        {"unclosed scripts", "", "<script>a", ""},
        {"unclosed quotes", "", "<p a='", ""},
        {"bare ampersands", "", "&&#&a", ""},
        {"open tags", "", "<div>", "x"},
        {"open inline tags", "", "<b>x", ""},
        {"end tags", "<div>", "</p>x</b>", ""},
        {"attributes", "<p ", "a=1 ", ">x</p>"},
        {"class names", "<p class=\"", "ab ", "\">x</p>"},
        {"spanning cells", "<table>", "<tr><td rowspan=9 colspan=99>x", "</table>"},
        {"templates", "", "<template>x", ""},
        {"backticks", "<pre>", "```\n", "</pre>"},
        {"headers", "", "<header>x</header>", ""},
        {"links", "", "<a name=x>y", ""},
        {"list items", "<ol>", "<li>x<ul>", ""},
        {"nested code", times("<code>", 250), "x", ""},
        {"nested tables", times("<table><tr><td>", 80), "<pre>x</pre>", ""},
    };
}

} // namespace

TEST_CASE("no markup costs more than its length", "[tools][web][html]") {
    for (const auto& s : hostile_shapes()) {
        const auto page = [&s](std::size_t bytes) {
            return s.before + times(s.part, bytes / s.part.size()) + s.after;
        };
        const auto once = page(25'000);
        const auto four = page(100'000);
        const auto small = cpu([&] { (void)extract(once, "https://a.example/"); });
        const auto large = cpu([&] { (void)extract(four, "https://a.example/"); });
        INFO(s.name << ": " << small << " then " << large);
        CHECK(large < small * 9 + CLOCKS_PER_SEC / 50); // linear is 4 times, the square 16
    }
}

namespace {

// Pages of tags, entities, broken bytes' neighbours and text in no order at all.
std::string random_page(std::mt19937& rng, std::size_t parts) {
    static const std::vector<std::string> kParts{"<p>",
                                                 "</p>",
                                                 "<div>",
                                                 "</div>",
                                                 "<div class=\"sidebar\">",
                                                 "<a href=\"/x?a[]=1&copy=2#f\">",
                                                 "<a href='",
                                                 "</a>",
                                                 "<table>",
                                                 "</table>",
                                                 "<tr>",
                                                 "<td rowspan=3>",
                                                 "<td colspan=70>",
                                                 "</td>",
                                                 "<th>",
                                                 "<caption>",
                                                 "<ul>",
                                                 "<ol start=-5>",
                                                 "<li>",
                                                 "<li value=7>",
                                                 "</ul>",
                                                 "<pre>",
                                                 "</pre>",
                                                 "<pre class=\"language-\t`x\">",
                                                 "<code>",
                                                 "</code>",
                                                 "```",
                                                 "`",
                                                 "\n",
                                                 "\r\n",
                                                 "\n\n\n",
                                                 " ",
                                                 "<b>",
                                                 "</b>",
                                                 "<i>",
                                                 "<h2>",
                                                 "</h2>",
                                                 "<br>",
                                                 "</br>",
                                                 "<hr>",
                                                 "<img alt=\"é]\" src=x>",
                                                 "<blockquote>",
                                                 "</blockquote>",
                                                 "<!--",
                                                 "-->",
                                                 "<!-->",
                                                 "<!",
                                                 "<",
                                                 ">",
                                                 "</",
                                                 "<script>",
                                                 "</script>",
                                                 "\"</script",
                                                 "<style>",
                                                 "<template>",
                                                 "</template>",
                                                 "<title>",
                                                 "</title>",
                                                 "<form>",
                                                 "</form>",
                                                 "<article>",
                                                 "</article>",
                                                 "<main>",
                                                 "<body>",
                                                 "</body>",
                                                 "</html>",
                                                 "<header>",
                                                 "<svg>",
                                                 "<base href=\"//b.example\">",
                                                 "<meta http-equiv=refresh content=\"0;url='/é\">",
                                                 "&amp;",
                                                 "&eacute",
                                                 "&#xD800;",
                                                 "&#0;",
                                                 "&#128;",
                                                 "&#99999999999999;",
                                                 "&",
                                                 "&#",
                                                 "é",
                                                 "日本",
                                                 "🚀",
                                                 "\u00A0",
                                                 "\u200B",
                                                 "text",
                                                 "a, b, c",
                                                 "<td class=\"blob-code blob-code-addition\">",
                                                 "<dl>",
                                                 "<dt>",
                                                 "<dd>",
                                                 "=\"",
                                                 "'",
                                                 std::string(1, '\0'),
                                                 "|",
                                                 "](",
                                                 "<textarea>",
                                                 "<select>",
                                                 "<option>",
                                                 "<my-app>"};
    std::uniform_int_distribution<std::size_t> pick(0, kParts.size() - 1);
    std::string out;
    for (std::size_t i = 0; i < parts; ++i) {
        out += kParts[pick(rng)];
    }
    return out;
}

void check_random_pages(int pages, std::size_t parts) {
    const auto seed = std::random_device{}();
    for (int i = 0; i < pages; ++i) {
        const auto page_seed = seed + static_cast<unsigned>(i);
        std::mt19937 rng(page_seed);
        const auto html = random_page(rng, parts);
        INFO("seed " << page_seed << ", " << parts << " parts:\n" << html);
        for (const bool main_only : {true, false}) {
            const auto page = extract(html, "https://a.example/d/", main_only);
            REQUIRE(lol::simd::valid_utf8(page.markdown) == page.markdown);
            REQUIRE(lol::simd::valid_utf8(page.title) == page.title);
            REQUIRE(page.markdown.find('\0') == std::string::npos);
        }
        if (const auto target = meta_refresh(html)) {
            REQUIRE(lol::simd::valid_utf8(*target) == *target);
        }
    }
}

} // namespace

TEST_CASE("any page at all reads as UTF-8", "[tools][web][html]") {
    check_random_pages(300, 60);
}

TEST_CASE("any page at all reads as UTF-8, for longer", "[tools][web][html][slow]") {
    check_random_pages(6'000, 200);
    check_random_pages(20, 40'000);
}
