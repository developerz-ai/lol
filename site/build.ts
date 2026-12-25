// Renders the lol site to site/dist/: landing, measurements, docs/guide/*.md, docs/idea/*.md,
// changelog, search index, install.sh.
// Usage: bun site/build.ts [--offline]   (--offline skips the GitHub releases fetch)
// Why a script and not a framework: docs/decisions/006-site-generator.md
import { copyFileSync, mkdirSync, readdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { join, posix } from "node:path";
import { esc, foreignMd, isSafeLink, unesc } from "./html";
import { latestRows, measuredPage, readHistory } from "./measured";
import { type Recording, screenHtml } from "./run";

export const SITE = "https://developerz-ai.github.io/lol/";
export const REPO = "https://github.com/developerz-ai/lol";
const ROOT = join(import.meta.dir, "..");

// A directory of Markdown files in the repo and the site directory its pages go to.
export type Section = { dir: string; out: "guide" | "docs"; label: string };
export const GUIDE: Section = { dir: "docs/guide", out: "guide", label: "guide" };
export const IDEA: Section = { dir: "docs/idea", out: "docs", label: "design docs" };

export type Doc = { file: string; slug: string; title: string; md: string };
export type Release = { tag_name: string; name: string | null; published_at: string; html_url: string; body: string | null; draft: boolean };

export function loadDocs(dir = join(ROOT, IDEA.dir)): Doc[] {
  const files = readdirSync(dir).filter((f) => f.endsWith(".md")).sort();
  if (!files.includes("README.md")) throw new Error(`${dir}: no README.md to use as the docs index`);
  return ["README.md", ...files.filter((f) => f !== "README.md")].map((file) => {
    const md = readFileSync(join(dir, file), "utf8");
    const h1 = md.match(/^# (.+)$/m)?.[1];
    if (!h1) throw new Error(`${dir}/${file}: no '# title' line`);
    return { file, slug: file === "README.md" ? "index" : file.slice(0, -3), title: h1.trim(), md };
  });
}

// The guide's README ends with the list of its pages: that is their order (a link in the text above
// it does not count), and a page it leaves out is an error.
export function inReadmeOrder(docs: Doc[]): Doc[] {
  const index = docs.find((d) => d.slug === "index");
  const listed = [...(index?.md.matchAll(/\]\(([\w-]+\.md)\)/g) ?? [])].map((m) => m[1]);
  const place = (d: Doc) => (d === index ? -1 : listed.lastIndexOf(d.file));
  for (const d of docs) if (d !== index && place(d) < 0) throw new Error(`${d.file}: the README does not link it`);
  return [...docs].sort((a, b) => place(a) - place(b));
}

// Repo path of every rendered Markdown file → its page on the site.
export type Pages = Map<string, string>;
export const pagesOf = (section: Section, docs: Pick<Doc, "file" | "slug">[]): [string, string][] =>
  docs.map((d) => [`${section.dir}/${d.file}`, `${section.out}/${d.slug}.html`]);

// A link written in the repo directory `from`, as a page in the site directory `at` needs it: to
// the page of a rendered file, and to GitHub for anything else in the repo.
export function rewriteHref(href: string, from: string, at: string, pages: Pages): string {
  if (/^([a-z]+:|#|\/\/)/i.test(href)) return href;
  const [path = "", hash] = href.split("#", 2);
  const target = posix.normalize(posix.join(from, path));
  if (target.startsWith("..")) throw new Error(`link escapes the repo: ${href}`);
  const page = pages.get(target);
  return (page ? posix.relative(at, page) : `${REPO}/blob/main/${target}`) + (hash ? `#${hash}` : "");
}

const rewriteLinks = (html: string, from: string, at: string, pages: Pages) =>
  html.replace(/href="([^"]*)"/g, (_, h: string) => `href="${esc(rewriteHref(h.replace(/&amp;/g, "&"), from, at, pages))}"`);

// Heading ids as GitHub makes them, so one `#anchor` works there and here.
function githubIds(html: string): string {
  const seen = new Map<string, number>();
  return html.replace(/<(h[1-6])>(.*?)<\/\1>/gs, (_, tag: string, inner: string) => {
    const text = inner.replace(/<[^>]*>/g, "").replace(/&[a-z]+;|&#\d+;/g, "");
    const slug = text.toLowerCase().replace(/[^\p{L}\p{N}\p{M} _-]/gu, "").replaceAll(" ", "-");
    const n = seen.get(slug) ?? 0;
    seen.set(slug, n + 1);
    return `<${tag} id="${n === 0 ? slug : `${slug}-${n}`}">${inner}</${tag}>`;
  });
}

// Terminal output (a fence without a language), escaped: what you type stands out, ✓ and ✗ keep
// their colours.
const terminal = (text: string) =>
  text
    .replace(/^((?:\$|❯) .*)$/gm, '<span class="typed">$1</span>')
    .replace(/^(\s*)✓/gm, '$1<span class="ok">✓</span>')
    .replace(/^(\s*)✗/gm, '$1<span class="bad">✗</span>');

export const renderMd = (md: string, section = IDEA, pages: Pages = new Map()) => {
  const html = Bun.markdown.html(md, { autolinks: true, noHtmlBlocks: true, noHtmlSpans: true });
  const fences = html.replace(/<pre><code>([\s\S]*?)<\/code><\/pre>/g, (_, text: string) => `<pre><code>${terminal(text)}</code></pre>`);
  // A wide table or code block scrolls by itself: the keyboard must be able to reach it.
  const reachable = fences.replace(/<pre><code class=[\s\S]*?<\/pre>/g, '<div class="code">$&</div>').replaceAll("<pre>", '<pre tabindex="0">').replaceAll("<table>", '<div class="wide" tabindex="0"><table>').replaceAll("</table>", "</table></div>");
  return rewriteLinks(githubIds(reachable), section.dir, section.out, pages);
};

// Each heading of a page links to itself, so a reader can take the address of what they read.
export const withAnchors = (html: string) =>
  html.replace(/<(h[2-4]) id="([^"]*)">(.*?)<\/\1>/gs, (_, tag: string, id: string, inner: string) => `<${tag} id="${id}">${inner}<a class="anchor" href="#${id}" aria-label="Link to this section">#</a></${tag}>`);

const plain = (html: string) =>
  unesc(html.replace(/<\/(?:td|th|li|p|pre|h[1-6])>/g, " ").replace(/<[^>]*>/g, ""))
    .replace(/\s+/g, " ")
    .trim();

// One search record per heading of a rendered page, with the text under it.
export type Found = { page: string; title: string; heading: string; id: string; text: string };
export function sections(page: string, title: string, html: string): Found[] {
  const parts = html.split(/<h[1-6] id="([^"]*)">([\s\S]*?)<\/h[1-6]>/);
  const records: Found[] = [];
  for (let i = 1; i < parts.length; i += 3) {
    records.push({ page, title, heading: plain(parts[i + 1] as string), id: parts[i] as string, text: plain(parts[i + 2] as string) });
  }
  return records;
}

// The page list, with the headings of the page being read under its name.
export function tocOf(docs: Doc[], cur: Doc, html: string): string {
  const headings = [...html.matchAll(/<h2 id="([^"]*)">([\s\S]*?)<\/h2>/g)].map(([, id, inner]) => `<li><a href="#${id}">${esc(plain(inner as string))}</a></li>`);
  const under = headings.length > 1 ? `<ol>${headings.join("")}</ol>` : "";
  return docs
    .map((d) => `<li><a href="${d.slug}.html"${d === cur ? ' aria-current="page"' : ""}>${esc(d.title)}</a>${d === cur ? under : ""}</li>`)
    .join("");
}

// The status line is the README's, so the site never claims more than the repo does.
export function readStatus(readme: string): string {
  const line = readme.split("\n").find((l) => l.startsWith("> **Status"));
  if (!line) throw new Error("README.md: no '> **Status' line to show on the landing page");
  return line.slice(2);
}

const DESCRIPTION = "A coding agent for the terminal that works without you: from one line to merged pull requests, no permission prompts. One signed binary for Linux and macOS, any OpenAI- or Anthropic-compatible provider.";

// docs/assets/logo-dark.svg in the page: its bars take the colour of the text. The face has the same
// colours on every ground, and a class to laugh by.
export function inlineLogo(svg: string): string {
  const out = svg.trim().replace(/<title>.*?<\/title>/, "").replace(' role="img" aria-label="lol"', ' class="logo" aria-hidden="true"').replace('fill="#fafafc"', 'fill="currentColor"').replace("<g><circle", '<g class="smile"><circle');
  for (const part of ['class="logo"', "currentColor", 'class="smile"']) if (!out.includes(part)) throw new Error(`docs/assets/logo-dark.svg is not drawn as the site expects: no ${part}`);
  return out;
}

type Page = { path: string; title: string; description: string; body: string; nav: "home" | "guide" | "docs" | "changelog" | "" };

// `lol --max-cost 5` must not break after its first dash.
const wholeCode = (html: string) => html.replace(/(?<!<pre[^>]*>)<code>([^<]{1,24})<\/code>/g, '<code class="whole">$1</code>');

export function layout(p: Page, css: string, logo = ""): string {
  // 404.html is served at any depth, so it links absolutely.
  const up = p.path === "404.html" ? SITE : "../".repeat(p.path.split("/").length - 1);
  const cur = (n: Page["nav"]) => (p.nav === n ? ' aria-current="page"' : "");
  const canonical = SITE + p.path.replace(/(^|\/)index\.html$/, "$1");
  return `<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>${esc(p.title)}</title>
<meta name="description" content="${esc(p.description)}">
<meta name="color-scheme" content="dark light">
<link rel="canonical" href="${canonical}">
<meta property="og:type" content="website"><meta property="og:site_name" content="lol"><meta property="og:title" content="${esc(p.title)}">
<meta property="og:description" content="${esc(p.description)}"><meta property="og:url" content="${canonical}">
<meta property="og:image" content="${SITE}og.png"><meta property="og:image:width" content="1200"><meta property="og:image:height" content="630">
<meta property="og:image:alt" content="lol: one line in, merged pull requests out"><meta name="twitter:card" content="summary_large_image">
<link rel="icon" href="${up}favicon.svg" type="image/svg+xml"><link rel="apple-touch-icon" href="${up}apple-touch-icon.png">
<script>try{var t=localStorage.getItem("theme");if(t)document.documentElement.dataset.theme=t}catch(e){}</script>
<style>${css.replace(/\/\*[\s\S]*?\*\//g, "").replace(/\s+/g, " ")}</style>
<noscript><style>.search{display:none}</style></noscript>
</head>
<body>
<a class="skip" href="#main">Skip to content</a>
<header class="top"><nav aria-label="Site">
<a class="brand" href="${up || "./"}"${cur("home")} aria-label="lol">${logo}</a>
<a href="${up}guide/"${cur("guide")}>Guide</a>
<a href="${up}docs/"${cur("docs")}>Design</a>
<a href="${up}changelog.html"${cur("changelog")}>Changelog</a>
<a class="repo" href="${REPO}">GitHub</a>
<button type="button" class="theme" aria-label="Toggle dark mode" onclick="var d=document.documentElement,n=(d.dataset.theme||(matchMedia('(prefers-color-scheme: dark)').matches?'dark':'light'))==='dark'?'light':'dark';d.dataset.theme=n;try{localStorage.setItem('theme',n)}catch(e){}"><svg viewBox="0 0 16 16" aria-hidden="true"><circle cx="8" cy="8" r="6.5" fill="none" stroke="currentColor" stroke-width="1.5"/><path d="M8 1.5a6.5 6.5 0 0 1 0 13z" fill="currentColor"/></svg></button>
</nav></header>
<main id="main">
${wholeCode(p.body)}
</main>
<footer class="foot"><p>MIT · by <a href="https://www.developerz.ai">developerz.ai</a> · <a href="${REPO}">developerz-ai/lol</a> · <a href="${up}measured.html">Measured</a> · built from <a href="${REPO}/tree/main/docs">docs</a></p></footer>
</body>
</html>
`;
}

// site/landing.html holds the copy; every {{name}} in it is filled here.
export function landing(template: string, status: string, values: Record<string, string>, pages: Pages = new Map()): string {
  const line = rewriteLinks(Bun.markdown.html(status).trim().replace(/^<p>|<\/p>$/g, ""), "", "", pages);
  const all: Record<string, string> = { ...values, status: line, site: SITE };
  return template.replace(/\{\{(\w+)\}\}/g, (place, name: string) => {
    const value = all[name];
    if (value === undefined) throw new Error(`site/landing.html: nothing fills ${place}`);
    return value;
  });
}

// A release's notes start at any heading level; on the page they stand under the release's h2.
const notes = (md: string) =>
  foreignMd(md).replace(/<(\/?)h([1-5])>/g, (_, end: string, level: string) => `<${end}h${Math.max(3, Number(level) + 1)}>`);

export function changelog(releases: Release[] | null): string {
  if (releases === null) return `<h1>Changelog</h1><p>Offline build: releases were not fetched. See <a href="${REPO}/releases">GitHub releases</a>.</p>`;
  const shown = releases.filter((r) => !r.draft);
  if (shown.length === 0) return `<h1>Changelog</h1><p>No releases yet.</p>`;
  const bad = shown.find((r) => !isSafeLink(r.html_url));
  if (bad) throw new Error(`release ${bad.tag_name}: its address is no web address: ${bad.html_url}`);
  const items = shown.map((r) => `<article><h2 id="${esc(r.tag_name)}"><a href="${esc(r.html_url)}">${esc(r.name || r.tag_name)}</a></h2>
<p class="muted"><time datetime="${esc(r.published_at)}">${esc(r.published_at.slice(0, 10))}</time></p>${notes(r.body ?? "")}</article>`);
  return `<h1>Changelog</h1>\n${items.join("\n")}`;
}

async function fetchReleases(): Promise<Release[]> {
  const headers: Record<string, string> = { accept: "application/vnd.github+json", "user-agent": "lol-site-build" };
  if (process.env.GITHUB_TOKEN) headers.authorization = `Bearer ${process.env.GITHUB_TOKEN}`;
  const res = await fetch("https://api.github.com/repos/developerz-ai/lol/releases?per_page=100", { headers, signal: AbortSignal.timeout(20_000) });
  if (!res.ok) throw new Error(`GitHub releases: HTTP ${res.status} ${await res.text()}`);
  return (await res.json()) as Release[];
}

export function build(out: string, releases: Release[] | null): string[] {
  const read = (f: string) => readFileSync(join(ROOT, f), "utf8");
  const css = read("site/style.css");
  const parts = [
    { section: GUIDE, docs: inReadmeOrder(loadDocs(join(ROOT, GUIDE.dir))) },
    { section: IDEA, docs: loadDocs() },
  ];
  const links: Pages = new Map(parts.flatMap(({ section, docs }) => pagesOf(section, docs)));
  const readme = read("README.md");
  const run = JSON.parse(read("site/run.json")) as Recording;
  const logo = inlineLogo(read("docs/assets/logo-dark.svg"));
  const budgets = JSON.parse(read("bench/budgets.json"));
  const history = readHistory(read("bench/history.json"), budgets);
  const latest = history.at(-1) as (typeof history)[number];
  const home = landing(read("site/landing.html"), readStatus(readme), {
    wide: screenHtml(run.wide, "wide"),
    narrow: screenHtml(run.narrow, "narrow"),
    recorded: `lol ${esc(run.version)}, <time>${esc(run.date)}</time>`,
    player: read("site/player.js").replace(/^\/\/.*\n/gm, "").replace(/\n\s*/g, "\n").trim(),
    measured: latestRows(history, budgets),
    version: esc(latest.release),
    date: latest.date,
    source: esc(latest.source),
  }, links);
  const index: Found[] = [];
  const docPage = (section: Section, docs: Doc[], d: Doc): Page => {
    const path = `${section.out}/${d.slug}.html`;
    const html = renderMd(d.md, section, links);
    index.push(...sections(path, d.title, html));
    const step = (to: Doc | undefined, rel: string) => (to ? `<a rel="${rel}" href="${to.slug}.html">${esc(to.title)}</a>` : "<span></span>");
    const at = docs.indexOf(d);
    return {
      path, title: `${d.title} · lol ${section.label}`, description: `lol ${section.label}: ${d.title}.`, nav: section.out,
      body: `<div class="docs">
<div class="side">
<form class="search" role="search" data-root="../"><input type="search" placeholder="Search the docs" aria-label="Search the docs" autocomplete="off" spellcheck="false"><p role="status"></p><ol></ol></form>
<details class="toc"><summary>All pages: ${esc(section.label)}</summary><nav aria-label="Pages"><ol>${tocOf(docs, d, html)}</ol></nav></details><script>if(matchMedia("(min-width:60rem)").matches)document.currentScript.previousElementSibling.open=true</script>
</div>
<article class="prose">${withAnchors(html)}<nav class="step" aria-label="Previous and next page">${step(docs[at - 1], "prev")}${step(docs[at + 1], "next")}</nav><p class="muted"><a href="${REPO}/edit/main/${section.dir}/${d.file}">Edit this page</a></p></article>
</div>
<script type="module" src="../docs.js"></script>`,
    };
  };
  const pages: Page[] = [
    { path: "index.html", title: "lol: the coding agent CLI you don't have to watch", description: DESCRIPTION, nav: "home", body: home },
    { path: "measured.html", title: "Measured · lol", description: "Startup, first token, memory and size of every lol release, with the budget and the run each number is from.", nav: "", body: measuredPage(history, budgets) },
    { path: "changelog.html", title: "Changelog · lol", description: "What changed in each lol release.", nav: "changelog", body: `<div class="prose">${changelog(releases)}</div>` },
    { path: "404.html", title: "Not found · lol", description: DESCRIPTION, nav: "", body: `<h1>Not found</h1><p>No page here. Try <a href="${SITE}guide/">the guide</a>.</p>` },
    ...parts.flatMap(({ section, docs }) => docs.map((d) => docPage(section, docs, d))),
  ];
  rmSync(out, { recursive: true, force: true });
  for (const { section } of parts) mkdirSync(join(out, section.out), { recursive: true });
  for (const p of pages) writeFileSync(join(out, p.path), layout(p, css, logo));
  for (const f of ["docs.js", "og.png", "apple-touch-icon.png"]) copyFileSync(join(import.meta.dir, f), join(out, f));
  copyFileSync(join(ROOT, "docs/assets/mark.svg"), join(out, "favicon.svg"));
  copyFileSync(join(ROOT, "install.sh"), join(out, "install.sh"));
  writeFileSync(join(out, "search.json"), JSON.stringify(index));
  writeFileSync(join(out, ".nojekyll"), "");
  writeFileSync(join(out, "robots.txt"), `User-agent: *\nAllow: /\nSitemap: ${SITE}sitemap.xml\n`);
  const urls = pages.filter((p) => p.path !== "404.html").map((p) => `<url><loc>${SITE}${p.path.replace(/(^|\/)index\.html$/, "$1")}</loc></url>`);
  writeFileSync(join(out, "sitemap.xml"), `<?xml version="1.0" encoding="UTF-8"?>\n<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">${urls.join("")}</urlset>\n`);
  return pages.map((p) => p.path);
}

if (import.meta.main) {
  const releases = process.argv.includes("--offline") ? null : await fetchReleases();
  const out = join(import.meta.dir, "dist");
  console.log(`site: ${build(out, releases).length} pages → ${out}`);
}
