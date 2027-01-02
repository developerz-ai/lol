import { describe, expect, test } from "bun:test";
import { cut, pace, type Recording, rowHtml, type Sample, screenHtml } from "./run";
import recording from "./run.json";

const rule = "\x1b[2m──────────\x1b[0m";
const screen = (at: number, said: string[], ...live: string[]): Sample => ({ at, rows: ["lol · banner", ...said, rule, "❯ ", rule, ...live, "", ""] });

describe("cut", () => {
  const samples = [
    { at: 0, rows: ["", ""] }, // before lol drew its prompt
    screen(10, []),
    screen(500, ["❯ fix the tests"], " 1s · 0 tok"),
    screen(600, ["❯ fix the tests"], " 1s · 0 tok"),
    screen(900, ["❯ fix the tests", "Two wor"], " 2s · 9 tok"),
    screen(1500, ["❯ fix the tests", "Two workers", "done · 3s"], " 9 tok"),
  ];
  test("fails when the task never shows", () => {
    expect(() => cut(samples.slice(0, 2), "fix the tests", 10)).toThrow(/never shows the task/);
  });
  test("keeps the last screen from the task on, and one frame per change", () => {
    const { rows, lines, frames } = cut(samples, "fix the tests", 10);
    expect(lines.map((i) => rows[i])).toEqual(["❯ fix the tests", "Two workers", "done · 3s", rule, "❯ ", rule, " 9 tok"]);
    expect(frames.map(([at, shown]) => [at, shown])).toEqual([[10, 0], [500, 1], [900, 1], [1500, 3]]);
    // A line that is still being written is not in the last screen: it is a live row until then.
    expect(frames[2]?.slice(2).map((i) => rows[i])).toEqual(["Two wor", rule, "❯ ", rule, " 2s · 9 tok"]);
  });
});

describe("rowHtml", () => {
  test("keeps bold, dim and colours, and escapes the text", () => {
    expect(rowHtml("  \x1b[32m✓\x1b[39m \x1b[2mbash a <b\x1b[0m & c  ")).toBe('  <span class="green">✓</span> <span class="d">bash a &lt;b</span> &amp; c');
    expect(rowHtml("\x1b[1;91mx\x1b[22my\x1b[0m")).toBe('<span class="b red">x</span><span class="red">y</span>');
  });
});

test("a clock that ticks flies by, a pause is cut short, a change is shown", () => {
  const s = cut([
    screen(0, ["❯ fix"], " 1s"),
    screen(3000, ["❯ fix"], " 4s"),
    screen(4000, ["❯ fix"], " 5s working"),
    screen(9000, ["❯ fix", "done"], " 9s"),
  ], "fix", 10);
  expect(pace(s, 260, 30)).toEqual([30, 260, 260, 260]);
});

test("half a minute of waiting is a second of the film: a still picture is no demo", () => {
  // The terminal is looked at every 60 ms; the run's clock and that of main's row go on, as lol
  // writes them: `59s`, then `1m`, and what a row does has its time from 10 s on.
  const clock = (s: number) => (s < 60 ? `${s}s` : `${Math.floor(s / 60)}m`);
  const waits = Array.from({ length: 500 }, (_, i) => {
    const s = Math.floor((i * 60) / 1000);
    return screen(i * 60, ["❯ fix"], ` ◐ main   ${(s < 10 ? "waiting for main's checks" : `waiting for main's checks · ${s}s`).padEnd(36)} ${clock(40 + s).padStart(4)}`);
  });
  const s = cut([...waits, screen(30_000, ["❯ fix", "done"], " 1m10s")], "fix", 10);
  const film = pace(s, 260, 30, 450);
  expect(film.slice(0, -1).reduce((a, b) => a + b, 0)).toBeLessThan(1100);
  expect(s.frames.length).toBeLessThan(20); // nor does the page grow with it
});

test("a line that has just come stays long enough to be read", () => {
  const s = cut([screen(0, ["❯ fix"], "a"), screen(300, ["❯ fix", "one"], "b"), screen(600, ["❯ fix", "one"], "c"), screen(900, ["❯ fix", "one", "two"], "d")], "fix", 10);
  expect(pace(s, 260, 30, 450)).toEqual([450, 450, 260, 450]);
});

test("a step of the spinner or a clock is a frame every few seconds only", () => {
  const s = cut([
    screen(0, ["❯ fix"], "⠋ 1s"),
    screen(100, ["❯ fix"], "⠙ 1s"),
    screen(1000, ["❯ fix"], "⠹ 2s"),
    screen(3000, ["❯ fix"], "⠼ 4s"),
    screen(3100, ["❯ fix", "done"], "⠴ 4s"),
    screen(3200, ["❯ fix", "done"], "⠴ 5s"), // the last one is what stays
  ], "fix", 10);
  expect(s.frames.map(([at]) => at)).toEqual([0, 3000, 3100]);
  expect(s.rows[s.frames.at(-1)?.at(-1) as number]).toBe("⠴ 5s");
  expect(s.rows.some((row) => /[⠙⠹]/.test(row))).toBe(false); // nor a row of the page
  expect(pace(s, 260, 30)[0]).toBe(30);
});

test("at work, what the live rows say for a blink is no frame, nor a row of the page", () => {
  const s = cut([
    screen(0, [], "❯ f"), // each letter typed is one
    screen(60, [], "❯ fi"),
    screen(120, ["❯ fix"], "one"),
    screen(180, ["❯ fix"], "two"),
    screen(300, ["❯ fix"], "three"),
    screen(420, ["❯ fix"], "four"),
    screen(480, ["❯ fix", "done"], "five"), // a new line always is
  ], "fix", 10);
  expect(s.frames.map(([at, shown, ...live]) => [at, shown, s.rows[live.at(-1) as number]])).toEqual([
    [0, 0, "❯ f"], [60, 0, "❯ fi"], [120, 1, "three"], [420, 1, "four"], [480, 2, "five"],
  ]);
  expect(s.rows).not.toContain("two");
});

describe("the recording on the landing page", () => {
  const { wide, narrow } = recording as Recording;
  for (const [name, s] of Object.entries({ wide, narrow })) {
    const text = s.lines.map((i) => s.rows[i]?.replace(/\x1b\[[\d;]*m/g, "") ?? "").join("\n");
    test(`${name}: from one line to a merged pull request, with proof lol saw itself`, () => {
      expect(text).toStartWith("❯ /goal add discount codes to the checkout\n");
      expect(text).toMatch(/^done · /m);
      // The checks the workers ran for their parts stand before the one of the whole.
      expect(text).toMatch(/^verified.*(?:\n +\S.*)*\n +make test$/m);
      expect(text).toMatch(/^PRs\s+#12 merged/m); // under its name where the screen is narrow
      expect(text).not.toMatch(/✗|\/tmp\/|\/home\//);
    });
    test(`${name}: no row is wider than its terminal, and it plays in under 15 s`, () => {
      for (const line of text.split("\n")) expect(Bun.stringWidth(line)).toBeLessThanOrEqual(s.cols);
      const delays = JSON.parse(screenHtml(s, name).match(/json">(.*)<\/script>/)?.[1] ?? "").frames.map((f: number[]) => f[0]);
      expect(delays.reduce((a: number, b: number) => a + b, 0)).toBeLessThan(15_000);
    });
  }
  test("the page holds the last screen as text, and marks the task and what to read", () => {
    const html = screenHtml(wide, "wide").split("<script")[0] ?? "";
    expect(html).toContain("<mark>❯ /goal add discount codes to the checkout</mark>");
    expect(html).toMatch(/<mark>verified +python3 -m unittest/);
    expect(html).toMatch(/<mark>make test/);
    expect(html).toMatch(/<mark>Assumed:/);
  });
  test("a marked line that wraps is marked to its end, and what follows is not", () => {
    const rows = ["❯ fix", "Assumed:   a code takes a", "           percentage off", "Next:      nothing"];
    const html = screenHtml({ cols: 30, rows, lines: [0, 1, 2, 3], frames: [[0, 4]] }, "narrow");
    expect(html).toContain("<mark>Assumed:   a code takes a</mark>");
    expect(html).toContain("           <mark>percentage off</mark>");
    expect(html).toContain("Next:      nothing\n");
  });
});
