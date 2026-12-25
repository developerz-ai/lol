import { afterAll, beforeEach, describe, expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { EXIT, type ScriptExit } from './exit';
import { fakeRunner, type Handler } from './fake-runner';
import { Git } from './git';
import { Steps } from './log';
import { needWeb, WEB_DOCUMENT, webChanged, webScoped, webStage } from './web-stage';

let root = '';
const roots: string[] = [];
beforeEach(() => {
  root = mkdtempSync(join(tmpdir(), 'lol-web-stage-'));
  roots.push(root);
  put('web/docker/test-services.env', '# one\nTEST_DATABASE_URL=postgres://web@127.0.0.1:1/x\n');
});
afterAll(() => {
  for (const dir of roots) rmSync(dir, { recursive: true, force: true });
});

const put = (path: string, text = ''): void => {
  mkdirSync(dirname(join(root, path)), { recursive: true });
  writeFileSync(join(root, path), text);
};

function world(handler: Handler = () => ({}), env: Record<string, string> = {}) {
  const seen: { line: string; cwd: string; database: string | undefined }[] = [];
  const { run } = fakeRunner((argv, o) => {
    // Without the time limit in front (log.ts timeLimited).
    const line = argv.join(' ').replace(/^\S*timeout -k 30s \d+s /, '');
    seen.push({
      line,
      cwd: (o.cwd ?? '').replace(root, '.'),
      database: o.env?.['TEST_DATABASE_URL'],
    });
    return handler(argv, o);
  });
  const all = { LOL_LOGS: join(root, 'logs'), ULTIMATE_HEAVY_HOLD: '/x', ...env };
  const steps = new Steps({ script: 'bin/check', root, run, env: all, write: () => {} });
  return { c: { root, run, steps, env: all }, seen, lines: () => seen.map((s) => s.line) };
}

const refusal = async (asked: Promise<unknown>): Promise<ScriptExit> =>
  (await asked.then(() => undefined).catch((e) => e)) as ScriptExit;

describe('what the web gate cannot be graded without', () => {
  const noDocker: Handler = (argv) => (argv[0] === 'docker' ? { code: 1 } : {});

  test('a bad LOL_WEB_PART is bad usage, never the whole gate', async () => {
    expect((await refusal(needWeb(world(() => ({}), { LOL_WEB_PART: 'unit 3/2' }).c))).code).toBe(
      EXIT.usage,
    );
  });

  test('no Docker: 75 and what to do, but not for a part without tests or an own Postgres', async () => {
    const refused = await refusal(needWeb(world(noDocker, { LOL_WEB_PART: 'live' }).c));
    expect(refused.code).toBe(EXIT.refused);
    expect(refused.message).toContain('or set TEST_DATABASE_URL');
    await needWeb(world(noDocker, { LOL_WEB_PART: 'lint,budgets' }).c);
    await needWeb(world(noDocker, { LOL_WEB_PART: 'live', TEST_DATABASE_URL: 'postgres://h/d' }).c);
  });

  test('no browser: 75 for the whole gate and the e2e part, not for another', async () => {
    const there = join(root, 'chrome');
    put('chrome');
    const refused = await refusal(needWeb(world().c, [join(root, 'none')]));
    expect({ code: refused.code, chrome: refused.message.includes('CHROME_PATH') }).toEqual({
      code: EXIT.refused,
      chrome: true,
    });
    await needWeb(world().c, [join(root, 'none'), there]);
    await needWeb(world(() => ({}), { CHROME_PATH: there }).c, []);
    const named = needWeb(world(() => ({}), { CHROME_PATH: join(root, 'none') }).c, [there]);
    expect((await refusal(named)).message).toContain('is not there');
    await needWeb(world(() => ({}), { LOL_WEB_PART: 'unit' }).c, []);
  });
});

describe('the web stage', () => {
  test('packages, Postgres, then the whole gate with its address; the document beside the logs', async () => {
    const w = world();
    await webStage(w.c);
    expect(w.seen.map(({ line, cwd }) => `${cwd}: ${line}`)).toEqual([
      './web: bun install --frozen-lockfile',
      './web: docker compose -f docker/docker-compose.test.yml up -d --wait --wait-timeout 120',
      `.: bun scripts/web-gate.ts --out ${join(root, 'logs', WEB_DOCUMENT)}`,
    ]);
    expect(w.seen.at(-1)?.database).toBe('postgres://web@127.0.0.1:1/x');
  });

  test('a part goes on as it is; one without a database starts none', async () => {
    const w = world(() => ({}), { LOL_WEB_PART: 'lint,budgets' });
    await webStage(w.c);
    expect(w.lines().some((l) => l.startsWith('docker'))).toBe(false);
    expect(w.lines().at(-1)).toStartWith('bun scripts/web-gate.ts --part lint,budgets --out ');
  });

  test("the caller's own Postgres is left as it is", async () => {
    const w = world(() => ({}), { TEST_DATABASE_URL: 'postgres://mine/x' });
    await webStage(w.c);
    expect(w.lines().some((l) => l.startsWith('docker'))).toBe(false);
    expect(w.seen.at(-1)?.database).toBeUndefined(); // inherited, not replaced
  });

  test('services that do not come up are red, and the gate is not run without them', async () => {
    const w = world((argv) => (argv.includes('docker') ? { code: 1 } : {}));
    expect((await refusal(webStage(w.c))).code).toBe(EXIT.red);
    expect(w.lines().some((l) => l.includes('web-gate'))).toBe(false);
  });
});

describe('the scoped form', () => {
  const impact =
    (tests: Record<string, readonly string[]>): Handler =>
    (argv) => {
      if (!argv.includes('impact')) return {};
      const names = tests[argv[5] ?? ''];
      if (names === undefined) return { code: 1, stdout: '{"ok":false}' };
      const data = { tests: names.map((name) => ({ name })) };
      return { stdout: JSON.stringify({ ok: true, data }) };
    };

  test('the static steps, then once the unit tests the files reach', async () => {
    for (const f of ['a.ts', 'a.test.ts', 'b.test.ts', 'c.live.test.ts'])
      put(`web/packages/x/src/${f}`);
    const w = world(
      impact({
        'packages/x/src/a.ts': [
          'packages/x/src/a.test.ts',
          'packages/x/src/c.live.test.ts',
          'packages/x/src/gone.test.ts',
        ],
      }),
    );
    const paths = ['src/main.cpp', 'web/packages/x/src/a.ts', 'web/packages/x/src/b.test.ts'];
    expect(await webScoped(w.c, paths)).toBe('2 test file(s) reached');
    expect(w.lines().filter((l) => l.startsWith('bun test'))).toEqual([
      'bun test ./packages/x/src/a.test.ts ./packages/x/src/b.test.ts',
    ]);
    expect(w.lines()).toContain(
      'bun scripts/web-gate.ts --part typecheck,lint,boundaries,filesize,package-shape,errors',
    );
  });

  test("a file x cannot place and a deleted one: their workspace's tests", async () => {
    put('web/packages/x/catalog.json');
    const w = world(impact({}));
    await webScoped(w.c, ['web/packages/x/catalog.json', 'web/packages/x/src/deleted.ts']);
    expect(w.lines().at(-1)).toBe('bun test ./packages/x');
  });

  test('a change of many files runs every unit test and asks about none', async () => {
    const w = world(impact({}));
    const files = Array.from({ length: 21 }, (_, i) => `web/packages/x/src/${i}.ts`);
    expect(await webScoped(w.c, files)).toBe('every unit test');
    expect(w.lines().at(-1)).toBe('bun run --silent x test unit');
    expect(w.lines().some((l) => l.includes('impact'))).toBe(false);
  });

  test('prose reaches no test; a red static step ends it', async () => {
    put('web/README.md');
    const prose = world(impact({}));
    expect(await webScoped(prose.c, ['web/README.md'])).toBe('0 test file(s) reached');
    expect(prose.lines()).toHaveLength(2);
    const red = world((argv) => (argv.includes('scripts/web-gate.ts') ? { code: 1 } : {}));
    expect((await refusal(webScoped(red.c, ['web/README.md']))).code).toBe(EXIT.red);
  });
});

describe('does the full gate grade web/ unasked', () => {
  const changed = async (branch: string, files: string, deleted = ''): Promise<boolean> => {
    const { run } = fakeRunner((argv) => {
      if (argv.includes('--abbrev-ref')) return { stdout: `${branch}\n` };
      if (argv[1] === 'merge-base') return files === '-' ? { code: 1 } : { stdout: 'base\n' };
      if (argv.includes('--diff-filter=d')) return { stdout: files };
      return { stdout: argv.includes('--diff-filter=D') ? deleted : '' };
    });
    return webChanged(new Git(run, root), {});
  };

  test('on main, without a base, and when a file of it changed or went', async () => {
    expect(await changed('main', '')).toBe(true);
    expect(await changed('feat/x', '-')).toBe(true);
    expect(await changed('feat/x', 'src/a.cpp\0web/app.config.ts\0')).toBe(true);
    expect(await changed('feat/x', '', 'web/gone.ts\0')).toBe(true);
    expect(await changed('feat/x', 'docs/assets/mark.svg\0')).toBe(true); // a test of web/ reads it
    expect(await changed('feat/x', 'src/a.cpp\0docs/idea/19-web.md\0')).toBe(false);
  });
});
