// bun scripts/web-images.ts: the two images of web/ (docs/idea/19-web.md), the hub and the relay,
// for .github/workflows/web-images.yml: which are due, one built and started, its tags made.
//
// Production takes the newest image with a sha- tag by itself, so: such a tag is made once, only for
// a commit of main whose gate is green, only after the image has started, and is never moved. What
// proves that to production is the attestation of main's own job. A tag or a cache in the registry is
// anybody's who may push an image there, so no layer and no digest is taken from one. And every new
// relay image restarts the relay and cuts its open terminals, so an image is built only when
// something it holds has changed.

import { createHash, generateKeyPairSync, randomBytes } from 'node:crypto';
import {
  existsSync,
  mkdirSync,
  mkdtempSync,
  readdirSync,
  readFileSync,
  rmSync,
  writeFileSync,
} from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { flagString, onlyFlags, parseArgs } from './lib/args';
import { type Runner, run } from './lib/exec';
import { EXIT, main, red, usage } from './lib/exit';
import { Git } from './lib/git';
import { parseEnvFile } from './lib/web';

export const HELP = `Usage: bun scripts/web-images.ts scope
       bun scripts/web-images.ts build <image> <arch> [--push <dir>]
       bun scripts/web-images.ts tag <image> <dir>

The images: lol-web (web/docker/Dockerfile), lol-relay (web/docker/relay.Dockerfile).
  scope   which images this run builds, as lines for $GITHUB_OUTPUT: build=<JSON, one per image and
          architecture>, images=<JSON>. A pull request: those whose Dockerfile or lockfile changed.
          A push to main: those with a changed input since the commit their latest tag was made of.
          By hand (GITHUB_EVENT_NAME=workflow_dispatch): both. Never one whose sha- tag is there.
  build   build it, start it and wait until it answers; with --push also push it, without a tag, and
          write its digest to <dir>/<arch>. Works on a laptop too, without --push.
  tag     make sha-<7 of the commit> and latest of the digests in <dir>; prints digest=<of both>

Reads GITHUB_EVENT_NAME, LOL_IMAGE_SHA (the commit; HEAD without it), LOL_REGISTRY
(ghcr.io/developerz-ai).

Exit codes: 0 done · 64 bad usage · other: red`;

const REVISION = 'org.opencontainers.image.revision';
type Env = Readonly<Record<string, string | undefined>>;
type Arch = 'amd64' | 'arm64';
const RUNNERS: Readonly<Record<Arch, string>> = {
  amd64: 'ubuntu-24.04',
  arm64: 'ubuntu-24.04-arm',
};

export interface Image {
  readonly name: string;
  readonly dockerfile: string;
  readonly archs: readonly Arch[];
  /** What the image holds or is made by. */
  readonly inputs: RegExp;
  /** What a pull request can break its build with. */
  readonly build: RegExp;
}

/** Read by both images' installs, and what writes the licences of what those put in. */
const SHARED = String.raw`package\.json$|bun\.lock$|bunfig\.toml$|tsconfig\.json$|docker/notices\.ts$`;

export const IMAGES: readonly Image[] = [
  {
    name: 'lol-web',
    dockerfile: 'web/docker/Dockerfile',
    archs: ['amd64'],
    inputs: new RegExp(
      // The hub hands out the relay's installer (relay.sh); its package.json is in the lockfile.
      // Its ignore list leaves out every `test/`, what only tests start.
      `^web/(?!.+/test/)(apps/|packages/(?!relay/)|packages/relay/(relay\\.sh|package\\.json)$|types/|docker/Dockerfile|app\\.config\\.ts$|x\\.manifest\\.json$|openapi\\.json$|${SHARED})`,
    ),
    build: /^web\/(docker\/Dockerfile|docker\/notices\.ts$|bun\.lock$)/,
  },
  {
    name: 'lol-relay',
    dockerfile: 'web/docker/relay.Dockerfile',
    archs: ['amd64', 'arm64'],
    inputs: new RegExp(
      // Not its installer, which the hub hands out, nor what only its own tests start.
      `^web/(packages/relay/(?!relay\\.sh$|dev/|(.+/)?testing/)|packages/protocol/|docker/relay\\.Dockerfile|${SHARED})`,
    ),
    build: /^web\/(docker\/relay\.Dockerfile|docker\/notices\.ts$|bun\.lock$)/,
  },
];

/** In no image: the Dockerfiles' ignore lists leave them out. */
const LEFT_OUT = /\.test\.tsx?$|\.md$/;
/** How the images are built: a pull request that changes it builds both. */
const RECIPE = /^(\.github\/workflows\/web-images\.yml|scripts\/web-images\.ts)$/;

/** Whether a change of these files puts another content into the image. */
export const isStale = (image: Image, changed: readonly string[]): boolean =>
  changed.some((f) => image.inputs.test(f) && !LEFT_OUT.test(f));

const imageOf = (name: string): Image => {
  const image = IMAGES.find((i) => i.name === name);
  if (image === undefined)
    throw usage(`web-images: no image ${name} (${IMAGES.map((i) => i.name).join(', ')})`);
  return image;
};

export interface Ctx {
  readonly root: string;
  readonly run: Runner;
  readonly env: Env;
  /** 40 hex digits. */
  readonly sha: string;
  readonly say: (text: string) => void;
}

const repository = (c: Ctx, image: Image): string =>
  `${c.env['LOL_REGISTRY'] ?? 'ghcr.io/developerz-ai'}/${image.name}`;
const shaTag = (c: Ctx): string => `sha-${c.sha.slice(0, 7)}`;

/** stdout, or red with what the command said. */
async function must(c: Ctx, argv: readonly string[], timeoutMs = 60_000): Promise<string> {
  const r = await c.run(argv, { cwd: c.root, timeoutMs });
  if (r.code !== 0)
    throw red(`web-images: ${argv.slice(0, 4).join(' ')} … failed: ${r.stderr.trim()}`);
  return r.stdout;
}

/** A tag's index as it is in the registry; undefined when there is no such tag, or no image yet. */
async function published(c: Ctx, ref: string): Promise<{ readonly revision: string } | undefined> {
  const r = await c.run(['docker', 'buildx', 'imagetools', 'inspect', '--raw', ref], {
    cwd: c.root,
    timeoutMs: 60_000,
  });
  if (r.code !== 0) {
    // GitHub's registry says denied, or 403, for a package that does not exist yet.
    if (/not found|(name|manifest) unknown|denied|403 forbidden/i.test(r.stderr)) return undefined;
    throw red(`web-images: cannot tell whether ${ref} is there: ${r.stderr.trim()}`);
  }
  const index = JSON.parse(r.stdout) as { annotations?: Record<string, string> };
  return { revision: index.annotations?.[REVISION] ?? '' };
}

/** Why the image is due, or why not. */
async function due(c: Ctx, git: Git, image: Image): Promise<{ build: boolean; why: string }> {
  const event = c.env['GITHUB_EVENT_NAME'];
  if (event === 'pull_request') {
    const base = await git.changeBase(c.env);
    if (base === undefined) return { build: true, why: 'no base to compare with' };
    const files = [...(await git.changedFiles(base)), ...(await git.deletedFiles(base))];
    const hit = files.find((f) => image.build.test(f) || RECIPE.test(f));
    return { build: hit !== undefined, why: hit ?? 'nothing it is built by changed' };
  }
  const repo = repository(c, image);
  if ((await published(c, `${repo}:${shaTag(c)}`)) !== undefined)
    return { build: false, why: `${shaTag(c)} is there, and is never made twice` };
  if (event === 'workflow_dispatch') return { build: true, why: 'asked for by hand' };
  const latest = await published(c, `${repo}:latest`);
  if (latest === undefined) return { build: true, why: 'the first one' };
  const { revision } = latest;
  if (
    !/^[0-9a-f]{40}$/.test(revision) ||
    !(await git.ok(['cat-file', '-e', `${revision}^{commit}`]))
  )
    return { build: true, why: 'latest names no commit of this repository' };
  if (await git.ok(['merge-base', '--is-ancestor', c.sha, revision]))
    return { build: false, why: `latest is of ${revision.slice(0, 7)}, which holds this commit` };
  const files = await git.paths(['diff', '--no-renames', '--name-only', revision, c.sha]);
  const hit = files.find((f) => isStale(image, [f]));
  return {
    build: hit !== undefined,
    why: `${hit ?? 'nothing in it'} changed since ${revision.slice(0, 7)}`,
  };
}

/** The $GITHUB_OUTPUT lines; why goes to `say`. */
export async function scope(c: Ctx): Promise<string> {
  const git = new Git(c.run, c.root);
  const images: Image[] = [];
  for (const image of IMAGES) {
    const { build, why } = await due(c, git, image);
    c.say(`${image.name}: ${build ? 'build' : 'skip'}: ${why}\n`);
    if (build) images.push(image);
  }
  const rows = images.flatMap((image) =>
    image.archs.map((arch) => ({ image: image.name, arch, runner: RUNNERS[arch] })),
  );
  return `build=${JSON.stringify(rows)}\nimages=${JSON.stringify(images.map((i) => i.name))}\n`;
}

/** What starts the image, and where it answers once it serves. */
interface Start {
  readonly before: readonly (readonly string[])[];
  readonly run: readonly string[];
  readonly url: string;
}

/** Settings a production start asks for, made for this one run. */
function hubSettings(root: string): Record<string, string> {
  const secret = (): string => randomBytes(32).toString('hex');
  const signing = generateKeyPairSync('ed25519').privateKey.export({
    type: 'pkcs8',
    format: 'der',
  });
  const push = generateKeyPairSync('ec', { namedCurve: 'P-256' }).privateKey.export({
    format: 'jwk',
  });
  const point = [push.x ?? '', push.y ?? ''].map((n) => Buffer.from(n, 'base64url'));
  const services = parseEnvFile(readFileSync(join(root, 'web/docker/test-services.env'), 'utf8'));
  return {
    NODE_ENV: 'production',
    ULTIMATE_ENV: 'production',
    APP_URL: 'https://hub.example.com',
    DATABASE_URL: services['TEST_DATABASE_URL'] ?? '',
    SESSION_SECRET: secret(),
    ULTIMATE_CURSOR_SECRET: secret(),
    STORAGE_SIGNING_SECRET: secret(),
    GITHUB_CLIENT_ID: 'none',
    GITHUB_CLIENT_SECRET: 'none',
    HUB_SIGNING_KEY: signing.toString('base64'),
    ULTIMATE_VAPID_PUBLIC_KEY: Buffer.concat([Buffer.from([4]), ...point]).toString('base64url'),
    ULTIMATE_VAPID_PRIVATE_KEY: push.d ?? '',
  };
}

function startOf(c: Ctx, image: Image, ref: string, name: string): Start {
  const detached = ['docker', 'run', '--detach', '--name', name];
  if (image.name === 'lol-relay')
    return {
      before: [],
      // Its own promise: it writes to /data and /tmp and nowhere else.
      run: [
        ...detached,
        ...['--read-only', '--tmpfs', '/tmp', '--volume', '/data'],
        ...['--env', 'RELAY_TLS=off', '--env', 'RELAY_HOST=relay.example.com'],
        ...['--publish', '127.0.0.1:18080:8080', ref],
      ],
      url: 'http://127.0.0.1:18080/healthz',
    };
  const settings = Object.entries(hubSettings(c.root)).flatMap(([k, v]) => ['--env', `${k}=${v}`]);
  const host = ['--network', 'host', ...settings]; // the Postgres listens on this machine's loopback
  return {
    before: [
      ...[['docker', 'compose', '-f', 'web/docker/docker-compose.test.yml', 'up', '-d', '--wait']],
      ['docker', 'run', '--rm', ...host, '--env', 'ROLE=migrate', ref],
    ],
    run: [...detached, ...host, '--env', 'ROLE=web', '--env', 'PORT=18081', ref],
    url: 'http://127.0.0.1:18081/readyz',
  };
}

export type Probe = (url: string) => Promise<boolean>;

const answers: Probe = async (url) => {
  try {
    return (await fetch(url, { signal: AbortSignal.timeout(2000) })).status === 200;
  } catch {
    return false;
  }
};

/** Starts the image as production does and waits until it answers; its log when it does not. */
export async function tryOut(
  c: Ctx,
  image: Image,
  ref: string,
  probe: Probe = answers,
  waitMs = 60_000,
  stepMs = 500,
): Promise<void> {
  const name = `lol-image-${process.pid}`;
  const start = startOf(c, image, ref, name);
  for (const argv of start.before) await must(c, argv, 300_000);
  try {
    await must(c, start.run);
    const until = performance.now() + waitMs;
    while (!(await probe(start.url))) {
      if (performance.now() > until) {
        const log = await c.run(['docker', 'logs', '--tail', '50', name], { cwd: c.root });
        throw red(
          `web-images: ${image.name} started but ${start.url} does not answer 200:\n${log.stdout}${log.stderr}`,
        );
      }
      await Bun.sleep(stepMs);
    }
  } finally {
    await c.run(['docker', 'rm', '--force', '--volumes', name], {
      cwd: c.root,
      survivesShutdown: true,
    });
  }
}

const HOUR_MS = 3_600_000;

/** Production's newest image is the one `created` last: a build whose every layer came from the
 * cache keeps the old time, and would never be taken. */
export function checkCreated(image: Image, created: string, now = Date.now()): void {
  const age = now - Date.parse(created.trim());
  if (!(Math.abs(age) < HOUR_MS))
    throw red(
      `web-images: ${image.name} says it was created ${created.trim()}, not now: its Dockerfile needs \`ARG BUILD_ID\` and \`ENV BUILD_ID=...\` above the last RUN`,
    );
}

export async function build(c: Ctx, image: Image, arch: Arch, push: string | undefined) {
  const repo = repository(c, image);
  const argv = [
    ...['docker', 'buildx', 'build', '--file', image.dockerfile, '--platform', `linux/${arch}`],
    ...['--build-arg', `BUILD_ID=${c.sha}`, '--label', `${REVISION}=${c.sha}`],
    ...['--label', 'org.opencontainers.image.source=https://github.com/developerz-ai/lol'],
  ];
  const local = `${image.name}:try`;
  const limit = 20 * 60_000;
  await must(c, [...argv, '--provenance=false', '--load', '--tag', local, 'web'], limit);
  const inspect = ['docker', 'image', 'inspect', '--format', '{{.Created}}', local];
  checkCreated(image, await must(c, inspect));
  await tryOut(c, image, local);
  c.say(`${image.name} ${arch}: built, started, answers\n`);
  if (push === undefined) return;
  // The same build out of the builder's own cache, so what is pushed is what was started.
  const scratch = mkdtempSync(join(tmpdir(), 'lol-image-'));
  try {
    const meta = join(scratch, 'meta.json');
    const output = `type=image,name=${repo},push-by-digest=true,name-canonical=true,push=true`;
    const out = ['--provenance=mode=max', '--output', output, '--metadata-file', meta];
    await must(c, [...argv, ...out, 'web'], limit);
    const digest = (JSON.parse(readFileSync(meta, 'utf8')) as Record<string, unknown>)[
      'containerimage.digest'
    ];
    mkdirSync(push, { recursive: true });
    writeFileSync(join(push, arch), `${String(digest)}\n`);
    c.say(`${image.name} ${arch}: pushed ${String(digest)}\n`);
  } finally {
    rmSync(scratch, { recursive: true, force: true });
  }
}

/** Makes the tags of the pushed digests, one per architecture, and answers with the index's: worked
 * out from them, and red when the tag then names anything else. */
export async function tag(c: Ctx, image: Image, dir: string): Promise<string> {
  const have = existsSync(dir) ? readdirSync(dir).sort() : [];
  if (have.join() !== [...image.archs].sort().join())
    throw red(
      `web-images: ${image.name} needs ${image.archs.join(', ')}, ${dir} has ${have.join(', ') || 'none'}`,
    );
  const digests = have.map((arch) => readFileSync(join(dir, arch), 'utf8').trim());
  const bad = digests.find((d) => !/^sha256:[0-9a-f]{64}$/.test(d));
  if (bad !== undefined) throw red(`web-images: ${image.name}: ${bad} is no digest`);
  const repo = repository(c, image);
  const sha = `${repo}:${shaTag(c)}`;
  const there = await published(c, sha);
  if (there !== undefined && there.revision !== c.sha)
    throw red(`web-images: ${sha} is of ${there.revision}, not ${c.sha}, and is never moved`);
  const create = (...options: readonly string[]): Promise<string> =>
    must(c, [
      ...['docker', 'buildx', 'imagetools', 'create', '--annotation', `index:${REVISION}=${c.sha}`],
      ...options,
      ...digests.map((d) => `${repo}@${d}`),
    ]);
  const index = (await create('--dry-run')).replace(/\n$/, ''); // buildx ends what it prints with one
  const digest = `sha256:${createHash('sha256').update(index).digest('hex')}`;
  // There already: this job runs again after a later step of it failed.
  if (there === undefined) await create('--tag', sha, '--tag', `${repo}:latest`);
  const inspect = ['docker', 'buildx', 'imagetools', 'inspect', sha];
  const named = (await must(c, [...inspect, '--format', '{{.Manifest.Digest}}'])).trim();
  if (named !== digest)
    throw red(`web-images: ${sha} is ${named}, and this run built ${digest}: who made that tag?`);
  c.say(`${sha} = ${digest}\n`);
  return `digest=${digest}\n`;
}

if (import.meta.main) {
  await main(async () => {
    const args = parseArgs(process.argv.slice(2));
    onlyFlags(args, ['push']);
    if (args.flags.has('help')) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    const root = join(import.meta.dir, '..');
    const [command, name = '', what = ''] = args.positional;
    const push = flagString(args, 'push');
    const sha = process.env['LOL_IMAGE_SHA'] ?? '';
    const c: Ctx = {
      root,
      run,
      env: process.env,
      sha: sha === '' ? (await new Git(run, root).out(['rev-parse', 'HEAD'])).trim() : sha,
      say: (text) => void process.stderr.write(text),
    };
    if (!/^[0-9a-f]{40}$/.test(c.sha)) throw usage(`web-images: LOL_IMAGE_SHA=${c.sha}: no commit`);
    if (command === 'scope' && name === '') process.stdout.write(await scope(c));
    else if (command === 'build') {
      const image = imageOf(name);
      const arch = image.archs.find((a) => a === what);
      if (arch === undefined)
        throw usage(`web-images: ${name} is built for ${image.archs.join(', ')}, not ${what}`);
      await build(c, image, arch, push && resolve(push));
    } else if (command === 'tag' && what !== '')
      process.stdout.write(await tag(c, imageOf(name), resolve(what)));
    else throw usage(HELP.split('\n').slice(0, 3).join('\n'));
    return EXIT.ok;
  });
}
