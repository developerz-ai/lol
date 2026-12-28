// The recorded run on the landing page: samples of a terminal (site/record.ts) cut into frames,
// and the frames as HTML. The page holds the whole last screen as text; the player only hides
// what has not happened yet and shows the live rows of the moment over it.

import { esc } from "./html";

// One look at the terminal: every row of it, with its colours as SGR codes, `at` ms after the start.
export type Sample = { at: number; rows: string[] };
// `rows` holds each different row once, the rest are indexes into it. A frame is what the terminal
// showed from `at` on: the first `shown` of `lines` (the last screen), then its live rows.
export type Frame = [at: number, shown: number, ...live: number[]];
export type Screen = { cols: number; rows: string[]; lines: number[]; frames: Frame[] };
export type Recording = { version: string; date: string; wide: Screen; narrow: Screen };

export const bare = (row: string) => row.replace(/\x1b\[[\d;]*m/g, "").trimEnd();

// The rows a sample adds to the transcript and those lol redraws: its prompt stands between two
// rules, the last two on the screen. Null while lol has not drawn it.
function split(rows: string[], ask: string): { said: string[]; live: string[] } | null {
  const rules = rows.flatMap((row, i) => (/^─+$/.test(bare(row)) ? [i] : []));
  const top = rules.at(-2);
  if (top === undefined) return null;
  const from = rows.findIndex((row, i) => i < top && bare(row).startsWith(`❯ ${ask.slice(0, 12)}`));
  const live = rows.slice(top);
  while (live.length > 0 && bare(live.at(-1) as string) === "") live.pop();
  return { said: from < 0 ? [] : rows.slice(from, top), live };
}

// A row without what moves by itself: the numbers (tokens), lol's spinner, and its clocks, one that
// comes or goes from seconds to minutes too, with the room it takes.
const still = (row: string) =>
  bare(row)
    .replace(/[\d.]+/g, "0")
    .replace(/[⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏]/gu, "⠋")
    .replace(/\b0(?:h0m|m0s|[hm])(?=\s|$)/g, "0s")
    .replace(/ · 0s(?=\s|$)/g, "")
    .replace(/ {2,}/g, " ");
const TICK = 3000; // ms: where only that moved it is a frame this often, or most of the page is clocks

// ms: at work one frame at most this often where only the live rows changed. A busy machine is seen
// between two rows of one change, and the page would grow with every such look.
const BLINK = 250;

export function cut(all: Sample[], ask: string, cols: number): Screen {
  let kept: Sample | undefined;
  const samples = all.filter((s) => {
    const ticks = kept && s.rows.map(still).join("\n") === kept.rows.map(still).join("\n");
    if (ticks && s !== all.at(-1) && s.at - (kept as Sample).at < TICK) return false;
    kept = s;
    return true;
  });
  const table = new Map<string, number>();
  const id = (row: string) => {
    if (!table.has(row)) table.set(row, table.size);
    return table.get(row) as number;
  };
  const seen = samples.flatMap((s) => {
    const parts = split(s.rows, ask);
    return parts ? [{ at: s.at, said: parts.said.map(id), live: parts.live.map(id) }] : [];
  });
  const last = seen.at(-1);
  if (!last || last.said.length === 0) throw new Error("the recording never shows the task");
  const lines = [...last.said, ...last.live];
  const frames: Frame[] = [];
  for (const { at, said, live } of seen) {
    let shown = 0;
    while (shown < said.length && said[shown] === lines[shown]) shown++;
    const now = [shown, ...said.slice(shown), ...live]; // a line still being written is live
    const before = frames.at(-1);
    if (now.join() === before?.slice(1).join()) continue;
    const blink = before && said.length > 0 && before[1] === shown && at - before[0] < BLINK;
    if (blink) frames[frames.length - 1] = [before[0], ...now] as Frame;
    else frames.push([at, ...now] as Frame);
  }
  const every = [...table.keys()];
  const used = [...new Set([...lines, ...frames.flatMap((f) => f.slice(2))])];
  const at = new Map(used.map((old, i) => [old, i]));
  const moved = (ids: number[]) => ids.map((i) => at.get(i) as number);
  return {
    cols,
    rows: used.map((i) => every[i] as string),
    lines: moved(lines),
    frames: frames.map(([when, shown, ...live]) => [when, shown, ...moved(live)] as Frame),
  };
}

const COLOURS = ["", "red", "green", "yellow", "blue", "magenta", "cyan"];

// The pieces of a row with SGR codes, each with its look as classes: bold (b), dim (d) and the
// terminal's own colours.
export function pieces(row: string): { text: string; look: string }[] {
  let bold = false;
  let dim = false;
  let colour = "";
  const out: { text: string; look: string }[] = [];
  for (const [, codes, text] of row.trimEnd().matchAll(/(?:\x1b\[([\d;]*)m)|([^\x1b]+)/g)) {
    if (text !== undefined) {
      out.push({ text, look: [bold ? "b" : "", dim ? "d" : "", colour].filter(Boolean).join(" ") });
      continue;
    }
    for (const code of (codes || "0").split(";").map(Number)) {
      if (code === 0) [bold, dim, colour] = [false, false, ""];
      else if (code === 1) bold = true;
      else if (code === 2) dim = true;
      else if (code === 22) [bold, dim] = [false, false];
      else if (code === 39) colour = "";
      else if ((code >= 31 && code <= 36) || (code >= 91 && code <= 96)) colour = COLOURS[code % 10] as string;
      else if (code === 90) dim = true;
    }
  }
  return out;
}

export const rowHtml = (row: string) =>
  pieces(row)
    .map(({ text, look }) => (look ? `<span class="${look}">${esc(text)}</span>` : esc(text)))
    .join("");

// The last screen, with what the user types and what the guide says to read marked, to the end of
// a line that wraps (its rows are indented under the first).
function lastScreen({ rows, lines }: Screen): string {
  let mark = false;
  const out = lines.map((n, i) => {
    const row = rows[n] as string;
    const text = bare(row);
    mark = i === 0 || /^ *(?:Assumed:|Deferred:|verified )/.test(text) || (mark && /^ {8}/.test(text));
    const html = mark ? text.replace(/^( *)(.*)$/, (_, indent: string, rest: string) => `${indent}<mark>${esc(rest)}</mark>`) : rowHtml(row);
    return `<span class="row">${html}\n</span>`;
  });
  return out.join("");
}

// How long each frame stays, in ms: as recorded, but at most `most`, so a minute of work plays in
// a few seconds, and a frame where only numbers move (a clock, tokens) flies by at `least`. A line
// that has just come stays `read`, or it is gone before the eye has found it.
export function pace({ rows, frames }: Screen, most = 260, least = 30, read = least): number[] {
  const words = (f: Frame | undefined) => f && `${f[1]} ${f.slice(2).map((i) => still(rows[i] as string)).join("\n")}`;
  return frames.map((f, i) => {
    const next = frames[i + 1];
    const floor = f[1] > (frames[i - 1]?.[1] ?? 0) ? read : least;
    if (!next) return Math.max(most, floor);
    return words(f) === words(next) ? floor : Math.max(floor, Math.min(most, next[0] - f[0]));
  });
}

export function screenHtml(screen: Screen, name: string): string {
  const delays = pace(screen, 260, 30, 450);
  const frames = screen.frames.map(([, ...rest], i) => [delays[i], ...rest]);
  const live = new Set(screen.frames.flatMap((f) => f.slice(2)));
  const rows = screen.rows.map((row, i) => (live.has(i) ? rowHtml(row) : ""));
  const data = JSON.stringify({ rows, frames }).replaceAll("<", "\\u003c");
  return `<pre class="term ${name}" tabindex="0"><code>${lastScreen(screen)}</code></pre><script type="application/json">${data}</script>`;
}
