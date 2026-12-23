// The page of measurements: bench/history.json (one bench run per release) beside bench/budgets.json,
// as inline SVG charts and a table. Nothing here is typed in: a number without a run is not shown.
import { esc } from "./html";

export type Budgets = Record<string, { budget: number }>;
export type Run = { release: string; date: string; machine: string; source: string; metrics: Record<string, number> };

// `joined`: which neighbours a line may join. GitHub gives each run another processor, so two times
// are two points; memory compares on one machine; the size of the file is the same on every one.
type Metric = { key: string; unit: string; short: string; what: string; joined: "never" | "machine" | "always" };
export const METRICS: Metric[] = [
  { key: "startup_ms", unit: "ms", short: "Start", what: "<code>lol -v</code>, from start to exit", joined: "never" },
  { key: "first_token_ms", unit: "ms", short: "First token", what: "from start to the first streamed text, from a local test server", joined: "never" },
  { key: "idle_rss_mb", unit: "MiB", short: "Memory, idle", what: "memory, waiting for you", joined: "machine" },
  { key: "stream_rss_mb", unit: "MiB", short: "Memory, six agents", what: "memory, six agents streaming, with the programs lol starts", joined: "machine" },
  { key: "binary_mb", unit: "MiB", short: "Size", what: "the one file to install", joined: "always" },
];

export function readHistory(json: string, budgets: Budgets): Run[] {
  const runs = JSON.parse(json) as Run[];
  if (runs.length === 0) throw new Error("bench/history.json: no run in it");
  for (const [i, run] of runs.entries()) {
    const wrong = (why: string) => new Error(`bench/history.json: ${run.release}: ${why}`);
    if (!/^https:\/\//.test(run.source)) throw wrong("source is no https address");
    if (!/^\d{4}-\d\d-\d\d$/.test(run.date)) throw wrong(`date is not YYYY-MM-DD: ${run.date}`);
    if (!run.machine) throw wrong("machine is missing");
    if (i > 0 && run.date < (runs[i - 1] as Run).date) throw wrong("older than the run before it");
    for (const [key, value] of Object.entries(run.metrics)) {
      if (!budgets[key]) throw wrong(`${key} has no budget`);
      if (!(value > 0)) throw wrong(`${key} is no number above 0`);
    }
  }
  return runs;
}

const limitOf = (metric: Metric, budgets: Budgets) => budgets[metric.key]?.budget as number;
const MISSED = ' <strong class="over">missed</strong>';

// The newest run beside the budgets, a missed one as visibly as the others.
export function latestRows(runs: Run[], budgets: Budgets): string {
  const { metrics } = runs.at(-1) as Run;
  return METRICS.filter(({ key }) => key in metrics)
    .map((metric) => {
      const [value, limit] = [metrics[metric.key] as number, limitOf(metric, budgets)];
      return `<tr><th scope="row">${metric.what}</th><td>${value.toFixed(1)} ${metric.unit}</td><td>${limit} ${metric.unit}${value > limit ? MISSED : ""}</td></tr>`;
    })
    .join("\n");
}

export function ticks(top: number): number[] {
  const power = 10 ** Math.floor(Math.log10(top / 5));
  const step = ([1, 2, 5, 10].find((n) => n * power * 5 >= top) as number) * power;
  return Array.from({ length: Math.floor(top / step) + 1 }, (_, i) => i * step);
}

const [WIDTH, HEIGHT, LEFT, RIGHT, TOP, BOTTOM] = [340, 190, 26, 10, 26, 24];
const num = (n: number) => String(Number(n.toFixed(1)));

// One metric over the releases, on one scale from 0. Pointing at a release shows its number at the
// top right, where the newest one stands otherwise. Three points at least: fewer are no course.
export function chart(metric: Metric, runs: Run[], budgets: Budgets): string {
  const shown = runs.filter(({ metrics }) => metric.key in metrics);
  if (shown.length < 3) return "";
  const limit = limitOf(metric, budgets);
  const value = (run: Run) => run.metrics[metric.key] as number;
  const top = Math.max(limit, ...shown.map(value)) * 1.12;
  const slot = (WIDTH - LEFT - RIGHT) / shown.length;
  const x = (i: number) => LEFT + slot * (i + 0.5);
  const y = (v: number) => HEIGHT - BOTTOM - ((HEIGHT - BOTTOM - TOP) * v) / top;
  const joins = (i: number) => i > 0 && (metric.joined === "always" || (metric.joined === "machine" && shown[i]?.machine === shown[i - 1]?.machine));
  const line = shown.map((run, i) => `${joins(i) ? "L" : "M"}${num(x(i))} ${num(y(value(run)))}`).join("");
  // The budget's number stands on its line: a step that would run through it is left out.
  const grid = ticks(top).filter((t) => t <= limit || y(limit) - y(t) > 16).map((t) => `<path class="grid" d="M${LEFT} ${num(y(t))}H${WIDTH - RIGHT}"/><text class="tick" x="${LEFT - 6}" y="${num(y(t) + 3.5)}">${t}</text>`);
  const read = (run: Run) => `<text class="read" x="${WIDTH - RIGHT}" y="13"><tspan class="dim">${esc(run.release)}, ${run.date} </tspan>${value(run).toFixed(1)} ${metric.unit}</text>`;
  const points = shown.map((run, i) => `<g class="point"><rect x="${num(LEFT + slot * i)}" y="${TOP}" width="${num(slot)}" height="${HEIGHT - TOP}"/><path class="cross" d="M${num(x(i))} ${TOP}V${HEIGHT - BOTTOM}"/><circle cx="${num(x(i))}" cy="${num(y(value(run)))}" r="4.5"/>${read(run)}</g>`);
  const [first, last] = [shown[0] as Run, shown.at(-1) as Run];
  const says = `${metric.short}: ${value(first).toFixed(1)} ${metric.unit} in ${first.release}, ${value(last).toFixed(1)} ${metric.unit} in ${last.release}, budget ${limit} ${metric.unit}. Every number is in the table.`;
  return `<figure><figcaption><strong>${metric.short}</strong> ${metric.what}</figcaption>
<svg viewBox="0 0 ${WIDTH} ${HEIGHT}" role="img" aria-label="${esc(says)}">${grid.join("")}
<path class="budget" d="M${LEFT} ${num(y(limit))}H${WIDTH - RIGHT}"/><text class="limit" x="${WIDTH - RIGHT}" y="${num(y(limit) - 5)}">budget ${limit} ${metric.unit}</text>
${metric.joined === "never" ? "" : `<path class="line" d="${line}"/>`}<g class="now">${read(last)}</g>
${points.join("\n")}
<text class="from" x="${LEFT}" y="${HEIGHT - 6}">${esc(first.release)}</text><text class="to" x="${WIDTH - RIGHT}" y="${HEIGHT - 6}">${esc(last.release)}</text></svg></figure>`;
}

export function measuredPage(runs: Run[], budgets: Budgets): string {
  const charts = METRICS.map((metric) => chart(metric, runs, budgets)).filter(Boolean);
  const head = METRICS.map(({ short, unit }) => `<th scope="col">${short}, ${unit}</th>`).join("");
  const cell = (run: Run, metric: Metric) => {
    const value = run.metrics[metric.key];
    return `<td>${value === undefined ? "not measured" : `${value.toFixed(1)}${value > limitOf(metric, budgets) ? MISSED : ""}`}</td>`;
  };
  const row = (run: Run) => `<tr><th scope="row"><a href="${esc(run.source)}">${esc(run.release)}</a></th><td><time>${run.date}</time></td>${METRICS.map((m) => cell(run, m)).join("")}<td>${esc(run.machine)}</td></tr>`;
  return `<h1>Measured</h1>
<p class="lead">What lol takes from your machine, release by release. Each number is from the release's own workflow run, on the binary people installed. A name in the table links to its run.</p>
${charts.length > 0 ? `<div class="charts">\n${charts.join("\n")}\n</div>\n<p class="muted">Times are points without a line: GitHub gives each run another processor, so read them against the budget, not against each other.</p>` : ""}
<h2 id="numbers">Every number</h2>
<div class="wide runs" tabindex="0"><table>
<thead><tr><th scope="col">Release</th><th scope="col">Date</th>${head}<th scope="col">Machine</th></tr></thead>
<tbody>
<tr><th scope="row">Budget</th><td></td>${METRICS.map((m) => `<td>${limitOf(m, budgets)}</td>`).join("")}<td></td></tr>
${runs.toReversed().map(row).join("\n")}
</tbody>
</table></div>`;
}
