// The gate's linters that come as one program: each pinned to a version and, per platform, to the
// sha256 of its release archive, and kept in ~/.cache/lol-tools. A laptop and CI so grade with the
// same bytes, and CI's lint job installs no package. Why these: clang-format 19.1.1 is Ubuntu
// 24.04's, 4 MB without the LLVM its package brings; actionlint reads the workflows' syntax,
// expressions and shell; zizmor finds what lets a stranger run code or read a secret in them.
// To move one: its version, its three urls and their sums, in one commit.

import { existsSync, mkdirSync, mkdtempSync, renameSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import type { Runner } from './exec';
import { red, refuse } from './exit';

export const PLATFORMS = ['linux-x64', 'linux-arm64', 'darwin-arm64'] as const;
export type Platform = (typeof PLATFORMS)[number];

interface Archive {
  readonly url: string;
  readonly sha256: string;
  /** The program's path in the archive: a .tar.gz, or a Python wheel (a zip). */
  readonly member: string;
}

export interface PinnedTool {
  readonly version: string;
  readonly from: Readonly<Record<Platform, Archive>>;
}

const ACTIONLINT = '1.7.12';
const actionlint = (platform: string, sha256: string): Archive => ({
  url: `https://github.com/rhysd/actionlint/releases/download/v${ACTIONLINT}/actionlint_${ACTIONLINT}_${platform}.tar.gz`,
  sha256,
  member: 'actionlint',
});
const ZIZMOR = '1.33.1';
const zizmor = (target: string, sha256: string): Archive => ({
  url: `https://github.com/zizmorcore/zizmor/releases/download/v${ZIZMOR}/zizmor-${target}.tar.gz`,
  sha256,
  member: 'zizmor',
});
const CLANG_FORMAT = '19.1.1';
const clangFormat = (path: string, tag: string, sha256: string): Archive => ({
  url: `https://files.pythonhosted.org/packages/${path}/clang_format-${CLANG_FORMAT}-py2.py3-none-${tag}.whl`,
  sha256,
  member: 'clang_format/data/bin/clang-format',
});

export const PINNED_TOOLS = {
  'clang-format': {
    version: CLANG_FORMAT,
    from: {
      'linux-x64': clangFormat(
        '0e/cf/6b40e09d5447c5eb75ae11a90ce992953ee97d075a200d3a878f5f10aec1',
        'manylinux_2_17_x86_64.manylinux2014_x86_64',
        '0aa0b5faf59224591b72e90284e28a6054c6bf78869fb9b49f8fbf5da40fcfbf',
      ),
      'linux-arm64': clangFormat(
        'be/39/6b1915d39537eaece3979561c0f981463339e7f5daad9d0e0071e6cafd12',
        'manylinux_2_17_aarch64.manylinux2014_aarch64',
        '28f37d5ddd799a0e62dfdad5f13cb065103d89a71a0b6e9f92d0282dd7055d4c',
      ),
      'darwin-arm64': clangFormat(
        '91/6b/efb38cf48b42974c4f179293c8b9c69543fa2f83aafee05ffaee6141a9b3',
        'macosx_11_0_arm64',
        'd4ae63766cffcff4a55640b92210b0bdc0d7d9a5d9d9e0a8a998e532c204017a',
      ),
    },
  },
  actionlint: {
    version: ACTIONLINT,
    from: {
      'linux-x64': actionlint(
        'linux_amd64',
        '8aca8db96f1b94770f1b0d72b6dddcb1ebb8123cb3712530b08cc387b349a3d8',
      ),
      'linux-arm64': actionlint(
        'linux_arm64',
        '325e971b6ba9bfa504672e29be93c24981eeb1c07576d730e9f7c8805afff0c6',
      ),
      'darwin-arm64': actionlint(
        'darwin_arm64',
        'aba9ced2dee8d27fecca3dc7feb1a7f9a52caefa1eb46f3271ea66b6e0e6953f',
      ),
    },
  },
  zizmor: {
    version: ZIZMOR,
    from: {
      'linux-x64': zizmor(
        'x86_64-unknown-linux-gnu',
        '3e6a301c7a820a2501915f5a9de8c0486da82bdec7965f068477538a98743d43',
      ),
      'linux-arm64': zizmor(
        'aarch64-unknown-linux-gnu',
        'aa487c792a7cbbe86e4f8dccd3b66de33b3b51813c090aaa0842d7ea08a3fc35',
      ),
      'darwin-arm64': zizmor(
        'aarch64-apple-darwin',
        '68516d45723aac36e9c87c47d56e8418009fcb919c6ceb44514d85b9d0c1c011',
      ),
    },
  },
} as const satisfies Record<string, PinnedTool>;

export type ToolName = keyof typeof PINNED_TOOLS;

type Env = Readonly<Record<string, string | undefined>>;

/** This machine as the pins name it; undefined where none is pinned. */
export const platform = (
  os: string = process.platform,
  arch: string = process.arch,
): Platform | undefined => PLATFORMS.find((p) => p === `${os}-${arch}`);

export const toolsDir = (env: Env = process.env): string =>
  env['LOL_TOOLS'] ?? join(env['HOME'] ?? '', '.cache', 'lol-tools');

/** Where bin/setup puts the pinned version of a tool. */
export const storedPath = (name: ToolName, env: Env = process.env): string =>
  join(toolsDir(env), `${name}-${PINNED_TOOLS[name].version}`);

export type Which = (name: string) => string | null;

/**
 * The program of the pinned version: the stored one, else one on PATH (`clang-format-19`, then
 * `clang-format`) that reports exactly it: a newer linter finds what CI's does not. Otherwise
 * refuse (75).
 */
export async function pinnedTool(
  runner: Runner,
  script: string,
  name: ToolName,
  { env = process.env, which = Bun.which }: { env?: Env; which?: Which } = {},
): Promise<string> {
  const stored = storedPath(name, env);
  if (existsSync(stored)) return stored;
  const { version } = PINNED_TOOLS[name];
  const onPath = which(`${name}-${version.split('.')[0]}`) ?? which(name);
  const reported = onPath === null ? '' : (await runner([onPath, '--version'])).stdout;
  if (onPath !== null && reported.split(/\s+/).includes(version)) return onPath;
  const found = onPath === null ? 'none on PATH' : 'another version on PATH';
  throw refuse(`${script}: ${name} ${version} is what CI grades with (${found}): bin/setup`);
}

/** The body of `url`; throws on any failure. */
export type Get = (url: string) => Promise<Uint8Array>;

const TRIES = 3;

const download: Get = async (url) => {
  const response = await fetch(url, { signal: AbortSignal.timeout(60_000) });
  if (!response.ok) throw new Error(`HTTP ${response.status}`);
  return new Uint8Array(await response.arrayBuffer());
};

/**
 * Fetches every tool of `tools` that is not stored yet, side by side: 3 tries each, its sum checked
 * before anything opens the archive, then one rename, so a cut run leaves no half a program.
 */
export async function fetchTools(
  runner: Runner,
  tools: Readonly<Record<string, PinnedTool>>,
  dir: string,
  get: Get = download,
  pauseMs = 2_000,
): Promise<void> {
  const here = platform();
  if (here === undefined)
    throw refuse(`pinned-tools: no linter is pinned for ${process.platform}-${process.arch}`);
  mkdirSync(dir, { recursive: true });
  const one = async (name: string, tool: PinnedTool): Promise<void> => {
    const label = `${name}-${tool.version}`;
    if (existsSync(join(dir, label))) return;
    const { url, sha256, member } = tool.from[here];
    let body: Uint8Array | undefined;
    for (let n = 1; body === undefined; n += 1) {
      try {
        body = await get(url);
      } catch (error) {
        const why = error instanceof Error ? error.message : String(error);
        if (n === TRIES) throw red(`pinned-tools: ${name} ${tool.version}: ${why}: ${url}`);
        await Bun.sleep(pauseMs * n);
      }
    }
    const got = new Bun.CryptoHasher('sha256').update(body).digest('hex');
    if (got !== sha256)
      throw red(
        `pinned-tools: ${name} ${tool.version}: ${url} has sha256 ${got}, which is not the pinned ${sha256}: nothing installed`,
      );
    const stage = mkdtempSync(join(dir, `.${label}-`));
    try {
      const archive = join(stage, 'archive');
      writeFileSync(archive, body);
      const open = url.endsWith('.whl')
        ? ['unzip', '-q', archive, member, '-d', stage]
        : ['tar', '-xzf', archive, '-C', stage, member];
      const opened = await runner(open);
      if (opened.code !== 0)
        throw red(`pinned-tools: ${name} ${tool.version}: ${opened.stderr.trim()}`);
      renameSync(join(stage, member), join(dir, label));
    } finally {
      rmSync(stage, { recursive: true, force: true });
    }
  };
  // Every one ends before the first failure is told: none is cut in its middle.
  const all = await Promise.allSettled(
    Object.entries(tools).map(([name, tool]) => one(name, tool)),
  );
  const failed = all.find((r) => r.status === 'rejected');
  if (failed !== undefined) throw failed.reason;
}
