import { describe, expect, test } from "bun:test";
import { type Budgets, chart, latestRows, measuredPage, METRICS, readHistory, type Run, ticks } from "./measured";

const budgets: Budgets = Object.fromEntries(METRICS.map(({ key }) => [key, { budget: 10 }]));
const run = (release: string, value: number, over: Partial<Run> = {}): Run => ({
  release, date: "2026-12-19", machine: "a runner", source: `https://github.com/developerz-ai/lol/actions/runs/${release}`, metrics: { startup_ms: value, binary_mb: value, idle_rss_mb: value }, ...over,
});
const metric = (key: string) => METRICS.find((m) => m.key === key) as (typeof METRICS)[number];

describe("bench/history.json", () => {
  const text = (...runs: unknown[]) => JSON.stringify(runs);
  test.each([
    [text(), /no run/],
    [text({ ...run("v1", 1), source: "javascript:alert(1)" }), /v1: source is no https address/],
    [text({ ...run("v1", 1), date: "yesterday" }), /v1: date/],
    [text({ ...run("v1", 1), machine: "" }), /v1: machine/],
    [text({ ...run("v1", 1), metrics: { startup_ms: null } }), /v1: startup_ms is no number above 0/],
    [text({ ...run("v1", 1), metrics: { startup_ms: 0 } }), /v1: startup_ms is no number above 0/],
    [text({ ...run("v1", 1), metrics: { speed: 1 } }), /v1: speed has no budget/],
    [text(run("v2", 1, { date: "2026-12-20" }), run("v1", 1)), /v1: older than the run before it/],
  ])("%s is refused", (json, why) => {
    expect(() => readHistory(json, budgets)).toThrow(why);
  });
  test("a metric that was not measured is left out", () => {
    expect(readHistory(text(run("v1", 1)), budgets)[0]?.metrics.first_token_ms).toBeUndefined();
  });
});

describe("a chart", () => {
  const three = [run("v1", 2), run("v2", 12), run("v3", 4)];
  test("needs three points: with two there is only the table", () => {
    expect(chart(metric("binary_mb"), three.slice(0, 2), budgets)).toBe("");
    const page = measuredPage(three.slice(0, 2), budgets);
    expect(page).not.toContain("<svg");
    expect(page).toContain("<table>");
  });
  test("no point is drawn over the budget's number: it stands above the drawing", () => {
    const svg = chart(metric("binary_mb"), three, budgets);
    const limit = Number(svg.match(/class="limit" x="[\d.]+" y="([\d.]+)"/)?.[1]);
    const top = Math.min(...[...svg.matchAll(/<circle cx="[\d.]+" cy="([\d.]+)" r="([\d.]+)"/g)].map((m) => Number(m[1]) - Number(m[2])));
    expect(limit).toBeLessThan(top);
  });
  test("draws the budget with its number, and a point where the value is", () => {
    const svg = chart(metric("binary_mb"), three, budgets);
    expect(svg).toContain("budget 10 MiB");
    const y = (what: RegExp) => Number(svg.match(what)?.[1]);
    const dots = [...svg.matchAll(/<circle cx="[\d.]+" cy="([\d.]+)"/g)].map((m) => Number(m[1]));
    expect(dots).toHaveLength(3);
    const limit = y(/class="budget" d="M[\d.]+ ([\d.]+)H/);
    expect(dots[1] as number).toBeLessThan(limit); // over the budget is above its line
    expect(dots[0] as number).toBeGreaterThan(dots[2] as number);
    expect(dots[2] as number).toBeGreaterThan(limit);
  });
  test("joins only what can be compared: never two times, memory on one machine, the size always", () => {
    const line = (key: string, runs: Run[]) => chart(metric(key), runs, budgets).match(/class="line" d="([^"]*)"/)?.[1]?.replace(/[^ML]/g, "") ?? "";
    const moved = [run("v1", 2), run("v2", 12), run("v3", 4, { machine: "another" })];
    expect(line("startup_ms", three)).toBe("");
    expect(line("idle_rss_mb", three)).toBe("MLL");
    expect(line("idle_rss_mb", moved)).toBe("MLM");
    expect(line("binary_mb", moved)).toBe("MLL");
  });
  test("its scale starts at 0 and has few round steps", () => {
    expect(ticks(18)).toEqual([0, 5, 10, 15]);
    expect(ticks(80)).toEqual([0, 20, 40, 60, 80]);
    expect(ticks(5)).toEqual([0, 1, 2, 3, 4, 5]);
  });
});

describe("the tables", () => {
  test("every number has its date, its machine and its run, the newest first, and a missed budget says so", () => {
    const page = measuredPage([run("v1", 12), run("v2", 2), run("v3", 3, { machine: "<another>" })], budgets);
    const rows = [...page.matchAll(/<tr><th scope="row"><a href="([^"]*)">([^<]*)<\/a><\/th>(.*?)<\/tr>/g)];
    expect(rows.map((r) => r[2])).toEqual(["v3", "v2", "v1"]);
    expect(rows[0]?.[1]).toBe("https://github.com/developerz-ai/lol/actions/runs/v3");
    expect(rows[0]?.[3]).toContain("2026-12-19");
    expect(rows[0]?.[3]).toContain("<td>not measured</td>");
    expect(rows[2]?.[3]).toContain('12.0 <strong class="over">missed</strong>');
    expect(page).toContain("&lt;another&gt;");
  });
  test("the landing page shows the newest run beside the budgets", () => {
    const html = latestRows([run("v1", 12), run("v2", 4.44)], budgets);
    expect(html).toContain("<td>4.4 ms</td><td>10 ms</td>");
    expect(latestRows([run("v1", 12)], budgets)).toContain('<td>12.0 ms</td><td>10 ms <strong class="over">missed</strong></td>');
  });
});
