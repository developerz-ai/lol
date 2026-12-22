export const esc = (s: string) =>
  s.replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[c] as string);

// The text of HTML made here or by Bun, which escape these five and nothing else.
export const unesc = (s: string) =>
  s.replace(/&(lt|gt|quot|amp|#39);/g, (_, e: string) => ({ lt: "<", gt: ">", quot: '"', amp: "&", "#39": "'" })[e] as string);

// Does a browser on this site open `href` as a web address (a relative one too) or as mail?
export const isSafeLink = (href: string) => ["https:", "http:", "mailto:"].includes(URL.parse(href, "https://this-site.invalid/")?.protocol ?? "");

// Every text that is not from this repo's files goes through here: a release's notes repeat the
// bodies of PRs, and this site hands out the install command. HTML in it is shown as text, a link
// that is not safe is its words alone, and a picture is its description: nothing loads or runs.
export function foreignMd(md: string): string {
  const html = Bun.markdown.html(md, { noHtmlBlocks: true, noHtmlSpans: true });
  return new HTMLRewriter()
    .on("a", {
      element(a) {
        const href = unesc(a.getAttribute("href") ?? "");
        if (isSafeLink(href)) a.setAttribute("href", esc(href));
        else a.removeAndKeepContent();
      },
    })
    .on("img", {
      element(img) {
        img.replace(unesc(img.getAttribute("alt") ?? ""));
      },
    })
    .transform(html);
}
