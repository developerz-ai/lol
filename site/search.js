// The search of the guide and the design docs. The index (search.json, written by build.ts) is
// fetched when the field is first used, so a page that is only read never pays for it.

const words = (query) => query.toLowerCase().split(/\s+/).filter(Boolean);

// The sections that hold every word of the query: the words in a heading first, then the whole
// phrase in the text, then the rest, each in the order of the index (guide before design docs).
export function search(records, query, limit = 12) {
  const all = words(query);
  if (all.length === 0) return [];
  const phrase = all.join(" ");
  const ranked = [];
  for (const record of records) {
    const heading = record.heading.toLowerCase();
    const text = record.text.toLowerCase();
    const where = `${record.title.toLowerCase()} ${heading} ${text}`;
    if (!all.every((word) => where.includes(word))) continue;
    const rank = all.every((word) => heading.includes(word)) ? 0 : text.includes(phrase) ? 1 : 2;
    ranked.push({ record, rank });
  }
  return ranked.sort((a, b) => a.rank - b.rank).slice(0, limit).map(({ record }) => record);
}

// The part of the text around the first word it holds.
function excerpt(text, query, width = 110) {
  const lower = text.toLowerCase();
  const all = words(query);
  const phrase = lower.indexOf(all.join(" "));
  const at = phrase >= 0 ? phrase : Math.max(0, ...all.slice(0, 1).map((word) => lower.indexOf(word)));
  const from = at < width / 3 ? 0 : text.lastIndexOf(" ", at - width / 4) + 1;
  return (from > 0 ? "… " : "") + text.slice(from, from + width) + (from + width < text.length ? " …" : "");
}

function wire(form) {
  const field = form.querySelector("input");
  const list = form.querySelector("ol");
  const count = form.querySelector("[role=status]");
  const root = new URL(form.dataset.root, location.href);
  let index;
  const show = async () => {
    index ??= fetch(new URL("search.json", root)).then((r) => {
      if (!r.ok) throw new Error(`HTTP ${r.status}`);
      return r.json();
    });
    let records;
    try {
      records = await index;
    } catch (error) {
      index = undefined; // the next key tries again
      count.textContent = `The search index did not load (${error.message}).`;
      return;
    }
    const query = field.value.trim();
    const hits = search(records, query);
    form.classList.toggle("open", query !== "");
    count.textContent = query === "" ? "" : hits.length === 0 ? `Nothing found for “${query}”.` : "";
    list.replaceChildren(
      ...hits.map((hit) => {
        const link = document.createElement("a");
        link.href = new URL(`${hit.page}#${hit.id}`, root).href;
        const name = document.createElement("strong");
        name.textContent = hit.heading === hit.title ? hit.title : `${hit.title} › ${hit.heading}`;
        const text = document.createElement("span");
        text.textContent = excerpt(hit.text, query);
        link.append(name, text);
        const item = document.createElement("li");
        item.append(link);
        return item;
      }),
    );
  };
  form.hidden = false;
  const clear = () => {
    field.value = "";
    void show();
  };
  field.addEventListener("input", show);
  addEventListener("hashchange", clear); // a hit on this page was chosen
  form.addEventListener("submit", async (event) => {
    event.preventDefault();
    await show();
    list.querySelector("a")?.click();
  });
  addEventListener("keydown", (event) => {
    if (event.key === "Escape" && form.contains(document.activeElement)) {
      field.focus();
      clear();
    } else if (event.key === "/" && !event.ctrlKey && !event.metaKey && !event.altKey && !document.activeElement?.matches("input, textarea")) {
      event.preventDefault();
      field.focus();
    }
  });
}

if (globalThis.document) {
  const form = document.querySelector("form.search");
  if (form) wire(form);
}
