#include "lol/tools/web/html.hpp"

#include "support/tools_web_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <ctime>
#include <format>
#include <limits>
#include <stop_token>
#include <string>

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
