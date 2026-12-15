// The machine-wide queue for heavy work (builds, test suites, gates) on a shared box. `heavy` is
// the box's tool, not lol's: on PATH it queues the command; nested inside a held slot, in CI, or
// absent, the command runs as is.

export type Env = Readonly<Record<string, string | undefined>>;

/** argv, queued through `heavy` when this box has it and we are not already inside a slot. */
export function heavyWrap(
  argv: readonly string[],
  env: Env = process.env,
  which: (tool: string) => string | null = (tool) => Bun.which(tool),
): readonly string[] {
  if (env['GITHUB_ACTIONS'] !== undefined) return argv; // a CI runner is the job's own box
  if (env['ULTIMATE_HEAVY_HOLD'] !== undefined) return argv; // already holding a slot
  if (which('heavy') === null) return argv;
  return ['heavy', ...argv];
}
