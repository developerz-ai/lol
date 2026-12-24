import { afterAll, describe, expect, test } from 'bun:test';
import { existsSync, mkdirSync, mkdtempSync, readdirSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { run } from './exec';
import type { ScriptExit } from './exit';
import { fakeRunner } from './fake-runner';
import {
  fetchTools,
  PINNED_TOOLS,
  type PinnedTool,
  PLATFORMS,
  pinnedTool,
  platform,
  storedPath,
} from './pinned-tools';

const scratch = mkdtempSync(join(tmpdir(), 'lol-pinned-'));
afterAll(() => rmSync(scratch, { recursive: true, force: true }));
const none = (): null => null;
const caught = async (p: Promise<unknown>): Promise<ScriptExit> =>
  (await p.then(
    () => new Error('nothing was thrown'),
    (e: unknown) => e,
  )) as ScriptExit;

/** An archive with one program in it, and the pin that names it. */
async function release(): Promise<{ tool: PinnedTool; archive: Uint8Array }> {
  const dir = mkdtempSync(join(scratch, 'release-'));
  writeFileSync(join(dir, 'linter'), '#!/bin/sh\necho linter 1.2.3\n', { mode: 0o755 });
  const made = await run(['tar', '-czf', 'a.tar.gz', 'linter'], { cwd: dir });
  if (made.code !== 0) throw new Error(made.stderr);
  const archive = new Uint8Array(await Bun.file(join(dir, 'a.tar.gz')).arrayBuffer());
  const sha256 = new Bun.CryptoHasher('sha256').update(archive).digest('hex');
  const from = { url: 'https://example.com/a.tar.gz', sha256, member: 'linter' };
  return {
    archive,
    tool: {
      version: '1.2.3',
      from: { 'linux-x64': from, 'linux-arm64': from, 'darwin-arm64': from },
    },
  };
}

describe('fetchTools', () => {
  test('an archive that is not the pinned one is refused, and leaves nothing', async () => {
    const { tool } = await release();
    const dir = mkdtempSync(join(scratch, 'store-'));
    const other = async (): Promise<Uint8Array> => new TextEncoder().encode('something else');
    const error = await caught(fetchTools(run, { linter: tool }, dir, other));
    expect(error.code).toBe(1);
    expect(error.message).toContain('linter 1.2.3');
    expect(error.message).toContain('is not the pinned');
    expect(readdirSync(dir)).toEqual([]);
  });

  test('the pinned one is stored under its version, runs, and is not fetched twice', async () => {
    const { tool, archive } = await release();
    const dir = join(scratch, 'store', 'made', 'on', 'demand');
    let fetched = 0;
    const get = async (): Promise<Uint8Array> => {
      fetched += 1;
      return archive;
    };
    await fetchTools(run, { linter: tool }, dir, get);
    await fetchTools(run, { linter: tool }, dir, get);
    expect(fetched).toBe(1);
    expect(readdirSync(dir)).toEqual(['linter-1.2.3']);
    expect((await run([join(dir, 'linter-1.2.3')])).stdout).toBe('linter 1.2.3\n');
  });

  test('a download that fails twice and then answers is enough; three failures are red', async () => {
    const { tool, archive } = await release();
    let left = 2;
    const flaky = async (): Promise<Uint8Array> => {
      if (left-- > 0) throw new Error('connection reset');
      return archive;
    };
    const dir = mkdtempSync(join(scratch, 'store-'));
    await fetchTools(run, { linter: tool }, dir, flaky, 0);
    expect(existsSync(join(dir, 'linter-1.2.3'))).toBe(true);
    left = 3;
    const error = await caught(
      fetchTools(run, { linter: tool }, mkdtempSync(join(scratch, 'store-')), flaky, 0),
    );
    expect(error.message).toContain('connection reset');
  });
});

describe('pinnedTool', () => {
  const env = { LOL_TOOLS: join(scratch, 'none') };

  test('no such tool here: refused (75), and the line that installs it', async () => {
    const error = await caught(
      pinnedTool(fakeRunner(() => ({})).run, 'bin/check', 'actionlint', { env, which: none }),
    );
    expect(error.code).toBe(75);
    expect(error.message).toBe(
      `bin/check: actionlint ${PINNED_TOOLS.actionlint.version} is what CI grades with (none on PATH): bin/setup`,
    );
  });

  test('another version on PATH is refused; the pinned version there is used', async () => {
    const which = (): string => '/usr/bin/zizmor';
    const says = (text: string) => fakeRunner(() => ({ stdout: text })).run;
    const error = await caught(
      pinnedTool(says('zizmor 1.0.0\n'), 'bin/check', 'zizmor', { env, which }),
    );
    expect(error.message).toContain('(another version on PATH)');
    const { version } = PINNED_TOOLS.zizmor;
    expect(
      await pinnedTool(says(`zizmor ${version}\n`), 'bin/check', 'zizmor', { env, which }),
    ).toBe('/usr/bin/zizmor');
    // 1.33.1 is not 1.33.10.
    expect(
      (
        await caught(
          pinnedTool(says(`zizmor ${version}0\n`), 'bin/check', 'zizmor', { env, which }),
        )
      ).code,
    ).toBe(75);
  });

  test('the stored one comes before PATH, and is not asked for its version', async () => {
    const dir = mkdtempSync(join(scratch, 'store-'));
    const at = storedPath('zizmor', { LOL_TOOLS: dir });
    mkdirSync(dir, { recursive: true });
    writeFileSync(at, '');
    const asked = fakeRunner(() => ({}));
    expect(
      await pinnedTool(asked.run, 'bin/check', 'zizmor', {
        env: { LOL_TOOLS: dir },
        which: () => '/usr/bin/zizmor',
      }),
    ).toBe(at);
    expect(asked.calls).toEqual([]);
  });
});

describe('the pins', () => {
  test('every tool has an https archive and a sha256 of its own for every platform', () => {
    const sums = Object.values(PINNED_TOOLS).flatMap((t) => PLATFORMS.map((p) => t.from[p]));
    for (const { url, sha256 } of sums) {
      expect(url).toStartWith('https://');
      expect(sha256).toMatch(/^[0-9a-f]{64}$/);
    }
    expect(new Set(sums.map((s) => s.sha256)).size).toBe(sums.length);
  });

  test('a platform nobody pinned is undefined, not a guess', () => {
    expect(platform('linux', 'x64')).toBe('linux-x64');
    expect(platform('win32', 'x64')).toBeUndefined();
  });
});
