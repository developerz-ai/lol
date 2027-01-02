import { afterEach, describe, expect, test } from "bun:test";
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, extname, join } from "node:path";
import { build, changelog, changelogPages, type Doc, GUIDE, hooksOf, IDEA, inlineLogo, inReadmeOrder, landing, layout, loadDocs, loadVersions, pagesOf, readStatus, released, renderMd, rewriteHref, SITE, sections, tocOf, type Version, versionList, withAnchors } from "./build";
import { cuts, prepared, search } from "./docs.js";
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

test("a page is described by its row in the README's list, and one without a row is an error", () => {
  const readme = "[a](a.md) in the text.\n\n| Page | Read it to |\n|---|---|\n| [A](a.md) | set `--max-cost`, or [ask](x.md) |\n";
  const docs = [{ ...doc("README.md"), title: "Index", md: readme }, { ...doc("a.md"), title: "A", md: "" }];
  expect(hooksOf(docs).get("a.md")).toBe("set --max-cost, or ask");
  expect(() => hooksOf([...docs, { ...doc("b.md"), title: "B", md: "" }])).toThrow(/b.md: no row in the README's list/);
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
  // A blank line between two rows had shown the rest of an install table as plain text with pipes.
  test("no page has a table that a blank line cuts in two", () => {
    for (const section of [GUIDE, IDEA])
      for (const { file, md } of loadDocs(join(import.meta.dir, "..", section.dir))) {
        const rows = Bun.markdown.html(md).match(/<p>\|.*/g);
        expect({ file, rows }).toEqual({ file, rows: null });
      }
  });
  test("layout links relative to the page depth, the 404 from the root of the site, and no search engine keeps that one", () => {
    const page = (path: string) => layout({ path, title: "t", description: "d", body: "", nav: "docs" }, "");
    expect(page("docs/x.html")).toContain('href="../changelog.html"');
    expect(page("docs/x.html")).toContain(`rel="canonical" href="${SITE}docs/x.html"`);
    expect(page("index.html")).toContain(`rel="canonical" href="${SITE}"`);
    expect(page("404.html")).toContain('href="/lol/changelog.html"');
    expect(page("404.html")).toContain('<meta name="robots" content="noindex">');
    expect(page("404.html")).not.toContain("canonical");
    expect(page("docs/x.html")).not.toContain("noindex");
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
  expect(logo).not.toMatch(/<g fill="#|<title>/);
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
    const records = sections("guide/trouble.html", "Trouble", html).map(prepared);
    expect(search(records, "  ")).toEqual([]);
    expect(search(records, "log nosuch")).toEqual([]);
    expect(search(records, "UPDATE").map((r) => r.id)).toEqual(["update"]);
  });
  test("the heading that is the query comes first, then words in a heading, then a phrase, then words, then parts of words", () => {
    const record = (id: string, heading: string, text: string) => prepared({ page: "p", title: "T", heading, id, text });
    const index = [
      record("part", "A", "catalogs, updated"), record("words", "B", "an update; the log"), record("phrase", "C", "see: update log"),
      record("heading", "The log of an update", ""), record("exact", "Update log", ""),
    ];
    expect(search(index, "update log").map((r) => r.id)).toEqual(["exact", "heading", "phrase", "words", "part"]);
    expect(search(index, "log").map((r) => r.id)).toEqual(["heading", "exact", "words", "phrase", "part"]);
    // A section of the page on costs that says "max" answers "max cost" better than one that has both in passing.
    const passing = { page: "a", title: "Long runs", heading: "Waits", id: "a", text: "the cost, at most --max-cost" };
    const about = { page: "b", title: "Models and cost", heading: "Set a limit", id: "b", text: "with --max" };
    expect(search([passing, about].map(prepared), "max cost").map((r) => r.id)).toEqual(["b", "a"]);
  });
  test("a key pressed does not read the whole text again: it is made ready once", () => {
    let reads = 0;
    const text = "word ".repeat(1000);
    const index = Array.from({ length: 50 }, (_, i) => prepared({ page: "p", title: "T", heading: `H${i}`, id: `h${i}`, get text() { reads++; return text; } }));
    const loaded = reads;
    for (const query of ["w", "wo", "wor", "word"]) expect(search(index, query)).toHaveLength(50);
    expect(reads).toBe(loaded);
    expect(loaded).toBe(50);
  });
});

test("search marks the words it looked for, whatever they are", () => {
  expect(cuts("Update: lol update", "UPDATE")).toEqual(["", "Update", ": lol ", "update", ""]);
  expect(cuts("a (b) c", "(b c")).toEqual(["a ", "(b", ") ", "c", ""]);
  expect(cuts("--max-cost: 5$", "--max-cost: 5$")).toEqual(["", "--max-cost:", " ", "5$", ""]);
  expect(cuts("a", " ")).toEqual(["a"]);
});

describe("changelog", () => {
  const version = (v: string, md = "News.\n") => ({ version: v, date: "2027-01-02", md });
  const written = (files: Record<string, string>) => {
    const d = tempDir();
    for (const [file, text] of Object.entries(files)) writeFileSync(join(d, file), text);
    return d;
  };
  test("the versions come from their files, the newest first by number, without what is not released", () => {
    const text = (v: string) => `# ${v}\n\n2027-01-02\n\nNews of ${v}.\n`;
    const d = written({ "1.9.0.md": text("1.9.0"), "1.10.0.md": text("1.10.0"), "1.9.1.md": text("1.9.1"), "next.md": "# Unreleased\n\n- Soon.\n" });
    expect(loadVersions(d).map((v) => v.version)).toEqual(["1.10.0", "1.9.1", "1.9.0"]);
    expect(loadVersions(d)[0]).toEqual({ version: "1.10.0", date: "2027-01-02", md: "News of 1.10.0.\n" });
  });
  test.each([["another title", "# 1.0.1\n\n2027-01-02\n\nNews.\n"], ["no day", "# 1.0.0\n\nNews.\n"], ["no text", "# 1.0.0\n\n2027-01-02\n"]])("a file with %s is an error that names it", (_, text) => {
    expect(() => loadVersions(written({ "1.0.0.md": text }))).toThrow(/1\.0\.0\.md: not '# 1\.0\.0', its day and what changed/);
  });
  test("a version whose file is merged before its tag is not announced: its release is a 404 until then", () => {
    const [next, out, first] = ["1.14.0", "1.13.0", "1.0.0"].map((v) => version(v)) as [Version, Version, Version];
    const shown = (tags: string[]) => released([next, out, first], tags);
    expect(shown(["v1.0.0", "v1.13.0"])).toEqual([out, first]);
    expect(shown(["v1.0.0", "v1.13.0", "v1.14.0-rc.1"])).toEqual([out, first]);
    expect(shown(["v1.0.0", "v1.13.0", "v1.14.0"])).toEqual([next, out, first]);
    // The tag of a run that failed stays (nobody can delete one), and its file becomes the next version's.
    expect(released([version("1.14.1"), out, first], ["v1.0.0", "v1.13.0", "v1.14.0"])).toEqual([out, first]);
  });
  test("a checkout without the tags, or with a part of them, says so and shows every version", () => {
    const all = [version("1.14.0"), version("1.0.0")];
    for (const tags of [[], ["v1.14.0"]]) {
      const said: string[] = [];
      expect(released(all, tags, (line) => said.push(line))).toEqual(all);
      expect(said).toEqual(["site: this checkout does not have all tags: the changelog shows every version, released or not"]);
    }
    const said: string[] = [];
    released(all, ["v1.0.0"], (line) => said.push(line));
    expect(said).toEqual([]);
  });
  test("a version keeps its address and its release, and the versions are listed", () => {
    const html = changelog([version("1.4.0"), version("1.3.0")]);
    expect([...html.matchAll(/<h2 id="([^"]*)"><a href="([^"]*)">([^<]*)</g)].map((m) => m.slice(1))).toEqual(["1.4.0", "1.3.0"].map((v) => [`v${v}`, `https://github.com/developerz-ai/lol/releases/tag/v${v}`, `lol ${v}`]));
    expect(html).toContain('<time datetime="2027-01-02">2027-01-02</time>');
    expect(versionList([version("1.4.0")])).toBe('<li><a href="#v1.4.0">lol 1.4.0</a></li>');
  });
  test("the headings of a version's text sit under its own, and two versions may have the same", () => {
    const html = changelog([version("1.4.0", "## Fixes\n\n### Small ones\n"), version("1.3.0", "## Fixes\n")]);
    expect(html.match(/<h3>Fixes<\/h3>/g)).toHaveLength(2);
    expect(html).toContain("<h4>Small ones</h4>");
    expect(html.match(/ id="/g)).toHaveLength(2);
  });
  test("its links lead to pages of the site, and the guide's to a version", () => {
    const all = new Map([...pages, ...changelogPages([version("1.3.0")])]);
    const html = changelog([version("1.4.0", "[a](../guide/start.md#key) [b](1.3.0.md) [c](../decisions/001-x.md)\n")], all);
    for (const to of ["guide/start.html#key", "changelog.html#v1.3.0", "https://github.com/developerz-ai/lol/blob/main/docs/decisions/001-x.md"]) expect(html).toContain(`href="${to}"`);
    expect(rewriteHref("../../CHANGELOG.md", "docs/guide", "guide", all)).toBe("../changelog.html");
    expect(rewriteHref("../changelog/1.3.0.md", "docs/guide", "guide", all)).toBe("../changelog.html#v1.3.0");
  });
});

describe("build", () => {
  test("writes every page, the docs index, sitemap, install.sh and a search index of real headings", () => {
    const out = join(tempDir(), "dist");
    mkdirSync(out);
    writeFileSync(join(out, "stale.html"), "old");
    const versions = loadVersions();
    const [unreleased, ...others] = versions.map(({ version }) => `v${version}`);
    const written = build(out, released(versions, others));
    const changes = readFileSync(join(out, "changelog.html"), "utf8");
    expect(changes).toContain(`id="${others[0]}"`);
    expect(changes).not.toContain(`${unreleased}"`);
    expect(existsSync(join(out, "stale.html"))).toBe(false);
    for (const p of [...written, "guide/index.html", "docs/index.html", "favicon.svg", "install.sh", "docs.js", "og.png", "apple-touch-icon.png", "guide/search.json", "docs/search.json", ".nojekyll", "robots.txt", "sitemap.xml"]) expect(existsSync(join(out, p))).toBe(true);
    const indexOf = (part: string) => JSON.parse(readFileSync(join(out, part, "search.json"), "utf8")) as ReturnType<typeof sections>;
    const records = ["guide", "docs"].flatMap((part) => {
      for (const { page } of indexOf(part)) expect(dirname(page)).toBe(part);
      return indexOf(part);
    });
    const ready = records.map(prepared);
    expect(search(ready, "max cost")[0]?.page).toBe("guide/models-and-cost.html");
    // The page that lists the others comes after what it lists.
    expect(indexOf("guide").at(0)?.page).toBe("guide/start.html");
    expect(indexOf("guide").at(-1)?.page).toBe("guide/index.html");
    expect(search(ready, "another user can replace files")[0]?.page).toBe("guide/trouble.html");
    expect(search(ready, "update")[0]?.id).toBe("update");
    for (const { page, id } of records) expect(readFileSync(join(out, page), "utf8").includes(`id="${id}"`), `${page}#${id}`).toBe(true);
    // The README's status links, as the site build renders them: docs pages that exist.
    const status = readFileSync(join(out, "index.html"), "utf8").match(/<p class="status">.*/)?.[0] ?? "";
    const links = [...status.matchAll(/href="([^"#]*)/g)].map((m) => m[1] as string);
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
    // What a search engine shows of a page is about that page.
    expect(readFileSync(join(out, "guide/start.html"), "utf8")).toMatch(/<meta name="description" content="Start, from the lol guide: [^"]{20,}\.">/);
    const about = written.filter((p) => p !== "404.html").map((p) => readFileSync(join(out, p), "utf8").match(/<meta name="description" content="([^"]*)">/)?.[1] ?? "");
    for (const [i, text] of about.entries()) {
      expect(text.length, `${written[i]}: ${text}`).toBeGreaterThan(40);
      expect(text.length, `${written[i]}: ${text}`).toBeLessThan(260);
    }
    expect(new Set(about).size).toBe(about.length);
    const data = (p: string) => JSON.parse(readFileSync(join(out, p), "utf8").match(/<script type="application\/ld\+json">(.*?)<\/script>/)?.[1] ?? "null");
    expect(data("index.html")).toMatchObject({ "@type": "SoftwareApplication", name: "lol", url: SITE, softwareVersion: JSON.parse(repoFile("bench/history.json")).at(-1).release.slice(1) });
    expect(data("guide/start.html").itemListElement.map((i: { name: string; item: string }) => [i.name, i.item])).toEqual([["lol", SITE], ["Guide", `${SITE}guide/`], ["Start", `${SITE}guide/start.html`]]);
    // The steps told beside the run are lines of the run, in their order, on both screens.
    const home = readFileSync(join(out, "index.html"), "utf8");
    const steps = [...home.matchAll(/<li data-at="([^"]*)">/g)].map((m) => m[1] as string);
    expect(steps.length).toBeGreaterThan(3);
    for (const name of ["wide", "narrow"]) {
      const rows = [...(home.match(new RegExp(`<pre class="term ${name}"[\\s\\S]*?</pre>`))?.[0] ?? "").matchAll(/<span class="row">([\s\S]*?)\n<\/span>/g)].map((m) => (m[1] as string).replace(/<[^>]*>/g, ""));
      const from = steps.map((at) => rows.findIndex((row) => row.includes(at)));
      expect(from[0], `${name}: ${steps[0]}`).toBe(0);
      expect(from, `${name}: ${steps.join(" | ")}`).toEqual([...new Set(from)].sort((a, b) => a - b));
    }
    // A page carries the rules it needs, not those of the others.
    expect(home).not.toMatch(/\.toc|figcaption/);
    expect(readFileSync(join(out, "guide/start.html"), "utf8")).not.toMatch(/\.term|figcaption/);
    // Each page names the picture a chat shows, by its whole address.
    expect(readFileSync(join(out, "guide/start.html"), "utf8")).toContain(`<meta property="og:image" content="${SITE}og.png">`);
    // The landing page is one small file, as Pages sends it: the first ten packets hold all of it.
    expect(Bun.gzipSync(readFileSync(join(out, "index.html"))).length).toBeLessThan(13 * 1024);
  });
});
