// bin/check's web stage: web/'s own gate (scripts/web-gate.ts) with what it needs brought up first,
// and its scoped form for the files a change touched.

import { existsSync, readFileSync } from 'node:fs';
import { join, relative } from 'node:path';
import type { Runner } from './exec';
import { refuse, usage } from './exit';
import type { Git } from './git';
import type { Steps } from './log';
import {
  BROWSERS,
  breaksWeb,
  impactTests,
  isUnitTest,
  isWeb,
  needsBrowser,
  needsDatabase,
  parseEnvFile,
  parseWebPart,
  STATIC_STEPS,
  type WebPart,
  workspaceOf,
} from './web';

export interface WebCtx {
  readonly root: string;
  readonly run: Runner;
  readonly steps: Steps;
  readonly env: Record<string, string | undefined>;
}

const SCRIPT = 'bin/check';
const DATABASE = 'TEST_DATABASE_URL';
/** web/'s test services, from web/. */
export const COMPOSE = ['docker', 'compose', '-f', 'docker/docker-compose.test.yml'] as const;

/** The document of a run's web gate, beside its logs: CI's web verdict reads every part's. */
export const WEB_DOCUMENT = 'web-part.json';

/** LOL_WEB_PART; undefined for the whole gate. */
export function webPart(env: WebCtx['env']): WebPart | undefined {
  const text = env['LOL_WEB_PART'] ?? '';
  if (text === '') return undefined;
  const part = parseWebPart(text);
  if (part === undefined)
    throw usage(`${SCRIPT}: bad LOL_WEB_PART=${text} (want <step>[,<step>...][ k/n])`);
  return part;
}

/** A Postgres of the caller's own: then no container is started. */
const ownDatabase = (env: WebCtx['env']): boolean => (env[DATABASE] ?? '') !== '';

/** Exit 75 for what the part cannot be graded without. Asked before any stage runs. */
export async function needWeb(
  c: WebCtx,
  browsers: readonly string[] = BROWSERS[process.platform] ?? [],
): Promise<void> {
  const part = webPart(c.env);
  if (needsDatabase(part) && !ownDatabase(c.env)) {
    const up = await c.run(['docker', 'info', '--format', '{{.ServerVersion}}']);
    if (up.code !== 0)
      throw refuse(
        `${SCRIPT}: web/ is tested against a Postgres in a container, and docker does not answer: install or start Docker, or set ${DATABASE} to a Postgres 18 the tests may fill`,
      );
  }
  if (!needsBrowser(part)) return;
  const named = c.env['CHROME_PATH'] ?? '';
  if (!(named === '' ? browsers : [named]).some((path) => existsSync(path)))
    throw refuse(
      `${SCRIPT}: web/'s end-to-end tests need a Chrome: ${named === '' ? 'install Google Chrome or Chromium, or set CHROME_PATH' : `CHROME_PATH=${named} is not there`}`,
    );
}

/** web/'s packages, as its lockfile has them. */
async function install(c: WebCtx): Promise<string> {
  const web = join(c.root, 'web');
  await c.steps.step('web install', ['bun', 'install', '--frozen-lockfile'], { cwd: web });
  return web;
}

/**
 * The gate, or LOL_WEB_PART's part of it. The Postgres it starts holds its data in RAM and stays up
 * for the next run, whoever's it is: one that stopped it would end another's tests (bin/doctor names
 * it and how to stop it).
 */
export async function webStage(c: WebCtx): Promise<void> {
  const part = webPart(c.env);
  const web = await install(c);
  const env: Record<string, string> = { E2E_BROWSER_REQUIRED: '1' };
  if (needsDatabase(part) && !ownDatabase(c.env)) {
    const up = [...COMPOSE, 'up', '-d', '--wait', '--wait-timeout', '120'];
    await c.steps.step('web services', up, { cwd: web, limitMs: 10 * 60_000 });
    Object.assign(env, parseEnvFile(readFileSync(join(web, 'docker/test-services.env'), 'utf8')));
  }
  const slice = c.env['LOL_WEB_PART'];
  const argv = [
    'bun',
    'scripts/web-gate.ts',
    ...(part === undefined || slice === undefined ? [] : ['--part', slice]),
    '--out',
    join(c.steps.logs, WEB_DOCUMENT),
  ];
  const limits = { heavy: true, limitMs: 30 * 60_000 };
  await c.steps.step('web gate', argv, { cwd: c.root, env, ...limits });
}

/** Past this many files, asking x about each (2 s) takes longer than every unit test. */
const ASKED_ONE_BY_ONE = 20;

/** The unit tests that `files` (under web/) reach, as paths under web/. */
async function reached(c: WebCtx, web: string, files: readonly string[]): Promise<string[]> {
  const tests = new Set<string>();
  for (const file of files) {
    const there = existsSync(join(web, file));
    if (there && isUnitTest(file)) {
      tests.add(file);
      continue;
    }
    if (/\.md$/.test(file)) continue;
    const answer = there
      ? await c.run(['bun', 'run', '--silent', 'x', 'impact', file, '--json'], { cwd: web })
      : undefined;
    const named = answer === undefined ? undefined : impactTests(answer.stdout);
    // A deleted file, or one x cannot place (a stylesheet, a catalog): all its workspace's tests.
    const mine = named ?? [workspaceOf(file) ?? ''].filter((dir) => dir !== '');
    for (const test of mine) if (named === undefined || isUnitTest(test)) tests.add(test);
  }
  return [...tests].filter((t) => existsSync(join(web, t))).sort();
}

/**
 * The files touched under web/, before a push: the steps that read and compile the source, over all
 * of web/ (seconds), and the unit tests those files reach. No Postgres and no browser: the live and
 * the end-to-end tests are CI's. Says which tests ran.
 */
export async function webScoped(c: WebCtx, paths: readonly string[]): Promise<string> {
  const files = paths.filter(isWeb).map((p) => relative('web', p));
  const web = await install(c);
  const part = ['--part', STATIC_STEPS.join(',')];
  await c.steps.step('web static', ['bun', 'scripts/web-gate.ts', ...part], {
    cwd: c.root,
    heavy: true,
  });
  const many = files.length > ASKED_ONE_BY_ONE;
  const tests = many ? [] : await reached(c, web, files);
  const argv = many
    ? ['bun', 'run', '--silent', 'x', 'test', 'unit']
    : ['bun', 'test', ...tests.map((t) => `./${t}`)];
  if (many || tests.length > 0) await c.steps.step('web tests', argv, { cwd: web, heavy: true });
  return many ? 'every unit test' : `${tests.length} test file(s) reached`;
}

/**
 * Whether the full gate grades web/ when nobody asked for the stage by name: on main always, else
 * when web/ differs from the base, as in CI (ci-scope.ts).
 */
export async function webChanged(git: Git, env: WebCtx['env']): Promise<boolean> {
  if ((await git.out(['rev-parse', '--abbrev-ref', 'HEAD'])).trim() === 'main') return true;
  const base = await git.changeBase(env);
  if (base === undefined) return true;
  return [...(await git.changedFiles(base)), ...(await git.deletedFiles(base))].some(breaksWeb);
}
