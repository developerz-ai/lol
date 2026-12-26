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
export type Section = { dir: string; out: "guide" | "docs"; label: string; about: string };
export const GUIDE: Section = { dir: "docs/guide", out: "guide", label: "guide", about: "How to use lol: install it, give it a goal and walk away, mix models, watch the cost, run it in scripts and on GitHub Actions." };
export const IDEA: Section = { dir: "docs/idea", out: "docs", label: "design docs", about: "How lol works inside and why: the agent loop and its judge, providers, subagents, storage, the terminal, and the limits that are known." };

export type Doc = { file: string; slug: string; title: string; md: string };
export type Release = { tag_name: string; name: string | null; published_at: string; html_url: string; body: string | null; draft: boolean; prerelease: boolean };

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

// What a search engine shows under the title of a page: what the README's list says it is for.
export function hooksOf(docs: Doc[]): Map<string, string> {
  const readme = docs.find((d) => d.slug === "index")?.md ?? "";
  const hooks = new Map([...readme.matchAll(/^\| \[[^\]]+\]\(([\w-]+\.md)\) \| (.+?) \|$/gm)].map(([, file, hook]) => [file as string, plain(Bun.markdown.html(hook as string))]));
  for (const d of docs) if (d.slug !== "index" && !hooks.has(d.file)) throw new Error(`${d.file}: no row in the README's list says what it is for`);
  return hooks;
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

// The site in schema.org's words: only what is true, so no rating and no review.
const app = (version: string) => ({
  "@type": "SoftwareApplication", name: "lol", url: SITE, description: DESCRIPTION, image: `${SITE}og.png`,
  applicationCategory: "DeveloperApplication", operatingSystem: "Linux, macOS", softwareVersion: version,
  downloadUrl: `${REPO}/releases/latest`, license: `${REPO}/blob/main/LICENSE`, sameAs: REPO,
  offers: { "@type": "Offer", price: "0", priceCurrency: "USD" },
  author: { "@type": "Organization", name: "developerz.ai", url: "https://www.developerz.ai" },
});

// docs/assets/logo-dark.svg in the page: its bars take the colour of the text. The face has the same
// colours on every ground, and a class to laugh by.
export function inlineLogo(svg: string): string {
  const out = svg.trim().replace(/<title>.*?<\/title>/, "").replace(' role="img" aria-label="lol"', ' class="logo" aria-hidden="true"').replace('fill="#fafafc"', 'fill="currentColor"').replace("<g><circle", '<g class="smile"><circle');
  for (const part of ['class="logo"', "currentColor", 'class="smile"']) if (!out.includes(part)) throw new Error(`docs/assets/logo-dark.svg is not drawn as the site expects: no ${part}`);
  return out;
}

// `look`: the stylesheet it needs on top of site/style.css. `data`: what it says to search engines
// in schema.org's words.
type Page = { path: string; title: string; description: string; body: string; nav: "home" | "guide" | "docs" | "changelog" | ""; look?: "landing" | "docs" | "measured"; data?: Record<string, unknown> };

const minCss = (css: string) => css.replace(/\/\*[\s\S]*?\*\//g, "").replace(/\s+/g, " ").replace(/ ?([{};,]) ?/g, "$1").replaceAll(";}", "}").trim();
const jsonIn = (type: string, value: unknown) => `<script type="${type}">${JSON.stringify(value).replaceAll("<", "\\u003c")}</script>`;
const urlOf = (path: string) => SITE + path.replace(/(^|\/)index\.html$/, "$1");
const BASE = new URL(SITE).pathname;

// `lol --max-cost 5` must not break after its first dash.
const wholeCode = (html: string) => html.replace(/(?<!<pre[^>]*>)<code>([^<]{1,24})<\/code>/g, '<code class="whole">$1</code>');

export function layout(p: Page, css: string, logo = ""): string {
  // 404.html is served at any depth, so it links from the root of the site.
  const lost = p.path === "404.html";
  const up = lost ? BASE : "../".repeat(p.path.split("/").length - 1);
  const cur = (n: Page["nav"]) => (p.nav === n ? ' aria-current="page"' : "");
  return `<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>${esc(p.title)}</title>
<meta name="description" content="${esc(p.description)}">
<meta name="color-scheme" content="dark light">
${lost ? '<meta name="robots" content="noindex">' : `<link rel="canonical" href="${urlOf(p.path)}"><meta property="og:url" content="${urlOf(p.path)}">`}
<meta property="og:type" content="website"><meta property="og:site_name" content="lol"><meta property="og:title" content="${esc(p.title)}">
<meta property="og:description" content="${esc(p.description)}">
<meta property="og:image" content="${SITE}og.png"><meta property="og:image:width" content="1200"><meta property="og:image:height" content="630">
<meta property="og:image:alt" content="lol: one line in, merged pull requests out"><meta name="twitter:card" content="summary_large_image">
<link rel="icon" href="${up}favicon.svg" type="image/svg+xml"><link rel="apple-touch-icon" href="${up}apple-touch-icon.png">
<script>try{var t=localStorage.getItem("theme");if(t)document.documentElement.dataset.theme=t}catch(e){}</script>
<style>${minCss(css)}</style>
<noscript><style>.search{display:none}</style></noscript>
${p.data ? `${jsonIn("application/ld+json", { "@context": "https://schema.org", ...p.data })}\n` : ""}${jsonIn("speculationrules", { prefetch: [{ where: { href_matches: `${BASE}*` }, eagerness: "moderate" }] })}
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

// The notes of a release without their section on installing, which ends each of them.
export function withoutInstall(md: string): string {
  let level = 0; // of the heading that is being left out, with what stands under it
  let fence = ""; // the marks that opened the code we are in: as many of the same close it
  const kept = md.split("\n").filter((line) => {
    const [, marks = "", info = ""] = line.match(/^ {0,3}(`{3,}|~{3,})(.*)$/) ?? [];
    if (fence === "") fence = marks[0] === "`" && info.includes("`") ? "" : marks;
    else if (marks.startsWith(fence) && info.trim() === "") fence = "";
    const heading = fence !== "" ? null : line.match(/^(#+) +(.*?)\s*$/);
    if (heading && (level === 0 || (heading[1] as string).length <= level)) level = heading[2] === "Install" ? (heading[1] as string).length : 0;
    return level === 0;
  });
  return kept.join("\n");
}

// A release's notes start at any heading level; on the page they stand under the release's h2.
const notes = (md: string) =>
  foreignMd(md).replace(/<(\/?)h([1-5])>/g, (_, end: string, level: string) => `<${end}h${Math.max(3, Number(level) + 1)}>`);

// What the changelog shows: no draft, and no pre-release whose release is out, as that repeats its notes.
function published(releases: Release[]): Release[] {
  const tags = new Set(releases.filter((r) => !r.draft).map((r) => r.tag_name));
  return releases.filter((r) => !r.draft && !(r.prerelease && tags.has(r.tag_name.replace(/-.*/, ""))));
}

export const releaseList = (releases: Release[]) => published(releases).map((r) => `<li><a href="#${esc(r.tag_name)}">${esc(r.name || r.tag_name)}</a></li>`).join("");

export function changelog(releases: Release[] | null): string {
  if (releases === null) return `<h1>Changelog</h1><p>Offline build: releases were not fetched. See <a href="${REPO}/releases">GitHub releases</a>.</p>`;
  const shown = published(releases);
  if (shown.length === 0) return `<h1>Changelog</h1><p>No releases yet.</p>`;
  const bad = shown.find((r) => !isSafeLink(r.html_url));
  if (bad) throw new Error(`release ${bad.tag_name}: its address is no web address: ${bad.html_url}`);
  const items = shown.map((r) => `<article><h2 id="${esc(r.tag_name)}"><a href="${esc(r.html_url)}">${esc(r.name || r.tag_name)}</a></h2>
<p class="muted"><time datetime="${esc(r.published_at)}">${esc(r.published_at.slice(0, 10))}</time></p>${notes(withoutInstall(r.body ?? ""))}</article>`);
  return `<h1>Changelog</h1>\n${items.join("\n")}`;
}

async function fetchReleases(): Promise<Release[]> {
  const headers: Record<string, string> = { accept: "application/vnd.github+json", "user-agent": "lol-site-build" };
  if (process.env.GITHUB_TOKEN) headers.authorization = `Bearer ${process.env.GITHUB_TOKEN}`;
  const res = await fetch("https://api.github.com/repos/developerz-ai/lol/releases?per_page=100", { headers, signal: AbortSignal.timeout(20_000) });
  if (!res.ok) throw new Error(`GitHub releases: HTTP ${res.status} ${await res.text()}`);
  return (await res.json()) as Release[];
}

// `root` is the way from the page to the root of the site.
const searchForm = (root: string, more = "") =>
  `<form class="search" role="search" data-root="${root}"${more}><input type="search" placeholder="Search the docs" aria-label="Search the docs" aria-keyshortcuts="/" autocomplete="off" spellcheck="false"><kbd aria-hidden="true">/</kbd><p role="status"></p><ol></ol></form>`;

// A text with a list beside it: open on a wide screen, scrolled to the page that is being read and
// the two before it when that is far down; on a narrow one a line that stays at the top.
const withList = (root: string, list: { name: string; label: string; items: string }, text: string) => `<div class="docs">
<div class="side">
${searchForm(root)}
<details class="toc"><summary>${esc(list.name)}</summary><nav aria-label="${esc(list.label)}"><ol>${list.items}</ol></nav></details><script>if(matchMedia("(min-width:60rem)").matches){let t=document.currentScript.previousElementSibling,at;t.open=true;at=t.querySelector("[aria-current]")?.parentNode;if(at?.offsetTop>innerHeight/2)t.parentNode.scrollTop=(at.previousElementSibling?.previousElementSibling??at).offsetTop-t.previousElementSibling.offsetHeight}</script>
</div>
<article class="prose">${text}</article>
</div>
<script type="module" src="${root}docs.js"></script>`;

export function build(out: string, releases: Release[] | null): string[] {
  const read = (f: string) => readFileSync(join(ROOT, f), "utf8");
  const cssOf = ({ look }: Page) => read("site/style.css") + (look ? read(`site/${look}.css`) : "");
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
  const index = { guide: [] as Found[], docs: [] as Found[] };
  const docPage = (section: Section, docs: Doc[], hooks: Map<string, string>, d: Doc): Page => {
    const path = `${section.out}/${d.slug}.html`;
    const html = renderMd(d.md, section, links);
    index[section.out].push(...sections(path, d.title, html));
    const step = (to: Doc | undefined, rel: string) => (to ? `<a rel="${rel}" href="${to.slug}.html">${esc(to.title)}</a>` : "<span></span>");
    const at = docs.indexOf(d);
    const crumbs = [["lol", SITE], [section.out === "guide" ? "Guide" : "Design", `${SITE}${section.out}/`], ...(d.slug === "index" ? [] : [[d.title, urlOf(path)]])];
    return {
      path, title: `${d.title} · lol ${section.label}`, description: d.slug === "index" ? section.about : `${d.title}, from the lol ${section.label}: ${hooks.get(d.file)}.`, nav: section.out, look: "docs",
      data: { "@type": "BreadcrumbList", itemListElement: crumbs.map(([name, item], i) => ({ "@type": "ListItem", position: i + 1, name, item })) },
      body: withList("../", { name: `Contents · ${d.title}`, label: "Pages", items: tocOf(docs, d, html) },
        `${withAnchors(html)}<nav class="step" aria-label="Previous and next page">${step(docs[at - 1], "prev")}${step(docs[at + 1], "next")}</nav><p class="muted"><a href="${REPO}/edit/main/${section.dir}/${d.file}">Edit this page</a></p>`),
    };
  };
  const pages: Page[] = [
    { path: "index.html", title: "lol: the coding agent CLI you don't have to watch", description: DESCRIPTION, nav: "home", look: "landing", data: app(latest.release.replace(/^v/, "")), body: home },
    { path: "measured.html", title: "Measured · lol", description: "Startup, first token, memory and size of every lol release, with the budget and the run each number is from.", nav: "", look: "measured", body: measuredPage(history, budgets) },
    { path: "changelog.html", title: "Changelog · lol", description: "What changed for you in each release of lol, the newest first.", nav: "changelog", look: "docs", body: withList("", { name: "All releases", label: "Releases", items: releaseList(releases ?? []) }, changelog(releases)) },
    { path: "404.html", title: "Not found · lol", description: DESCRIPTION, nav: "", look: "docs", body: `<h1>Not found</h1>
<p>There is no page at this address. The docs may have what you were looking for:</p>
${searchForm(BASE, " data-lost")}
<p>Or go to <a href="${BASE}guide/start.html">install and first task</a>, <a href="${BASE}guide/">the whole guide</a>, <a href="${BASE}guide/trouble.html">when something goes wrong</a> or <a href="${BASE}">the front page</a>.</p>
<script type="module" src="${BASE}docs.js"></script>` },
    ...parts.flatMap(({ section, docs }) => {
      const hooks = hooksOf(docs);
      return docs.map((d) => docPage(section, docs, hooks, d));
    }),
  ];
  rmSync(out, { recursive: true, force: true });
  for (const { section } of parts) mkdirSync(join(out, section.out), { recursive: true });
  for (const p of pages) writeFileSync(join(out, p.path), layout(p, cssOf(p), logo));
  for (const f of ["docs.js", "og.png", "apple-touch-icon.png"]) copyFileSync(join(import.meta.dir, f), join(out, f));
  copyFileSync(join(ROOT, "docs/assets/mark.svg"), join(out, "favicon.svg"));
  copyFileSync(join(ROOT, "install.sh"), join(out, "install.sh"));
  for (const { section } of parts) {
    // The page that lists the others comes after what it lists.
    const lists = Map.groupBy(index[section.out], ({ page }) => page.endsWith("/index.html"));
    writeFileSync(join(out, section.out, "search.json"), JSON.stringify([...(lists.get(false) ?? []), ...(lists.get(true) ?? [])]));
  }
  writeFileSync(join(out, ".nojekyll"), "");
  writeFileSync(join(out, "robots.txt"), `User-agent: *\nAllow: /\nSitemap: ${SITE}sitemap.xml\n`);
  const urls = pages.filter((p) => p.path !== "404.html").map((p) => `<url><loc>${urlOf(p.path)}</loc></url>`);
  writeFileSync(join(out, "sitemap.xml"), `<?xml version="1.0" encoding="UTF-8"?>\n<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">${urls.join("")}</urlset>\n`);
  return pages.map((p) => p.path);
}

if (import.meta.main) {
  const releases = process.argv.includes("--offline") ? null : await fetchReleases();
  const out = join(import.meta.dir, "dist");
  console.log(`site: ${build(out, releases).length} pages → ${out}`);
}
