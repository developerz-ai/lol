import { afterEach, describe, expect, test } from "bun:test";
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, extname, join } from "node:path";
import { build, changelog, type Doc, GUIDE, IDEA, inlineLogo, inReadmeOrder, landing, layout, loadDocs, pagesOf, type Release, readStatus, renderMd, rewriteHref, SITE, sections, tocOf, withAnchors } from "./build";
import { cuts, search } from "./docs.js";
import { esc } from "./html";
import { METRICS } from "./measured";

const repoFile = (path: string) => readFileSync(join(import.meta.dir, "..", path), "utf8");

const temps: string[] = [];
const tempDir = () => {
  const d = mkdtempSync(join(tmpdir(), "lol-site-"));
  temps.push(d);
  return d;
};
afterEach(() => {
  for (const d of temps.splice(0)) rmSync(d, { recursive: true, force: true });
});

const doc = (file: string) => ({ file, slug: file === "README.md" ? "index" : file.slice(0, -3) });
const pages = new Map([
  ...pagesOf(IDEA, ["README.md", "00-thesis.md", "03-agent-loop.md", "15-contracts.md"].map(doc)),
  ...pagesOf(GUIDE, ["README.md", "start.md"].map(doc)),
]);
const fromIdea = (href: string) => rewriteHref(href, "docs/idea", "docs", pages);

describe("rewriteHref", () => {
  test("refuses a link that escapes the repo", () => {
    expect(() => fromIdea("../../../etc/passwd")).toThrow(/escapes the repo/);
  });
  test("a sibling doc becomes its page, keeping the anchor", () => {
    expect(fromIdea("15-contracts.md")).toBe("15-contracts.html");
    expect(fromIdea("03-agent-loop.md#judge")).toBe("03-agent-loop.html#judge");
    expect(fromIdea("README.md")).toBe("index.html");
  });
  test("the guide and the design docs link each other's pages", () => {
    expect(rewriteHref("../idea/00-thesis.md#limits", "docs/guide", "guide", pages)).toBe("../docs/00-thesis.html#limits");
    expect(fromIdea("../guide/README.md")).toBe("../guide/index.html");
  });
  test("anything else in the repo goes to GitHub", () => {
    expect(fromIdea("../decisions/005-linux-first.md")).toBe("https://github.com/developerz-ai/lol/blob/main/docs/decisions/005-linux-first.md");
    expect(fromIdea("../../prompts/")).toBe("https://github.com/developerz-ai/lol/blob/main/prompts/");
  });
  test("absolute URLs and fragments pass through", () => {
    expect(fromIdea("https://example.com/a.md")).toBe("https://example.com/a.md");
    expect(fromIdea("#top")).toBe("#top");
    expect(fromIdea("mailto:a@b.c")).toBe("mailto:a@b.c");
  });
});

describe("loadDocs", () => {
  test("fails on a doc without a title", () => {
    const d = tempDir();
    writeFileSync(join(d, "README.md"), "# Index\n");
    writeFileSync(join(d, "01-x.md"), "no title\n");
    expect(() => loadDocs(d)).toThrow(/01-x.md: no '# title'/);
  });
  test("fails without a README index", () => {
    const d = tempDir();
    writeFileSync(join(d, "01-x.md"), "# X\n");
    expect(() => loadDocs(d)).toThrow(/no README.md/);
  });
  test("reads titles and slugs, README becomes index and comes first", () => {
    const d = tempDir();
    writeFileSync(join(d, "README.md"), "# Index\n");
    writeFileSync(join(d, "01-x.md"), "intro\n\n# 01 — X\n");
    expect(loadDocs(d).map((x) => [x.slug, x.title])).toEqual([["index", "Index"], ["01-x", "01 — X"]]);
  });
});

describe("inReadmeOrder", () => {
  const page = (file: string, md = ""): Doc => ({ ...doc(file), title: file, md });
  test("a page the README does not link is an error", () => {
    expect(() => inReadmeOrder([page("README.md", "[A](a.md)"), page("a.md"), page("b.md")])).toThrow(/b.md: the README does not link it/);
  });
  test("pages come in the README's order, the README first", () => {
    const docs = [page("README.md", "[B](b.md) [A](a.md)"), page("a.md"), page("b.md")];
    expect(inReadmeOrder(docs).map((d) => d.file)).toEqual(["README.md", "b.md", "a.md"]);
    // A page also linked in the text before the list keeps its place in the list.
    const early = [page("README.md", "See [A](a.md).\n\n[B](b.md) [A](a.md)"), page("a.md"), page("b.md")];
    expect(inReadmeOrder(early).map((d) => d.file)).toEqual(["README.md", "b.md", "a.md"]);
  });
});

describe("readStatus", () => {
  test("fails when the README has no status line", () => {
    expect(() => readStatus("# lol\n")).toThrow(/no '> \*\*Status' line/);
  });
  test("returns the status line without the quote marker", () => {
    expect(readStatus("# lol\n\n> **Status:** skeleton.\n")).toBe("**Status:** skeleton.");
  });
});

describe("rendering", () => {
  test("markdown links are rewritten and headings get ids", () => {
    const html = renderMd("## The judge\n\nSee [contracts](15-contracts.md#judge).", IDEA, pages);
    expect(html).toContain('id="the-judge"');
    expect(html).toContain('href="15-contracts.html#judge"');
  });
  test("heading ids are GitHub's", () => {
    const html = renderMd("## 6. `--json` events (one per line)\n\n## `pr` & `pr_write`\n\n## Limits\n\n## Limits");
    expect([...html.matchAll(/id="([^"]*)"/g)].map((m) => m[1])).toEqual(["6---json-events-one-per-line", "pr--pr_write", "limits", "limits-1"]);
  });
  test("what looks like a tag in a doc's text is text: the reader sees it", () => {
    expect(renderMd("update it with <manager>, see <path>\n\n<vendor>\n")).toBe("<p>update it with &lt;manager&gt;, see &lt;path&gt;</p>\n<p>&lt;vendor&gt;</p>\n");
  });
  test("a heading links to itself, and its text stays its own", () => {
    const html = withAnchors(renderMd("# Page\n\n## The `log`"));
    expect(html).toContain('<h2 id="the-log">The <code>log</code><a class="anchor" href="#the-log" aria-label="Link to this section">#</a></h2>');
    expect(html).toContain('<h1 id="page">Page</h1>');
  });
  test("a block to use can be copied, one that shows a terminal cannot", () => {
    const html = renderMd("```bash\nlol -v\n```\n\n```\n$ lol -v\n1.0\n```");
    expect(html).toMatch(/<div class="code"><pre tabindex="0"><code class="language-bash">lol -v\n<\/code><\/pre><\/div>/);
    expect(html.match(/class="code"/g)).toHaveLength(1);
  });
  test("esc escapes HTML", () => {
    expect(esc(`<a href="x">'&'</a>`)).toBe("&lt;a href=&quot;x&quot;&gt;&#39;&amp;&#39;&lt;/a&gt;");
  });
  test("landing fills every place in the template, and an unknown one is an error", () => {
    const t = "{{status}}|{{site}}install.sh|{{run}}";
    expect(landing(t, "**Status:** M0.", { run: "R" })).toBe("<strong>Status:</strong> M0.|https://developerz-ai.github.io/lol/install.sh|R");
    expect(() => landing("{{nope}}", "x", {})).toThrow(/\{\{nope\}\}/);
    // The README's links are written for the repo root; as they are, they 404 on the site.
    const linked = landing("{{status}}", "[a](docs/idea/00-thesis.md#limits) [b](docs/idea/README.md) [c](LICENSE) [d](https://example.com/x.md)", {}, pages);
    expect(linked).toContain('href="docs/00-thesis.html#limits"');
    expect(linked).toContain('href="docs/index.html"');
    expect(linked).toContain('href="https://github.com/developerz-ai/lol/blob/main/LICENSE"');
    expect(linked).toContain('href="https://example.com/x.md"');
  });
  test("a short piece of code stays on one line, a long one and a block may break", () => {
    const html = layout({ path: "x.html", title: "t", description: "d", body: `<code>lol --max-cost 5</code><code>${"x".repeat(60)}</code><pre tabindex="0"><code>a\nb</code></pre>`, nav: "" }, "");
    expect(html).toContain('<code class="whole">lol --max-cost 5</code>');
    expect(html).toContain("<code>xxx");
    expect(html).toContain("<code>a\nb</code>");
  });
  test("layout links relative to the page depth and the 404 absolutely", () => {
    const page = (path: string) => layout({ path, title: "t", description: "d", body: "", nav: "docs" }, "");
    expect(page("docs/x.html")).toContain('href="../changelog.html"');
    expect(page("docs/x.html")).toContain(`rel="canonical" href="${SITE}docs/x.html"`);
    expect(page("index.html")).toContain(`rel="canonical" href="${SITE}"`);
    expect(page("404.html")).toContain(`href="${SITE}changelog.html"`);
  });
});

test("the README's numbers, version, date and run are the newest in bench/history.json", () => {
  const readme = repoFile("README.md");
  const { release, date, source, metrics } = JSON.parse(repoFile("bench/history.json")).at(-1);
  const budgets = JSON.parse(repoFile("bench/budgets.json"));
  const measured = readme.match(/^By `bench\/run\.sh`.*$/m)?.[0] ?? "";
  for (const part of [`the ${release} release`, date, source]) expect(measured).toContain(part);
  for (const { key, unit } of METRICS) {
    const [value, limit] = [metrics[key], budgets[key].budget];
    const row = `| ${value.toFixed(1)} ${unit} | ${limit} ${unit}${value > limit ? ", missed" : ""} |`;
    expect(readme.includes(row), `README.md has "${row}" (${key})`).toBe(true);
  }
});

test("the logo takes the colours of the page, and one drawn otherwise is an error", () => {
  const logo = inlineLogo(repoFile("docs/assets/logo-dark.svg"));
  expect(logo).toMatch(/^<svg [^>]*class="logo" aria-hidden="true">/);
  expect(logo).not.toMatch(/#[0-9a-f]{6}|<title>/);
  expect(() => inlineLogo('<svg><path fill="red"/></svg>')).toThrow(/logo-dark.svg/);
});

describe("finding a page", () => {
  const html = renderMd("# Trouble\n\nFirst.\n\n## The `log`\n\nRead &amp; run.\n\n### Old\n\nGone.\n\n## Update\n\nlol update");
  test("the page list marks the page and opens its headings", () => {
    const docs = [{ ...doc("README.md"), title: "Using lol", md: "" }, { ...doc("trouble.md"), title: "Trouble", md: "" }];
    const toc = tocOf(docs, docs[1] as Doc, html);
    expect(toc).toContain('<a href="trouble.html" aria-current="page">Trouble</a><ol><li><a href="#the-log">The log</a></li><li><a href="#update">Update</a></li></ol>');
    expect(toc).toContain('<li><a href="index.html">Using lol</a></li>');
    expect(toc).not.toContain("Old");
  });
  test("each heading is a record with its text, as plain text", () => {
    expect(sections("guide/trouble.html", "Trouble", html)).toEqual([
      { page: "guide/trouble.html", title: "Trouble", heading: "Trouble", id: "trouble", text: "First." },
      { page: "guide/trouble.html", title: "Trouble", heading: "The log", id: "the-log", text: "Read & run." },
      { page: "guide/trouble.html", title: "Trouble", heading: "Old", id: "old", text: "Gone." },
      { page: "guide/trouble.html", title: "Trouble", heading: "Update", id: "update", text: "lol update" },
    ]);
  });
  test("search needs every word, puts headings first, and finds nothing for nothing", () => {
    const records = sections("guide/trouble.html", "Trouble", html);
    expect(search(records, "  ")).toEqual([]);
    expect(search(records, "log nosuch")).toEqual([]);
    expect(search(records, "UPDATE").map((r) => r.id)).toEqual(["update"]);
    const both = [{ page: "a", title: "A", heading: "A", id: "a", text: "about update" }, ...records];
    expect(search(both, "update").map((r) => r.id)).toEqual(["update", "a"]);
  });
});

test("search marks the words it looked for, whatever they are", () => {
  expect(cuts("Update: lol update", "UPDATE")).toEqual(["", "Update", ": lol ", "update", ""]);
  expect(cuts("a (b) c", "(b c")).toEqual(["a ", "(b", ") ", "c", ""]);
  expect(cuts("--max-cost: 5$", "--max-cost: 5$")).toEqual(["", "--max-cost:", " ", "5$", ""]);
  expect(cuts("a", " ")).toEqual(["a"]);
});

describe("changelog", () => {
  const rel = (over: Partial<Release>): Release => ({
    tag_name: "v0.1.0", name: "v0.1.0", published_at: "2027-01-02T00:00:00Z", html_url: "https://github.com/developerz-ai/lol/releases/tag/v0.1.0", body: "- first", draft: false, ...over,
  });
  test("an offline build says so instead of claiming no releases", () => {
    expect(changelog(null)).toContain("Offline build");
  });
  test("no releases and drafts only say none yet", () => {
    expect(changelog([])).toContain("No releases yet");
    expect(changelog([rel({ draft: true })])).toContain("No releases yet");
  });
  test("the headings of a release's notes sit under its own", () => {
    const html = changelog([rel({ body: "## Fixes\n\n### Small ones" })]);
    expect(html).toContain('<h2 id="v0.1.0">');
    expect(html).toContain("<h3>Fixes</h3>");
    expect(html).toContain("<h4>Small ones</h4>");
  });
  test("release notes keep their text, lists, code and links", () => {
    const html = changelog([rel({ body: "- first `a<b>`\n- [web](https://a.example/?b=1&c=2), [http](http://a.example), [mail](mailto:me@a.example), [page](guide/start.html#x)" })]);
    expect(html).toContain("<li>first <code>a&lt;b&gt;</code></li>");
    expect(html).toContain("2027-01-02");
    for (const to of ["https://a.example/?b=1&amp;c=2", "http://a.example", "mailto:me@a.example", "guide/start.html#x"]) expect(html).toContain(`<a href="${to}">`);
  });
  // A release's notes repeat the bodies of PRs, and this site hands out the install command.
  const hostile = [
    "<script>alert(1)</script>",
    "<img src=x onerror=alert(1)>",
    "text <ImG/sRc=x oNeRrOr=alert(1)> text",
    "<svg onload=alert(1)>",
    "<details open ontoggle=alert(1)>\n\n**x**\n\n</details>",
    "- [ ] <iframe srcdoc='<script>alert(1)</script>'>",
    "| a |\n|---|\n| <b onmouseover=alert(1)>x</b> |",
    "<!-- --><style>*{display:none}</style>",
    '<a href="javascript:alert(1)">x</a>',
    "[x](javascript:alert(1))",
    "[x](JaVaScRiPt:alert(1))",
    "[x](java&#115;cript:alert(1))",
    "[x](javascript&colon;alert(1))",
    "[x](&#x6A;avascript:alert(1))",
    "[x][r]\n\n[r]: javascript:alert(1)",
    "[r]\n\n[r]: <javascript:alert(1)> 'title'",
    "<javascript:alert(1)>",
    "[x](data:text/html;base64,PHNjcmlwdD4=)",
    "[x](vbscript:alert(1))",
    "![x](javascript:alert(1))",
    "![x](https://a.example/pixel.png)",
    '[x](https://a.example "t\\" onmouseover=alert(1) y=")',
    '[x](https://a.example/"onmouseover="alert(1))',
    '```"><img/src=x/onerror=alert(1)>\nx\n```',
  ];
  test.each(hostile)("release notes can only be text: %j", (body) => {
    const page = changelog([rel({ name: body, tag_name: body, body })]);
    let seen = 0;
    new HTMLRewriter()
      .on("*", {
        element(el) {
          seen++;
          expect(el.tagName).toMatch(/^(h[1-6]|a|p|article|time|ul|ol|li|pre|code|em|strong|input|table|thead|tbody|tr|th|td|br)$/);
          for (const [name, value] of el.attributes) {
            expect(name).toMatch(/^(href|title|class|id|datetime|type|checked|disabled)$/);
            if (name === "href") expect(["https:", "http:", "mailto:"]).toContain(new URL(value.replace(/&#?\w+;/g, ""), SITE).protocol);
          }
        },
      })
      .transform(page);
    expect(seen).toBeGreaterThan(4);
  });
  test("a release whose own link is no web address is an error", () => {
    expect(() => changelog([rel({ html_url: "javascript:alert(1)" })])).toThrow("javascript:");
  });
});

describe("build", () => {
  test("writes every page, the docs index, sitemap, install.sh and a search index of real headings", () => {
    const out = join(tempDir(), "dist");
    mkdirSync(out);
    writeFileSync(join(out, "stale.html"), "old");
    const written = build(out, []);
    expect(existsSync(join(out, "stale.html"))).toBe(false);
    for (const p of [...written, "guide/index.html", "docs/index.html", "favicon.svg", "install.sh", "docs.js", "og.png", "apple-touch-icon.png", "search.json", ".nojekyll", "robots.txt", "sitemap.xml"]) expect(existsSync(join(out, p))).toBe(true);
    const records = JSON.parse(readFileSync(join(out, "search.json"), "utf8")) as ReturnType<typeof sections>;
    expect(search(records, "another user can replace files")[0]?.page).toBe("guide/trouble.html");
    for (const { page, id } of records) expect(readFileSync(join(out, page), "utf8").includes(`id="${id}"`), `${page}#${id}`).toBe(true);
    // The README's status links, as the site build renders them: docs pages that exist.
    const status = readFileSync(join(out, "index.html"), "utf8").match(/<p class="status">.*/)?.[0] ?? "";
    const links = [...status.matchAll(/href="([^"#]*)/g)].map((m) => m[1]);
    expect(links).toEqual(["docs/00-thesis.html", "docs/13-roadmap.html"]);
    for (const l of links) expect(existsSync(join(out, l))).toBe(true);
    const sitemap = readFileSync(join(out, "sitemap.xml"), "utf8");
    expect(sitemap).toContain(`<loc>${SITE}</loc>`);
    expect(sitemap).not.toContain("404");
    // Every link between the site's own pages lands on a page, and on a heading that is there.
    for (const p of written.filter((w) => w !== "404.html")) {
      for (const [, href, hash] of readFileSync(join(out, p), "utf8").matchAll(/href="(?![a-z]+:)([^"#]*)(?:#([^"]*))?"/g)) {
        const file = join(out, href ? join(dirname(p), href) : p);
        const target = file.endsWith("/") || !extname(file) ? join(file, "index.html") : file;
        expect(existsSync(target), `${p}: ${href}`).toBe(true);
        if (hash) expect(readFileSync(target, "utf8").includes(`id="${hash}"`), `${p}: ${href}#${hash}`).toBe(true);
      }
    }
    for (const p of written) {
      const html = readFileSync(join(out, p), "utf8");
      expect(html).toMatch(/^<!doctype html>[\s\S]*<main id="main">[\s\S]*<h1/);
      expect(html.match(/<h1[ >]/g)?.length, `${p}: one h1`).toBe(1);
      // Nothing loads from another host: a script, a style, a font or a picture.
      expect(html.match(/<(?:script|img|iframe|source|link rel="(?:stylesheet|preload|icon)")[^>]*(?:src|href)="(?:https?:)?\/\/(?!developerz-ai\.github\.io\/lol\/)/g), p).toBeNull();
    }
    // Each page names the picture a chat shows, by its whole address.
    expect(readFileSync(join(out, "guide/start.html"), "utf8")).toContain(`<meta property="og:image" content="${SITE}og.png">`);
    // The landing page is one small file, as Pages sends it: the first ten packets hold all of it.
    expect(Bun.gzipSync(readFileSync(join(out, "index.html"))).length).toBeLessThan(13 * 1024);
  });
});
