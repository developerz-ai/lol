// The recorded run as pictures that move by themselves, for the README: GitHub shows an SVG with
// CSS animation in an <img>, and nothing with a script or a font of its own.
// Usage: bun site/demo-svg.ts     writes docs/assets/demo.svg and demo-narrow.svg from site/run.json
//
// The transcript is drawn once; over it moves a film, one frame after the other, each covering what
// has not happened yet with the live rows of its moment, and both scroll as a terminal does. How it
// ended is what is drawn where nothing moves: a viewer that does not animate, or a reader who asked
// for less motion, sees that.

import { mkdirSync, readFileSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { esc } from "./html";
import { bare, type Frame, pace, pieces, type Recording, type Screen } from "./run";

const ASSETS = join(import.meta.dir, "../docs/assets");
export const DEMOS: { file: string; screen: "wide" | "narrow" }[] = [
  { file: join(ASSETS, "demo.svg"), screen: "wide" },
  { file: join(ASSETS, "demo-narrow.svg"), screen: "narrow" },
];

const TITLE = "lol in a terminal: one line asks for discount codes, two workers build them, a pull request is merged, and a report says what was done.";
const [CELL, ROW, PAD] = [8.4, 20, 18]; // a column, a row and the edge, in px at a 14 px font
const VIEW = 24; // rows the terminal shows: a README has its install line under it
const LAP = 6; // a frame reaches this far over both sides of what it covers, or a hair of it shows
const HOLD = 10_000; // ms the last screen stays: it is the one to read
const num = (n: number) => String(Number(n.toFixed(2)));

// A row drawn at y 0. Each piece starts at its own column and is as wide as its columns, so the
// table stays straight in whatever monospace font the reader has.
function rowSvg(row: string, cols: number): string {
  if (/^─+$/.test(bare(row))) return `<path class="rule" d="M0 10h${num(cols * CELL)}"/>`;
  let col = 0;
  let out = "";
  for (const { text, look } of pieces(row)) {
    for (const { 0: word, index } of text.matchAll(/\S+(?: \S+)*/g)) {
      const at = col + Bun.stringWidth(text.slice(0, index));
      out += `<text${look ? ` class="${look}"` : ""} x="${num(at * CELL)}" y="14.5" textLength="${num(Bun.stringWidth(word) * CELL)}">${esc(word)}</text>`;
    }
    col += Bun.stringWidth(text);
  }
  return out;
}

export function demoSvg(screen: Screen, title = TITLE, view = VIEW): string {
  const { cols, rows, lines, frames } = screen;
  const [width, height] = [Math.ceil(cols * CELL), view * ROW];
  const delays = pace(screen, 650, 45);
  delays[delays.length - 1] = HOLD;
  const total = delays.reduce((a, b) => a + b, 0);
  const above = ([, shown, ...now]: Frame) => Math.max(0, shown + now.length - view); // rows scrolled out
  const end = above(frames.at(-1) as Frame);
  const live = new Set(frames.flatMap(([, , ...now]) => now));
  const defs = [...live].map((n) => `<g id="r${n}">${rowSvg(rows[n] as string, cols)}</g>`);
  const said = lines.slice(0, frames.at(-1)?.[1]).map((n, i) => `<g transform="translate(0 ${(i - end) * ROW})">${rowSvg(rows[n] as string, cols)}</g>`);
  let past = 0;
  const steps: string[] = [];
  const film = frames.map((frame, i) => {
    const [, shown, ...now] = frame;
    const aside = i === frames.length - 1 ? 0 : (i + 1) * (width + 2 * LAP);
    steps.push(`${num((past / total) * 100)}%{transform:translate(${aside}px,${(end - above(frame)) * ROW}px)}`);
    past += delays[i] as number;
    return `<g transform="translate(${-aside} ${(shown - end) * ROW})"><use href="#c"/>${now.map((n, k) => `<use href="#r${n}" y="${k * ROW}"/>`).join("")}</g>`;
  });
  const [w, h] = [width + 2 * PAD, height + 2 * PAD];
  return `<svg xmlns="http://www.w3.org/2000/svg" width="${w}" height="${h}" viewBox="0 0 ${w} ${h}" role="img"><title>${esc(title)}</title>
<style>text{font:14px ui-monospace,"SF Mono",Menlo,Consolas,"DejaVu Sans Mono","Liberation Mono",monospace;fill:#ececf1}.b{font-weight:700}.d{fill:#a3a3b0}.red{fill:#ff948b}.green{fill:#7fd88f}.yellow{fill:#f0cf65}.blue{fill:#93b4ff}.magenta{fill:#e39bee}.cyan{fill:#74d0dd}.rule{stroke:#a3a3b0}
.film,.said{animation:film ${num(total / 1000)}s step-end infinite}.said{animation-name:said}
@keyframes film{${steps.join("")}}
@keyframes said{${steps.map((s) => s.replace(/\(\d+px,/, "(0,")).filter((s, i, all) => i === 0 || s.split("%")[1] !== all[i - 1]?.split("%")[1]).join("")}}
@media (prefers-reduced-motion:reduce){.film,.said{animation:none}}</style>
<defs><path id="c" fill="#131317" d="M-${LAP} 0h${width + 2 * LAP}v${lines.length * ROW}H-${LAP}z"/>
${defs.join("\n")}</defs>
<rect x=".5" y=".5" width="${w - 1}" height="${h - 1}" rx="8" fill="#131317" stroke="#77778a" stroke-opacity=".5"/>
<svg x="${PAD - LAP / 2}" y="${PAD}" width="${width + LAP}" height="${height}" viewBox="${-LAP / 2} 0 ${width + LAP} ${height}">
<g class="said">
${said.join("\n")}
</g><g class="film">
${film.join("\n")}
</g></svg></svg>
`;
}

export function writeDemos(run: Recording): void {
  mkdirSync(ASSETS, { recursive: true });
  for (const { file, screen } of DEMOS) {
    const svg = demoSvg(run[screen]);
    writeFileSync(file, svg);
    console.log(`site: ${(svg.length / 1024).toFixed(0)} KB → ${file}`);
  }
}

if (import.meta.main) writeDemos(JSON.parse(readFileSync(join(import.meta.dir, "run.json"), "utf8")));
