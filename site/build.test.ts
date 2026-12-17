import { afterEach, describe, expect, test } from "bun:test";
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, extname, join } from "node:path";
import { build, changelog, type Doc, esc, GUIDE, IDEA, inReadmeOrder, landing, layout, loadDocs, pagesOf, type Release, readStatus, renderMd, rewriteHref, SITE } from "./build";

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
  test("reads titles and slugs, README becomes index", () => {
    const d = tempDir();
    writeFileSync(join(d, "README.md"), "# Index\n");
    writeFileSync(join(d, "01-x.md"), "intro\n\n# 01 — X\n");
    expect(loadDocs(d).map((x) => [x.slug, x.title])).toEqual([["01-x", "01 — X"], ["index", "Index"]]);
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
  test("esc escapes HTML", () => {
    expect(esc(`<a href="x">'&'</a>`)).toBe("&lt;a href=&quot;x&quot;&gt;&#39;&amp;&#39;&lt;/a&gt;");
  });
  test("landing never claims the installer before install.sh exists", () => {
    const t = "{{status}}|{{site}}install.sh|{{install_note}}";
    expect(landing(t, "**Status:** M0.", false)).toContain("Not live yet");
    // The README's links are written for the repo root; as they are, they 404 on the site.
    const linked = landing(t, "[a](docs/idea/00-thesis.md#limits) [b](docs/idea/README.md) [c](LICENSE) [d](https://example.com/x.md)", true, pages);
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
    const written = build(out, []);
    expect(existsSync(join(out, "stale.html"))).toBe(false);
    for (const p of [...written, "guide/index.html", "docs/index.html", "favicon.svg", ".nojekyll", "robots.txt", "sitemap.xml"]) expect(existsSync(join(out, p))).toBe(true);
    expect(existsSync(join(out, "install.sh"))).toBe(existsSync(join(import.meta.dir, "..", "install.sh")));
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
    for (const p of written) expect(readFileSync(join(out, p), "utf8")).toMatch(/^<!doctype html>[\s\S]*<main id="main">[\s\S]*<h1/);
  });
});
