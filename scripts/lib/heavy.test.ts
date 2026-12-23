import { afterAll, describe, expect, test } from 'bun:test';
import { existsSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import type { ScriptExit } from './exit';
import { heavyWrap, holders, type SlotOptions, takeSlot } from './heavy';

const argv = ['cmake', '--build', '--preset', 'debug'];
const found = (): string => '/usr/local/bin/heavy';
const missing = (): null => null;

test('inside a held slot, in CI or without heavy: the command runs as is', () => {
  expect(heavyWrap(argv, { ULTIMATE_HEAVY_HOLD: '/x' }, found)).toEqual(argv);
  expect(heavyWrap(argv, { GITHUB_ACTIONS: 'true' }, found)).toEqual(argv);
  expect(heavyWrap(argv, {}, missing)).toEqual(argv);
});

test('on a shared box: queued through heavy', () => {
  expect(heavyWrap(argv, {}, found)).toEqual(['heavy', ...argv]);
});

test('who holds the slot, from each of the two lines heavy says it in', () => {
  const runs = 'bin/check (/r, 4160 MB, 2m1s); bin/test (/q, 1 MB, 3s)';
  const memory = `heavy: x waits for 4160 MB, position 1 of 1; 9 of 12 MB held by ${runs} — leave it running; it starts by itself\n`;
  const cpu = `heavy: x waits for CPU, position 1 of 1: CPU pressure 97% (new runs wait at 80%); running: ${runs} — leave it running\n`;
  for (const log of [memory, cpu]) expect(holders(log)).toBe(runs);
  expect(holders('')).toBeUndefined();
});

describe('takeSlot: one slot for the whole run', () => {
  const dir = mkdtempSync(join(tmpdir(), 'lol-heavy-test-'));
  afterAll(() => rmSync(dir, { recursive: true, force: true }));

  /** A queue: waits for `gate` to exist, runs its command in a slot, then says it was given back. */
  const queue = (name: string, body: string): string => {
    const path = join(dir, name);
    writeFileSync(path, `#!/bin/sh\nshift 2\n${body}\n`, { mode: 0o755 });
    return path;
  };
  const options = (heavy: string, over: Partial<SlotOptions> = {}): SlotOptions => ({
    label: 'bin/test@x',
    env: {},
    logFile: join(dir, `${crypto.randomUUID()}.log`),
    say: () => undefined,
    which: found,
    heavy,
    ...over,
  });

  test('every step inside runs as is until it is given back; giving it back ends the holder', async () => {
    const over = join(dir, 'over');
    const heavy = queue('free', `ULTIMATE_HEAVY_HOLD=/ledger/7 "$@"; touch '${over}'`);
    const env: Record<string, string | undefined> = {};
    const slot = await takeSlot(options(heavy, { env }));
    expect(env['ULTIMATE_HEAVY_HOLD']).toBe('/ledger/7');
    expect(heavyWrap(argv, env, found)).toEqual(argv);
    expect(existsSync(over)).toBe(false);
    slot?.[Symbol.dispose]();
    expect(heavyWrap(argv, env, found)).toEqual(['heavy', ...argv]);
    while (!existsSync(over)) await Bun.sleep(1);
  });

  test('nothing to queue for: no slot, nothing started', async () => {
    const heavy = join(dir, 'no-such-program');
    expect(await takeSlot(options(heavy, { env: { GITHUB_ACTIONS: 'true' } }))).toBeUndefined();
    expect(await takeSlot(options(heavy, { which: missing }))).toBeUndefined();
  });

  test('a wait is said once: who holds the slot, else the file, and a silent queue too', async () => {
    const holds = 'bin/check (/r, 1 MB, 2m1s)';
    for (const [line, sayAfterMs] of [
      [`x waits for CPU; running: ${holds} — leave it running`, 200],
      ['position 3 of 9', 200],
      ['', 1],
    ] as const) {
      const gate = join(dir, crypto.randomUUID());
      const speak = line === '' ? '' : `echo '${line}' >&2\n`;
      const heavy = queue('busy', `${speak}while [ ! -e '${gate}' ]; do sleep 0.01; done\n"$@"`);
      const said: string[] = [];
      const o = options(heavy, { say: (t) => said.push(t), sayAfterMs });
      const slot = takeSlot(o);
      while (said.length === 0) await Bun.sleep(1);
      writeFileSync(gate, '');
      (await slot)?.[Symbol.dispose]();
      const named = line.includes(holds);
      expect(said).toEqual([
        `waiting for a heavy slot${named ? `, held by ${holds}` : ` (${o.logFile} says for whom)`}`,
      ]);
    }
  });

  test('a queue that gives none is not run around: its reason, 75 passed through', async () => {
    const heavy = queue('expired', "echo 'waited too long' >&2; exit 75");
    const error = (await takeSlot(options(heavy)).catch((e: unknown) => e)) as ScriptExit;
    expect(error.code).toBe(75);
    expect(error.message).toContain('waited too long');
  });

  test('Ctrl-C leaves the queue', async () => {
    const heavy = queue('never', 'exec sleep 60');
    const stop = new AbortController();
    const waiting = takeSlot(options(heavy, { signal: stop.signal })).catch((e: unknown) => e);
    stop.abort();
    expect(((await waiting) as ScriptExit).code).toBe(130);
  });
});
