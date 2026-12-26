// The folders of a box: which there are, a repo cloned into its place, a file put where an agent
// can read it.
import { type Dir, MAX_UPLOAD_BYTES } from '@web/protocol';
import { refuse } from '../problem';
import { MAX_PATH } from './read';
import cloneScript from './scripts/clone.sh' with { type: 'text' };
import common from './scripts/common.sh' with { type: 'text' };
import dirsScript from './scripts/dirs.sh' with { type: 'text' };
import uploadScript from './scripts/upload.sh' with { type: 'text' };
import type { Line } from './ssh/line';
import { nameOf } from './view';

type Runs = Pick<Line, 'run'>;

/** A phone sends slowly; one that stops altogether is let go by the relay before. */
const UPLOAD_MS = 60 * 60_000;
/** Some thousand folders. */
const MAX_DIRS = 512 * 1024;

/** The one used last first. */
export const listDirs = async (line: Runs, home: string): Promise<readonly Dir[]> => {
  const ran = await line.run(common + dirsScript, { max: MAX_DIRS });
  if (ran.code !== 0) throw refuse('box_failed', ran.err || 'The folders could not be read.');
  return ran.out
    .split('\0')
    .flatMap((entry) => {
      const [, at, branch, path] = /^(\d+) ([^\t]*)\t(.+)$/s.exec(entry) ?? [];
      if (path === undefined) return [];
      return [
        { path, name: nameOf(path, home), branch: branch || null, usedAt: Number(at) * 1000 },
      ];
    })
    .toSorted((a, b) => b.usedAt - a.usedAt || a.path.localeCompare(b.path));
};

/** `org/repo` as GitHub allows it; also out of the address of a page or a remote. */
export const repoName = (text: string): string => {
  const name = text
    .trim()
    .replace(/^(https:\/\/github\.com\/|git@github\.com:|github\.com\/)/i, '')
    .replace(/(\.git)?\/*$/, '');
  if (!/^[A-Za-z0-9][A-Za-z0-9-]*\/(?!\.{1,2}$)[A-Za-z0-9._-]+$/.test(name)) {
    throw refuse('invalid', 'This is no GitHub repo.', 'Type it as org/repo.');
  }
  return name;
};

export const cloneRepo = async (line: Runs, home: string, text: string): Promise<Dir> => {
  const repo = repoName(text);
  const ran = await line.run(cloneScript, { args: [repo], timeoutMs: 30 * 60_000 });
  if (ran.code !== 0) {
    if (/could not read Username|not found|Authentication failed|terminal prompts/i.test(ran.err)) {
      throw refuse(
        'no_repo',
        `GitHub does not show ${repo} to this server.`,
        'Check the name. For a private repo, sign the server in to GitHub first.',
      );
    }
    throw refuse('clone_failed', ran.err.split('\n').at(-1) || 'The clone did not work.');
  }
  const path = `${home === '/' ? '' : home}/workspace/${repo}`;
  const dirs = await listDirs(line, home);
  return dirs.find((dir) => dir.path === path) ?? { path, name: repo, branch: null, usedAt: 0 };
};

/** A name that is only a name: nothing hidden, no path, nothing an `@path` would end at. */
export const safeName = (name: string): string => {
  const base = name.replaceAll('\\', '/').split('/').at(-1) ?? '';
  const plain = base
    .normalize('NFC')
    .replace(/[^\p{L}\p{N}._-]+/gu, '-')
    .replace(/^[.-]+|[.-]+$/g, '');
  if (plain === '') return 'file';
  const dot = plain.lastIndexOf('.');
  const end = dot > 0 && plain.length - dot <= 12 ? plain.slice(dot) : '';
  // A file name has room for 255 bytes, and a letter may take four.
  return [...plain.slice(0, plain.length - end.length)].slice(0, 50).join('') + end;
};

/** `size` is known before: it goes on as it comes, and the box tells a cut upload from a whole one. */
export const putFile = async (
  line: Runs,
  session: string,
  name: string,
  body: ReadableStream<Uint8Array>,
  size: number,
): Promise<{ readonly path: string }> => {
  if (size > MAX_UPLOAD_BYTES) {
    throw refuse('too_big', `A file can have ${MAX_UPLOAD_BYTES / 1024 / 1024} MB at most.`);
  }
  const ran = await line.run(common + uploadScript, {
    args: [session, safeName(name), String(size)],
    input: body,
    timeoutMs: UPLOAD_MS,
  });
  if (/no space left/i.test(ran.err)) throw refuse('disk_full', 'The disk of the server is full.');
  if (ran.code !== 0) throw refuse('box_failed', ran.err || 'The file could not be written there.');
  if (ran.out.length > MAX_PATH) throw refuse('box_failed', 'The server did not say where it is.');
  return { path: ran.out };
};
