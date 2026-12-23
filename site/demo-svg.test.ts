import { describe, expect, test } from "bun:test";
import { existsSync, readFileSync } from "node:fs";
import { DEMOS, demoSvg } from "./demo-svg";
import type { Recording, Screen } from "./run";
import recording from "./run.json";

const run = recording as Recording;
const rule = "\x1b[2m──────────\x1b[0m";
// "❯ fix", then "done" under it; the live rows are a rule and a status.
const small: Screen = { cols: 10, rows: ["❯ fix", "\x1b[32m✓\x1b[39m a <b  c", rule, " 1s", " 2s"], lines: [0, 1, 2, 4], frames: [[0, 0, 2, 3], [100, 1, 2, 3], [200, 2, 2, 4]] };

// What the picture shows at a moment: every row of the transcript and of that frame that is in view.
// `step` is the keyframe in force; without one, the picture as a viewer that does not animate has it.
function shows(svg: string, step?: number): string[] {
  const at = (name: string, percent: number) =>
    [...(svg.match(new RegExp(`@keyframes ${name}\\{(.*)\\}`))?.[1] ?? "").matchAll(/([\d.]+)%\{transform:translate\((\d+)(?:px)?,(\d+)px\)\}/g)].findLast((m) => Number(m[1]) <= percent)?.slice(2).map(Number) as [number, number];
  const percent = step === undefined ? 0 : Number([...svg.matchAll(/([\d.]+)%\{/g)][step]?.[1]);
  const [x, y] = step === undefined ? [0, 0] : at("film", percent);
  const down = step === undefined ? 0 : at("said", percent)[1];
  const words = (row: string) => [...row.matchAll(/>([^<]+)<\/text>/g)].map((m) => m[1]).join("|");
  const row = Object.fromEntries([...svg.matchAll(/<g id="r(\d+)">(.*)<\/g>/g)].map((m) => [m[1], words(m[2] as string)]));
  const [said = "", film = ""] = (svg.split('<g class="said">')[1] ?? "").split('<g class="film">');
  const screen: string[] = [];
  const put = (top: number, text: string) => {
    if (top >= 0 && top < Number(svg.match(/height="(\d+)" viewBox="-3/)?.[1])) screen[top / 20] = text;
  };
  for (const m of said.matchAll(/translate\(0 (-?\d+)\)">(.*)<\/g>/g)) put(Number(m[1]) + down, words(m[2] as string));
  const frame = [...film.matchAll(/translate\((-?\d+) (-?\d+)\)"><use href="#c"\/>(.*)<\/g>/g)].find((m) => Number(m[1]) + x === 0) as RegExpMatchArray;
  const top = Number(frame[2]) + y;
  screen.length = Math.min(screen.length, Math.max(0, top / 20)); // the frame covers what is under it
  for (const m of (frame[3] as string).matchAll(/#r(\d+)" y="(\d+)"/g)) put(top + Number(m[2]), row[m[1] as string] as string);
  return Array.from(screen, (text) => text ?? "");
}

describe("the animated terminal", () => {
  const svg = demoSvg(small, "a <title>", 4);
  test("each frame covers what has not happened yet with its live rows", () => {
    expect([0, 1, 2].map((i) => shows(svg, i))).toEqual([["", "1s"], ["❯ fix", "", "1s"], ["❯ fix", "✓|a &lt;b|c", "", "2s"]]);
  });
  test("more rows than the terminal has scroll out at the top", () => {
    const low = demoSvg(small, "", 3);
    expect([0, 1, 2].map((i) => shows(low, i))).toEqual([["", "1s"], ["❯ fix", "", "1s"], ["✓|a &lt;b|c", "", "2s"]]);
  });
  test("where nothing moves, the end stands, and less motion means none", () => {
    expect(shows(svg)).toEqual(shows(svg, 2));
    expect(shows(demoSvg(small, "", 3))).toEqual(shows(demoSvg(small, "", 3), 2));
    expect(svg).toContain("@media (prefers-reduced-motion:reduce){.film,.said{animation:none}}");
  });
  test("text keeps its colour and its column, and is escaped", () => {
    expect(svg).toContain("<title>a &lt;title&gt;</title>");
    expect(svg).toMatch(/<text class="green"[^>]*>✓<\/text>/);
    expect(svg).toMatch(/<text x="16\.8"[^>]*>a &lt;b<\/text>/); // the third column
    expect(svg).toMatch(/<text x="67\.2"[^>]*>c<\/text>/); // two spaces are a gap, not text
    expect(svg).not.toContain("───");
  });
});

for (const { file, screen } of DEMOS) {
  describe(file, () => {
    const committed = existsSync(file) ? readFileSync(file, "utf8") : "";
    test("is site/run.json as it is now (run: bun site/demo-svg.ts)", () => {
      expect(committed === demoSvg(run[screen])).toBe(true);
      const other = { ...run[screen], frames: run[screen].frames.slice(1) };
      expect(committed === demoSvg(other)).toBe(false);
    });
    test("is small, loops in 20 to 30 s and holds its end for 8 s or more", () => {
      expect(committed.length).toBeLessThan(150 * 1024);
      const seconds = Number(committed.match(/animation:film ([\d.]+)s step-end infinite/)?.[1]);
      expect(seconds).toBeGreaterThan(20);
      expect(seconds).toBeLessThan(30);
      const film = committed.match(/@keyframes film\{(.*)\}/)?.[1] ?? "";
      const last = Number([...film.matchAll(/([\d.]+)%\{/g)].at(-1)?.[1]);
      expect(seconds * (1 - last / 100)).toBeGreaterThan(8);
    });
    test("ends with the merge, the report and what lol measured", () => {
      const end = shows(committed).join("\n");
      for (const text of ["#12 · discount codes · merged", "judge: met", "done · ", "verified", "#12 merged"]) expect(end).toContain(text);
      expect(shows(committed)).toHaveLength(24);
    });
    test("loads and runs nothing, as GitHub shows it: one XML picture", () => {
      expect(committed).not.toMatch(/<(?:script|image|foreignObject|a)\b|@import|@font-face|url\(|\son\w+=/);
      // The report shows the pull request's address: as text, in no tag.
      const tags = (committed.match(/<[^>]*>/g) ?? []).join("");
      expect(tags.replace('xmlns="http://www.w3.org/2000/svg"', "")).not.toContain("://");
      let open = 0;
      for (const [, end, self] of committed.matchAll(/<(\/?)[a-z]\w*(?:\s[\w:-]+="[^"<]*")*(\/?)>/g)) open += end ? -1 : self ? 0 : 1;
      expect(open).toBe(0);
    });
  });
}
