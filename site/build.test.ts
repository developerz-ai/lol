import { afterEach, describe, expect, test } from "bun:test";
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { build, changelog, esc, landing, layout, loadDocs, type Release, readStatus, renderMd, rewriteHref, SITE } from "./build";

const temps: string[] = [];
const tempDir = () => {
  const d = mkdtempSync(join(tmpdir(), "lol-site-"));
  temps.push(d);
  return d;
};
afterEach(() => {
  for (const d of temps.splice(0)) rmSync(d, { recursive: true, force: true });
});

const docs = new Set(["README.md", "03-agent-loop.md", "15-contracts.md"]);

describe("rewriteHref", () => {
  test("refuses a link that escapes the repo", () => {
    expect(() => rewriteHref("../../../etc/passwd", docs)).toThrow(/escapes the repo/);
  });
  test("a sibling doc becomes its page, keeping the anchor", () => {
    expect(rewriteHref("15-contracts.md", docs)).toBe("15-contracts.html");
    expect(rewriteHref("03-agent-loop.md#judge", docs)).toBe("03-agent-loop.html#judge");
    expect(rewriteHref("README.md", docs)).toBe("index.html");
  });
  test("anything else in the repo goes to GitHub", () => {
    expect(rewriteHref("../decisions/005-linux-first.md", docs)).toBe("https://github.com/developerz-ai/lol/blob/main/docs/decisions/005-linux-first.md");
    expect(rewriteHref("../../prompts/", docs)).toBe("https://github.com/developerz-ai/lol/blob/main/prompts/");
  });
  test("absolute URLs and fragments pass through", () => {
    expect(rewriteHref("https://example.com/a.md", docs)).toBe("https://example.com/a.md");
    expect(rewriteHref("#top", docs)).toBe("#top");
    expect(rewriteHref("mailto:a@b.c", docs)).toBe("mailto:a@b.c");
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
  test("reads titles and slugs, README becomes index", () => {
    const d = tempDir();
    writeFileSync(join(d, "README.md"), "# Index\n");
    writeFileSync(join(d, "01-x.md"), "intro\n\n# 01 — X\n");
    expect(loadDocs(d).map((x) => [x.slug, x.title])).toEqual([["01-x", "01 — X"], ["index", "Index"]]);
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
    const html = renderMd("## The judge\n\nSee [contracts](15-contracts.md#judge).", docs);
    expect(html).toContain('id="the-judge"');
    expect(html).toContain('href="15-contracts.html#judge"');
  });
  test("esc escapes HTML", () => {
    expect(esc(`<a href="x">'&'</a>`)).toBe("&lt;a href=&quot;x&quot;&gt;&#39;&amp;&#39;&lt;/a&gt;");
  });
  test("landing never claims the installer before install.sh exists", () => {
    const t = "{{status}}|{{site}}install.sh|{{install_note}}";
    expect(landing(t, "**Status:** M0.", false)).toContain("Not live yet");
    // The README's links are written for the repo root; as they are, they 404 on the site.
    const linked = landing(t, "[a](docs/idea/00-thesis.md#limits) [b](docs/idea/README.md) [c](LICENSE) [d](https://example.com/x.md)", true, new Set(["00-thesis.md", "README.md"]));
    expect(linked).toContain('href="docs/00-thesis.html#limits"');
    expect(linked).toContain('href="docs/index.html"');
    expect(linked).toContain('href="https://github.com/developerz-ai/lol/blob/main/LICENSE"');
    expect(linked).toContain('href="https://example.com/x.md"');
    expect(landing(t, "**Status:** M0.", true)).not.toContain("Not live yet");
    expect(landing(t, "**Status:** M0.", true)).toStartWith("<strong>Status:</strong> M0.|https://developerz-ai.github.io/lol/install.sh");
  });
  test("layout links relative to the page depth and the 404 absolutely", () => {
    const page = (path: string) => layout({ path, title: "t", description: "d", body: "", nav: "docs" }, "");
    expect(page("docs/x.html")).toContain('href="../changelog.html"');
    expect(page("docs/x.html")).toContain(`rel="canonical" href="${SITE}docs/x.html"`);
    expect(page("index.html")).toContain(`rel="canonical" href="${SITE}"`);
    expect(page("404.html")).toContain(`href="${SITE}changelog.html"`);
  });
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
  test("release notes are rendered with raw script tags filtered", () => {
    const html = changelog([rel({ body: "- first\n\n<script>alert(1)</script>" })]);
    expect(html).toContain("<li>first</li>");
    expect(html).toContain("2027-01-02");
    expect(html).not.toContain("<script>");
  });
});

describe("build", () => {
  test("writes every page, the docs index, sitemap and no install.sh until it exists", () => {
    const out = join(tempDir(), "dist");
    mkdirSync(out);
    writeFileSync(join(out, "stale.html"), "old");
    const pages = build(out, []);
    expect(existsSync(join(out, "stale.html"))).toBe(false);
    for (const p of [...pages, "docs/index.html", "favicon.svg", ".nojekyll", "robots.txt", "sitemap.xml"]) expect(existsSync(join(out, p))).toBe(true);
    expect(existsSync(join(out, "install.sh"))).toBe(existsSync(join(import.meta.dir, "..", "install.sh")));
    // The README's status links, as the site build renders them: docs pages that exist.
    const status = readFileSync(join(out, "index.html"), "utf8").match(/<p class="status">.*/)?.[0] ?? "";
    const links = [...status.matchAll(/href="([^"#]*)/g)].map((m) => m[1]);
    expect(links).toEqual(["docs/00-thesis.html", "docs/13-roadmap.html"]);
    for (const l of links) expect(existsSync(join(out, l))).toBe(true);
    const sitemap = readFileSync(join(out, "sitemap.xml"), "utf8");
    expect(sitemap).toContain(`<loc>${SITE}</loc>`);
    expect(sitemap).not.toContain("404");
    for (const p of pages) expect(readFileSync(join(out, p), "utf8")).toMatch(/^<!doctype html>[\s\S]*<main id="main">[\s\S]*<h1/);
  });
});
