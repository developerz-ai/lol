// What the guide and the design docs do beyond being read: search, and copy a block of code. The
// index (guide/search.json and docs/search.json, written by build.ts) is fetched when the field is
// first used, so a page that is only read never pays for it.

const words = (query) => query.toLowerCase().split(/\s+/).filter(Boolean);

const literal = (word) => word.replace(/[\\^$.*+?()[\]{}|/]/g, "\\$&");

// A record as the search reads it: put into lower case once, not again at every key.
export function prepared(record) {
  const [title, heading] = [record.title.toLowerCase(), record.heading.toLowerCase()];
  return { record, title, heading, all: `${title} ${heading} ${record.text.toLowerCase()}` };
}

// The sections that hold every word of the query, best first: a word counts most in the heading,
// then in the title of the page, then in the text, and nothing inside a longer word; the whole
// query in one place counts once more for each of its words, so a message that is pasted finds itself. One pass over the index, whose order decides a draw.
export function search(index, query) {
  const asked = words(query);
  if (asked.length === 0) return [];
  const phrase = asked.join(" ");
  const whole = asked.map((word) => new RegExp(`(?<![\\p{L}\\p{N}])${literal(word)}`, "u"));
  const found = []; // by points
  for (const { record, title, heading, all } of index) {
    if (!asked.every((word) => all.includes(word))) continue;
    let points = heading === phrase ? asked.length + 1 : all.includes(phrase) ? asked.length : 0;
    for (const word of whole) points += word.test(heading) ? 3 : word.test(title) ? 2 : word.test(all) ? 1 : 0;
    (found[points] ??= []).push(record);
  }
  return found.reverse().flat();
}

// The part of the text around the first word it holds.
function excerpt(text, query, width = 110) {
  const lower = text.toLowerCase();
  const all = words(query);
  const phrase = lower.indexOf(all.join(" "));
  const at = phrase >= 0 ? phrase : Math.max(0, ...all.slice(0, 1).map((word) => lower.indexOf(word)));
  const from = at < width / 3 ? 0 : text.lastIndexOf(" ", at - width / 4) + 1;
  const to = from + width < text.length ? text.lastIndexOf(" ", from + width) : text.length;
  return (from > 0 ? "… " : "") + text.slice(from, to > from ? to : from + width) + (to < text.length ? " …" : "");
}

// The text cut where a word of the query stands: every second piece is one.
export function cuts(text, query) {
  const all = words(query).map(literal);
  return all.length === 0 ? [text] : text.split(new RegExp(`(${all.join("|")})`, "giu"));
}

const marked = (text, query) =>
  cuts(text, query).map((piece, i) => {
    if (i % 2 === 0) return piece;
    const mark = document.createElement("mark");
    mark.textContent = piece;
    return mark;
  });

const SHOWN = 12;

function wire(form) {
  const field = form.querySelector("input");
  const list = form.querySelector("ol");
  const count = form.querySelector("[role=status]");
  const root = new URL(form.dataset.root, location.href);
  const parts = ["guide", "docs"]; // still to fetch: the guide first, as it is small and holds most answers
  const index = [];
  let loading;
  let failed = "";

  const show = () => {
    const query = field.value.trim();
    const hits = search(index, query);
    form.classList.toggle("open", query !== "");
    count.textContent =
      query === "" ? ""
      : failed ? `The search did not load (${failed}). Type on to try again.`
      : hits.length > SHOWN ? `The best ${SHOWN} of ${hits.length}`
      : hits.length > 0 ? `${hits.length} found`
      : parts.length > 0 ? "Searching…"
      : `Nothing found for “${query}”.`;
    const chosen = list.contains(document.activeElement) ? document.activeElement.href : "";
    list.replaceChildren(
      ...hits.slice(0, SHOWN).map((hit) => {
        const link = document.createElement("a");
        link.href = new URL(`${hit.page}#${hit.id}`, root).href;
        const name = document.createElement("strong");
        name.append(...marked(hit.heading === hit.title ? hit.title : `${hit.title} › ${hit.heading}`, query));
        const text = document.createElement("span");
        text.append(...marked(excerpt(hit.text, query), query));
        link.append(name, text);
        const item = document.createElement("li");
        item.append(link);
        return item;
      }),
    );
    if (chosen) ([...list.querySelectorAll("a")].find((link) => link.href === chosen) ?? field).focus();
  };
  const fetchRest = async () => {
    while (parts.length > 0) {
      const response = await fetch(new URL(`${parts[0]}/search.json`, root));
      if (!response.ok) throw new Error(`HTTP ${response.status}`);
      for (const record of await response.json()) index.push(prepared(record));
      parts.shift();
      failed = "";
      show();
    }
  };
  const load = () =>
    (loading ??= fetchRest().catch((error) => {
      failed = error.message;
      loading = undefined; // the next key tries again
      show();
    }));
  const clear = () => {
    field.value = "";
    show();
  };
  field.addEventListener("focus", load);
  field.addEventListener("input", () => {
    void load();
    show();
  });
  addEventListener("hashchange", clear); // a hit on this page was chosen
  form.addEventListener("submit", async (event) => {
    event.preventDefault();
    if (!list.firstChild) await load();
    list.querySelector("a")?.click();
  });
  if ("lost" in form.dataset) {
    // No page at this address: look for the words of its last part.
    field.value = (location.pathname.split("/").findLast(Boolean) ?? "").replace(/\.\w+$/, "").replace(/[-_]+/g, " ");
    void load();
    show();
  }
  addEventListener("keydown", (event) => {
    if (event.key === "Escape" && form.contains(document.activeElement)) {
      field.focus();
      clear();
    } else if (/^Arrow(Up|Down)$/.test(event.key) && form.contains(document.activeElement)) {
      const stops = [field, ...list.querySelectorAll("a")];
      const next = stops[stops.indexOf(document.activeElement) + (event.key === "ArrowDown" ? 1 : -1)];
      if (next) {
        event.preventDefault();
        next.focus();
      }
    } else if (event.key === "/" && !event.ctrlKey && !event.metaKey && !event.altKey && !document.activeElement?.matches("input, textarea")) {
      event.preventDefault();
      field.focus();
    }
  });
}

// A button on each block that is there to be used, not on the ones that show a terminal.
function copyable(block) {
  const button = document.createElement("button");
  button.type = "button";
  button.textContent = "Copy";
  button.addEventListener("click", async () => {
    const code = block.querySelector("code");
    try {
      await navigator.clipboard.writeText(code.textContent.trimEnd());
      button.textContent = "Copied";
      setTimeout(() => (button.textContent = "Copy"), 2000);
    } catch {
      getSelection().selectAllChildren(code); // refused: one Ctrl+C away
    }
  });
  block.append(button);
}

if (globalThis.document) {
  const form = document.querySelector("form.search");
  if (form) wire(form);
  if (navigator.clipboard) document.querySelectorAll(".code").forEach(copyable);
  // On a narrow screen the open list lies over the text: it opens at the page that is being read,
  // and closes when a line of it was chosen.
  const list = document.querySelector(".toc");
  const narrow = () => !matchMedia("(min-width: 60rem)").matches;
  list?.addEventListener("toggle", () => {
    if (list.open && narrow()) list.scrollTop = (list.querySelector("[aria-current]")?.offsetTop ?? 0) - 48;
  });
  list?.addEventListener("click", (event) => {
    if (event.target.closest("a") && narrow()) list.open = false;
  });
}
