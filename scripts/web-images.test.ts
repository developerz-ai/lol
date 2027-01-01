import { afterAll, describe, expect, test } from 'bun:test';
import { createHash } from 'node:crypto';
import { cpSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { EXIT, type ScriptExit } from './lib/exit';
import { type FakeReply, fakeRunner, type Handler } from './lib/fake-runner';
import {
  build,
  type Ctx,
  checkCreated,
  IMAGES,
  type Image,
  isStale,
  scope,
  tag,
  tryOut,
} from './web-images';

const repo = join(import.meta.dir, '..');
const scratch = mkdtempSync(join(tmpdir(), 'lol-web-images-'));
afterAll(() => rmSync(scratch, { recursive: true, force: true }));
mkdirSync(join(scratch, 'web/docker'), { recursive: true });
cpSync(join(repo, 'web/docker/test-services.env'), join(scratch, 'web/docker/test-services.env'));

const sha = 'a'.repeat(40);
const old = 'b'.repeat(40);
const image = (name: string): Image => IMAGES.find((i) => i.name === name) as Image;

function world(handler: Handler, env: Record<string, string> = {}) {
  const { run, calls } = fakeRunner(handler);
  let said = '';
  const c: Ctx = {
    root: scratch,
    run,
    env,
    sha,
    say: (text) => {
      said += text;
    },
  };
  return { c, lines: () => calls.map((a) => a.join(' ')), said: () => said };
}
const refusal = async (asked: Promise<unknown>): Promise<ScriptExit> =>
  (await asked.then(() => undefined).catch((e) => e)) as ScriptExit;

const missing: FakeReply = { code: 1, stderr: 'ERROR: ghcr.io/x: not found' };
const index = (revision: string): FakeReply => ({
  stdout: JSON.stringify({ annotations: { 'org.opencontainers.image.revision': revision } }),
});

/** A registry and a repository: what `latest` is of, whether sha- is there, what changed since. */
const main =
  (o: { latest?: string; sha?: boolean; changed?: readonly string[]; older?: boolean }): Handler =>
  (argv) => {
    const last = argv.at(-1) ?? '';
    if (argv.includes('--raw')) {
      if (last.endsWith(':latest')) return o.latest === undefined ? missing : index(o.latest);
      return o.sha === true ? index(sha) : missing;
    }
    if (argv.includes('merge-base')) return { code: o.older === true ? 0 : 1 };
    if (argv.includes('diff')) return { stdout: (o.changed ?? []).join('\0') };
    return argv[0] === 'git' ? {} : undefined;
  };

const push = { GITHUB_EVENT_NAME: 'workflow_run' };
const due = async (handler: Handler, env: Record<string, string> = push): Promise<string[]> => {
  const out = await scope(world(handler, env).c);
  return JSON.parse(/^images=(.*)$/m.exec(out)?.[1] ?? '') as string[];
};

describe('which images are due after a merge', () => {
  test('a merge of C++, docs or tests builds neither: a new relay cuts open terminals', async () => {
    const changed = [
      'src/main.cpp',
      'docs/idea/19-web.md',
      'web/README.md',
      'web/packages/relay/src/token.test.ts',
      'web/packages/relay/dev/box.ts',
      'web/packages/relay/src/box/testing/sshd.ts',
      'web/apps/web/test/stage.ts',
      'web/x.verify.json',
      'scripts/web-images.ts',
    ];
    expect(await due(main({ latest: old, changed }))).toEqual([]);
  });

  test('each for what it holds: a page, the relay, the contract of both, the lockfile', async () => {
    const after = (changed: string): Promise<string[]> =>
      due(main({ latest: old, changed: [changed] }));
    expect(await after('web/apps/web/app/deck/page.tsx')).toEqual(['lol-web']);
    expect(await after('web/packages/relay/src/server.ts')).toEqual(['lol-relay']);
    expect(await after('web/docker/relay.Dockerfile')).toEqual(['lol-relay']);
    expect(await after('web/docker/Dockerfile')).toEqual(['lol-web']);
    expect(await after('web/packages/relay/relay.sh')).toEqual(['lol-web']); // the hub hands it out
    for (const both of ['web/packages/protocol/src/wire.ts', 'web/bun.lock'])
      expect({ both, due: await after(both) }).toEqual({ both, due: ['lol-web', 'lol-relay'] });
  });

  test('none yet, or a latest that names no commit here: built', async () => {
    expect(await due(main({}))).toEqual(['lol-web', 'lol-relay']);
    expect(await due(main({ latest: '' }))).toEqual(['lol-web', 'lol-relay']);
  });

  test('a sha- tag that is there is never made again, asked for by hand or not', async () => {
    expect(await due(main({ sha: true }))).toEqual([]);
    const byHand = { GITHUB_EVENT_NAME: 'workflow_dispatch' };
    expect(await due(main({ sha: true }), byHand)).toEqual([]);
    expect(await due(main({ latest: old }), byHand)).toEqual(['lol-web', 'lol-relay']);
  });

  test('an older commit whose run ends late does not take latest back', async () => {
    const changed = ['web/bun.lock'];
    expect(await due(main({ latest: old, older: true, changed }))).toEqual([]);
  });

  test('GitHub answers 403 for a package nobody has pushed yet: that is none', async () => {
    const none = { code: 1, stderr: 'ERROR: failed to fetch anonymous token: 403 Forbidden' };
    expect(await due((argv) => (argv[0] === 'git' ? {} : none))).toEqual(['lol-web', 'lol-relay']);
  });

  test('a registry that does not answer is red, not "no image yet"', async () => {
    const down: Handler = () => ({ code: 1, stderr: 'dial tcp: i/o timeout' });
    expect((await refusal(scope(world(down, push).c))).code).toBe(EXIT.red);
  });

  test('a pull request asks no registry: the images whose Dockerfile or lockfile it changed', async () => {
    const pr =
      (changed: string): Handler =>
      (argv) => {
        if (argv.includes('rev-parse')) return { stdout: `${old}\n` };
        if (argv.includes('--diff-filter=d')) return { stdout: changed };
        return argv[0] === 'git' ? {} : undefined;
      };
    const env = { GITHUB_EVENT_NAME: 'pull_request' };
    expect(await due(pr('web/docker/relay.Dockerfile.dockerignore'), env)).toEqual(['lol-relay']);
    expect(await due(pr('web/docker/Dockerfile.dockerignore'), env)).toEqual(['lol-web']);
    expect(await due(pr('web/bun.lock'), env)).toEqual(['lol-web', 'lol-relay']);
    expect(await due(pr('scripts/web-images.ts'), env)).toEqual(['lol-web', 'lol-relay']);
    expect(await due(pr('web/apps/web/server.ts'), env)).toEqual([]);
  });

  test('the matrix: the relay on both architectures, each on its own machine', async () => {
    const out = await scope(world(main({}), push).c);
    expect(JSON.parse(/^build=(.*)$/m.exec(out)?.[1] ?? '')).toEqual([
      { image: 'lol-web', arch: 'amd64', runner: 'ubuntu-24.04' },
      { image: 'lol-relay', arch: 'amd64', runner: 'ubuntu-24.04' },
      { image: 'lol-relay', arch: 'arm64', runner: 'ubuntu-24.04-arm' },
    ]);
  });
});

// A file an image holds and its `inputs` does not name would never reach production.
describe("the inputs are all of the image's own files", () => {
  const files = (...of: string[]): string[] =>
    Bun.spawnSync(['git', 'ls-files', '-co', '--exclude-standard', ...of], { cwd: repo })
      .stdout.toString()
      .split('\n')
      .filter((f) => /\.tsx?$/.test(f) && !/\.test\.tsx?$/.test(f));
  const text = (f: string): string => {
    try {
      return readFileSync(join(repo, f), 'utf8');
    } catch {
      return ''; // listed and gone from the disk
    }
  };

  test('the relay imports no workspace package but the ones its inputs name', () => {
    const used = files('web/packages/relay/src').flatMap((f) =>
      [...text(f).matchAll(/from\s+'@web\/([a-z0-9-]+)/g)].map((m) => `web/packages/${m[1]}/x.ts`),
    );
    expect(used.filter((f) => !isStale(image('lol-relay'), [f]))).toEqual([]);
  });

  test("the hub's files name nothing of the relay's that its inputs leave out", () => {
    // Run by hand in a checkout, where it starts the relay of that; nothing imports it.
    const tool = 'web/apps/web/dev/deck-pictures.ts';
    const hub = files('web/apps', 'web/packages').filter(
      (f) => isStale(image('lol-web'), [f]) && f !== tool,
    );
    expect(hub.length).toBeGreaterThan(300);
    const used = hub.flatMap((f) => [
      ...[...text(f).matchAll(/packages\/relay\/([\w./-]+)/g)].map((m) => m[1] ?? ''),
      ...[...text(f).matchAll(/from\s+'@web\/relay([\w./-]*)/g)].map((m) => `src${m[1]}`),
    ]);
    const missed = used.filter((f) => !isStale(image('lol-web'), [`web/packages/relay/${f}`]));
    expect(missed).toEqual([]);
  });
});

describe('an image is started before it is pushed', () => {
  test('the relay with a disk it may not write to; removed, whatever came of it', async () => {
    const w = world(() => ({}));
    await tryOut(w.c, image('lol-relay'), 'x:try', async () => true);
    const [start, stop] = w.lines();
    expect(start).toContain('--read-only --tmpfs /tmp --volume /data');
    expect(start).toEndWith(' x:try');
    expect(stop).toStartWith('docker rm --force --volumes lol-image-');
  });

  test('one that never answers is red with its log', async () => {
    const w = world((argv) => (argv[1] === 'logs' ? { stderr: 'no HUB_KEY\n' } : {}));
    const err = await refusal(tryOut(w.c, image('lol-relay'), 'x', async () => false, 0, 1));
    expect(err.code).toBe(EXIT.red);
    expect(err.message).toContain('no HUB_KEY');
    expect(w.lines().at(-1)).toStartWith('docker rm --force');
  });

  test('the hub: Postgres, its migrations, then the page', async () => {
    const w = world(() => ({}));
    await tryOut(w.c, image('lol-web'), 'x:try', async () => true);
    const lines = w.lines();
    expect(lines[0]).toStartWith('docker compose -f web/docker/docker-compose.test.yml up');
    expect(lines[1]).toContain('--env ROLE=migrate x:try');
    expect(lines[2]).toContain('--env ROLE=web');
    expect(lines[2]).toMatch(/ULTIMATE_VAPID_PUBLIC_KEY=B[\w-]{86} /); // an uncompressed P-256 point
    expect(lines[2]).toMatch(/DATABASE_URL=postgres:\/\/\S+ /);
    const red = world((argv) => (argv.includes('ROLE=migrate') ? { code: 1, stderr: 'no' } : {}));
    expect((await refusal(tryOut(red.c, image('lol-web'), 'x', async () => true))).code).toBe(1);
    expect(red.lines().some((l) => l.includes('ROLE=web'))).toBe(false);
  });
});

test('an image made of cached layers alone keeps its old time: refused, production would not see it', () => {
  const now = Date.parse('2026-12-25T12:00:00Z');
  expect(() =>
    checkCreated(image('lol-relay'), '2026-12-25T11:59:00.123456789Z\n', now),
  ).not.toThrow();
  for (const bad of ['2026-12-24T12:00:00Z', '1970-01-01T00:00:00Z', '', 'x'])
    expect(() => checkCreated(image('lol-relay'), bad, now)).toThrow('above the last RUN');
});

test('build: made, checked, pushed by digest, with no tag', async () => {
  const digest = `sha256:${'c'.repeat(64)}`;
  const w = world(
    (argv) => {
      const meta = argv[argv.indexOf('--metadata-file') + 1];
      if (argv.includes('--metadata-file') && meta !== undefined)
        writeFileSync(meta, JSON.stringify({ 'containerimage.digest': digest }));
      return argv.includes('{{.Created}}') ? { stdout: new Date().toISOString() } : {};
    },
    { GITHUB_ACTIONS: 'true', LOL_REGISTRY: 'r.example' },
  );
  const answer = globalThis.fetch;
  globalThis.fetch = (async () => new Response('ok')) as unknown as typeof fetch;
  try {
    await build(w.c, image('lol-relay'), 'arm64', undefined);
    expect(w.lines().some((l) => l.includes('push=true'))).toBe(false); // a pull request's
    await build(w.c, image('lol-relay'), 'arm64', join(scratch, 'digests'));
  } finally {
    globalThis.fetch = answer;
  }
  const pushed = w.lines().at(-1) ?? '';
  // A tag of the registry is anybody's who may push there, a cache as well: none of its layers go in.
  expect(w.lines().join('\n')).not.toMatch(/--cache-(from|to)/);
  expect(pushed).toContain('--platform linux/arm64');
  expect(pushed).toContain(`BUILD_ID=${sha}`);
  expect(pushed).toContain('--provenance=mode=max');
  expect(pushed).toContain('name=r.example/lol-relay,push-by-digest=true');
  expect(pushed).not.toContain('--tag');
  expect(readFileSync(join(scratch, 'digests/arm64'), 'utf8').trim()).toBe(digest);
});

describe('the tags', () => {
  const dir = (name: string, archs: readonly string[], text = `sha256:${'d'.repeat(64)}\n`) => {
    const path = join(scratch, name);
    mkdirSync(path, { recursive: true });
    for (const arch of archs) writeFileSync(join(path, arch), text);
    return path;
  };
  // What the run's own digests make, as buildx prints it, and its digest: without the last newline.
  const made = '{\n  "schemaVersion": 2\n}';
  const own = `sha256:${createHash('sha256').update(made).digest('hex')}`;
  const registry =
    (there: FakeReply, digest = own): Handler =>
    (argv) => {
      if (argv.includes('--raw')) return there;
      if (argv.includes('--dry-run')) return { stdout: `${made}\n` };
      return argv.includes('{{.Manifest.Digest}}') ? { stdout: `${digest}\n` } : {};
    };
  const creates = (lines: readonly string[]) =>
    lines.filter((l) => l.includes(' create ') && !l.includes('--dry-run'));

  test('a missing architecture or what is no digest is red, and nothing is tagged', async () => {
    const none = join(scratch, 'none');
    for (const path of [none, dir('one', ['amd64']), dir('bad', ['amd64', 'arm64'], 'x\n')]) {
      const w = world(registry(missing));
      expect((await refusal(tag(w.c, image('lol-relay'), path))).code).toBe(EXIT.red);
      expect(w.lines()).toEqual([]);
    }
  });

  test('sha-<7> and latest in one go, with the commit it is of', async () => {
    const w = world(registry(missing));
    const out = await tag(w.c, image('lol-relay'), dir('two', ['amd64', 'arm64']));
    expect(out).toBe(`digest=${own}\n`);
    const create = creates(w.lines())[0] ?? '';
    expect(create).toContain(`--annotation index:org.opencontainers.image.revision=${sha}`);
    expect(create).toContain(
      '--tag ghcr.io/developerz-ai/lol-relay:sha-aaaaaaa --tag ghcr.io/developerz-ai/lol-relay:latest',
    );
    expect(create.match(/lol-relay@sha256:d{64}/g)).toHaveLength(2);
  });

  test("a re-run finds its own tag and leaves it; another commit's is red", async () => {
    const path = dir('again', ['amd64']);
    const again = world(registry(index(sha)));
    expect(await tag(again.c, image('lol-web'), path)).toBe(`digest=${own}\n`);
    expect(creates(again.lines())).toEqual([]);
    const other = await refusal(tag(world(registry(index(old))).c, image('lol-web'), path));
    expect(other.message).toContain('never moved');
  });

  // Failure first: main's job attested whatever its tag named, and who may push an image may make
  // that tag before it, or turn it right behind it, with the commit it says it is of.
  test("somebody else's image under this commit's tag is red, and no digest comes out", async () => {
    const foreign = `sha256:${'f'.repeat(64)}`;
    for (const there of [index(sha), missing]) {
      const w = world(registry(there, foreign));
      const err = await refusal(tag(w.c, image('lol-web'), dir('foreign', ['amd64'])));
      expect(err.code).toBe(EXIT.red);
      expect(err.message).toContain(`is ${foreign}, and this run built ${own}`);
    }
  });
});
