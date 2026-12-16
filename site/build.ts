// Renders the lol site to site/dist/: landing, docs/idea/*.md, changelog, install.sh.
// Usage: bun site/build.ts [--offline]   (--offline skips the GitHub releases fetch)
// Why a script and not a framework: docs/decisions/006-site-generator.md
import { copyFileSync, existsSync, mkdirSync, readdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { join, posix } from "node:path";

export const SITE = "https://developerz-ai.github.io/lol/";
export const REPO = "https://github.com/developerz-ai/lol";
const ROOT = join(import.meta.dir, "..");
const IDEA = "docs/idea";

export type Doc = { file: string; slug: string; title: string; md: string };
export type Release = { tag_name: string; name: string | null; published_at: string; html_url: string; body: string | null; draft: boolean };

export const esc = (s: string) =>
  s.replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[c] as string);

export function loadDocs(dir = join(ROOT, IDEA)): Doc[] {
  const files = readdirSync(dir).filter((f) => f.endsWith(".md")).sort();
  if (!files.includes("README.md")) throw new Error(`${dir}: no README.md to use as the docs index`);
  return files.map((file) => {
    const md = readFileSync(join(dir, file), "utf8");
    const h1 = md.match(/^# (.+)$/m);
    if (!h1) throw new Error(`${dir}/${file}: no '# title' line`);
    return { file, slug: file === "README.md" ? "index" : file.slice(0, -3), title: h1[1].trim(), md };
  });
}

// A link inside docs/idea becomes a sibling page; anything else in the repo goes to GitHub.
export function rewriteHref(href: string, docs: Set<string>): string {
  if (/^([a-z]+:|#|\/\/)/i.test(href)) return href;
  const [path, hash] = href.split("#", 2);
  const target = posix.normalize(posix.join(IDEA, path));
  const name = posix.basename(target);
  if (posix.dirname(target) === IDEA && docs.has(name)) {
    const page = name === "README.md" ? "index.html" : `${name.slice(0, -3)}.html`;
    return hash ? `${page}#${hash}` : page;
  }
  if (target.startsWith("..")) throw new Error(`link escapes the repo: ${href}`);
  return `${REPO}/blob/main/${target}${hash ? `#${hash}` : ""}`;
}

// The same for a link written at the repo root (the README's), seen from the landing page.
export function rewriteRootHref(href: string, docs: Set<string>): string {
  if (/^([a-z]+:|#|\/\/)/i.test(href)) return href;
  const [path, hash] = href.split("#", 2);
  const page = rewriteHref(posix.relative(IDEA, path) + (hash ? `#${hash}` : ""), docs);
  return page.startsWith(REPO) ? page : `docs/${page}`;
}

export const renderMd = (md: string, docs = new Set<string>()) =>
  Bun.markdown
    .html(md, { headings: { ids: true }, autolinks: true })
    .replace(/href="([^"]*)"/g, (_, h: string) => `href="${esc(rewriteHref(h.replace(/&amp;/g, "&"), docs))}"`);

// The status line is the README's, so the site never claims more than the repo does.
export function readStatus(readme: string): string {
  const line = readme.split("\n").find((l) => l.startsWith("> **Status"));
  if (!line) throw new Error("README.md: no '> **Status' line to show on the landing page");
  return line.slice(2);
}

type Page = { path: string; title: string; description: string; body: string; nav: "home" | "docs" | "changelog" | "" };

export function layout(p: Page, css: string): string {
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
<meta property="og:type" content="website"><meta property="og:title" content="${esc(p.title)}">
<meta property="og:description" content="${esc(p.description)}"><meta property="og:url" content="${canonical}">
<link rel="icon" href="${up}favicon.svg" type="image/svg+xml">
<script>try{var t=localStorage.getItem("theme");if(t)document.documentElement.dataset.theme=t}catch(e){}</script>
<style>${css}</style>
</head>
<body>
<a class="skip" href="#main">Skip to content</a>
<header class="top"><nav aria-label="Site">
<a class="brand" href="${up || "./"}"${cur("home")}>lol</a>
<a href="${up}docs/"${cur("docs")}>Docs</a>
<a href="${up}changelog.html"${cur("changelog")}>Changelog</a>
<a href="${REPO}">GitHub</a>
<button type="button" class="theme" aria-label="Toggle dark mode" onclick="var d=document.documentElement,n=(d.dataset.theme||(matchMedia('(prefers-color-scheme: dark)').matches?'dark':'light'))==='dark'?'light':'dark';d.dataset.theme=n;try{localStorage.setItem('theme',n)}catch(e){}">◐</button>
</nav></header>
<main id="main">
${p.body}
</main>
<footer class="foot"><p>MIT · <a href="${REPO}">developerz-ai/lol</a> · built from <a href="${REPO}/tree/main/docs/idea">docs/idea</a></p></footer>
</body>
</html>
`;
}

// site/landing.html holds the copy; {{status}}, {{install_note}} and {{site}} are filled here.
export function landing(template: string, status: string, hasInstall: boolean, docs = new Set<string>()): string {
  const note = hasInstall
    ? "Installs to <code>~/.local/bin/lol</code>. Linux x86_64 and aarch64."
    : `Not live yet: the installer ships with the first release (milestone M6). Until then, <a href="${REPO}#build-from-source">build from source</a>.`;
  const html = Bun.markdown.html(status).trim().replace(/^<p>|<\/p>$/g, "")
    .replace(/href="([^"]*)"/g, (_, h: string) => `href="${esc(rewriteRootHref(h.replace(/&amp;/g, "&"), docs))}"`);
  return template.replaceAll("{{status}}", html).replaceAll("{{install_note}}", note).replaceAll("{{site}}", SITE);
}

export function changelog(releases: Release[] | null): string {
  if (releases === null) return `<h1>Changelog</h1><p>Offline build: releases were not fetched. See <a href="${REPO}/releases">GitHub releases</a>.</p>`;
  const shown = releases.filter((r) => !r.draft);
  if (shown.length === 0) return `<h1>Changelog</h1><p>No releases yet. The first one is milestone M6 on the <a href="docs/13-roadmap.html">roadmap</a>.</p>`;
  const items = shown.map((r) => `<article><h2 id="${esc(r.tag_name)}"><a href="${esc(r.html_url)}">${esc(r.name || r.tag_name)}</a></h2>
<p class="muted"><time datetime="${esc(r.published_at)}">${esc(r.published_at.slice(0, 10))}</time></p>${Bun.markdown.html(r.body ?? "", { tagFilter: true })}</article>`);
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
  const read = (f: string) => readFileSync(join(import.meta.dir, f), "utf8");
  const css = read("style.css");
  const docs = loadDocs();
  const names = new Set(docs.map((d) => d.file));
  const hasInstall = existsSync(join(ROOT, "install.sh"));
  const desc = "lol: the autonomous coding agent CLI. One C++23 binary, any OpenAI/Anthropic-compatible provider, never asks.";
  const toc = (cur: Doc) =>
    docs.map((d) => `<li><a href="${d.slug}.html"${d === cur ? ' aria-current="page"' : ""}>${esc(d.title)}</a></li>`).join("");
  const pages: Page[] = [
    { path: "index.html", title: "lol: the coding agent CLI for busy devs", description: desc, nav: "home", body: landing(read("landing.html"), readStatus(readFileSync(join(ROOT, "README.md"), "utf8")), hasInstall, names) },
    { path: "changelog.html", title: "Changelog · lol", description: "lol releases.", nav: "changelog", body: changelog(releases) },
    { path: "404.html", title: "Not found · lol", description: desc, nav: "", body: `<h1>Not found</h1><p>No page here. Try <a href="${SITE}docs/">the docs</a>.</p>` },
    ...docs.map((d): Page => ({
      path: `docs/${d.slug}.html`, title: `${d.title} · lol docs`, description: `lol design docs: ${d.title}.`, nav: "docs",
      body: `<div class="docs"><nav class="toc" aria-label="Docs"><ol>${toc(d)}</ol></nav><article class="prose">${renderMd(d.md, names)}<p class="muted"><a href="${REPO}/edit/main/${IDEA}/${d.file}">Edit this page</a></p></article></div>`,
    })),
  ];
  rmSync(out, { recursive: true, force: true });
  mkdirSync(join(out, "docs"), { recursive: true });
  for (const p of pages) writeFileSync(join(out, p.path), layout(p, css));
  copyFileSync(join(import.meta.dir, "favicon.svg"), join(out, "favicon.svg"));
  writeFileSync(join(out, ".nojekyll"), "");
  writeFileSync(join(out, "robots.txt"), `User-agent: *\nAllow: /\nSitemap: ${SITE}sitemap.xml\n`);
  const urls = pages.filter((p) => p.path !== "404.html").map((p) => `<url><loc>${SITE}${p.path.replace(/(^|\/)index\.html$/, "$1")}</loc></url>`);
  writeFileSync(join(out, "sitemap.xml"), `<?xml version="1.0" encoding="UTF-8"?>\n<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">${urls.join("")}</urlset>\n`);
  if (hasInstall) copyFileSync(join(ROOT, "install.sh"), join(out, "install.sh"));
  return pages.map((p) => p.path);
}

if (import.meta.main) {
  const releases = process.argv.includes("--offline") ? null : await fetchReleases();
  const out = join(import.meta.dir, "dist");
  const written = build(out, releases);
  console.log(`site: ${written.length} pages → ${out}${existsSync(join(out, "install.sh")) ? " + install.sh" : " (no install.sh yet)"}`);
}
