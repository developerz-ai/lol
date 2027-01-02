// The files of a scripted server: the same small repository in every folder, kept in memory. It can be
// changed in every way the page has, and an agent goes on changing it while somebody looks.
import { posix } from 'node:path';
import { MAX_FILE_BYTES, type Pr } from '@web/protocol';
import type { Files } from '../src/box/files';
import { refuse } from '../src/problem';
import { partNear } from './part-near';
import type { Bytes } from './samples/bytes';
import { type Held, ScriptedRepo } from './shop/repo';

const AGENT_MS = 20_000;

const made = new Map<Held, Promise<Bytes>>();
/** What is in one of them, text or not; those that are made are made once. */
const bytesOf = (held: Held): Promise<Bytes> => {
  if (typeof held === 'string') return Promise.resolve(new TextEncoder().encode(held));
  const bytes = made.get(held) ?? Promise.resolve(held());
  made.set(held, bytes);
  return bytes;
};

const textOf = async (held: Held): Promise<string> => {
  const bytes = await bytesOf(held);
  if (bytes.length > MAX_FILE_BYTES) throw refuse('too_big', 'This is too large.');
  return decoded(bytes);
};
const decoded = (bytes: Uint8Array): string => {
  if (bytes.includes(0)) throw refuse('not_text', 'This is no text.');
  return new TextDecoder().decode(bytes);
};
const stampOf = (text: string): string => new Bun.CryptoHasher('sha256').update(text).digest('hex');

const notSeen = (): ReturnType<typeof refuse> =>
  refuse('changed', 'It is not what you saw any more, so it was left as it is.');

/** The repo a path is in, else the path itself. */
const rootOf = (path: string): string => /^.*?\/workspace\/[^/]+\/[^/]+/.exec(path)?.[0] ?? path;

export interface ScriptedFiles extends Files {
  pr(dir: string, branch: string): Promise<Pr | null>;
}

export const scriptedFiles = (
  ready: () => void,
  home: string,
  /** Runs it after so long; unset where nothing goes on by itself. */
  later?: (millis: number, act: () => void) => void,
): ScriptedFiles => {
  const repos = new Map<string, ScriptedRepo>();
  const repoOf = (root: string): ScriptedRepo => {
    const known = repos.get(root);
    if (known !== undefined) return known;
    const repo = new ScriptedRepo(root);
    repos.set(root, repo);
    const goOn = (): void => {
      repo.goOn();
      later?.(AGENT_MS, goOn);
    };
    later?.(AGENT_MS, goOn);
    return repo;
  };
  const at = (path: string): { readonly repo: ScriptedRepo; readonly name: string } => {
    ready();
    const root = rootOf(path);
    return { repo: repoOf(root), name: path.slice(root.length + 1) };
  };
  const there = (path: string): Held => {
    const { repo, name } = at(path);
    const held = repo.get(name);
    if (held === undefined) throw refuse('not_found', 'It is not there any more.');
    return held;
  };
  const versionOf = async (path: string): Promise<string> => {
    const { repo, name } = at(path);
    return `1-${(await bytesOf(there(path))).length}-${repo.timeOf(name) ?? 0}`;
  };
  /** One thing in a repository, and not the repository or something above it. */
  const one = (path: string): ReturnType<typeof at> => {
    const place = at(path);
    if (`${home}/workspace/`.startsWith(path === '/' ? path : `${path}/`)) {
      throw refuse('not_allowed', 'That is the home folder, or what it is in.');
    }
    if (place.name !== '') return place;
    throw refuse(
      'not_allowed',
      'That is a whole repository, with all of its history.',
      'Do that in a terminal there.',
    );
  };
  return {
    list: async (dir) => {
      const { repo, name } = at(dir);
      const under = name === '' ? '' : `${name}/`;
      const files = repo.names(name).filter((each) => !each.includes('/'));
      const sizeOf = async (each: string): Promise<number> =>
        (await bytesOf(repo.get(under + each) ?? '')).length;
      if (!repo.isDir(name)) throw refuse('not_found', 'It is not there any more.');
      return {
        dir,
        entries: [
          ...repo.dirs(name).map((each) => ({ name: each, kind: 'dir', size: 4096 }) as const),
          ...(await Promise.all(
            files.map(
              async (each) => ({ name: each, kind: 'file', size: await sizeOf(each) }) as const,
            ),
          )),
        ],
        more: false,
      };
    },
    changed: async (dir) => at(dir).repo.changed(),
    before: async (path) => {
      const { repo, name } = at(path);
      const held = repo.before(name);
      return { text: held === undefined ? null : await textOf(held) };
    },
    make: async (path, kind) => {
      const { repo, name } = at(path);
      repo.make(name, kind);
    },
    put: async (path, body, _size, seen) => {
      const { repo, name } = at(path);
      const bytes = await new Response(body).bytes();
      const held = repo.get(name);
      if (held === undefined || seen === undefined) repo.make(name, 'file');
      else if ((await versionOf(path)) !== seen) throw notSeen();
      repo.set(name, async () => bytes);
      return { path };
    },
    move: async (from, to) => {
      const [{ repo, name }, place] = [one(from), at(to)];
      repo.move(name, place.repo, place.name);
    },
    delete: async (path, kind, seen) => {
      const { repo, name } = one(path);
      const isFile = repo.get(name) !== undefined;
      const isSeen =
        isFile === (kind === 'file') && (seen ?? repo.timeOf(name)) === repo.timeOf(name);
      if (repo.has(name) && !isSeen) throw notSeen();
      repo.delete(name);
    },
    restore: async (path, seen) => {
      const { repo, name } = at(path);
      const held = repo.get(name);
      const isSeen =
        seen === null
          ? !repo.has(name)
          : seen === (typeof seen === 'number' ? repo.timeOf(name) : stampOf(String(held)));
      // What the last commit has none of is told as that first.
      if (repo.before(name) !== undefined && !isSeen) throw notSeen();
      repo.restore(name);
    },
    search: async (dir, wanted) => {
      const { repo, name } = at(dir);
      return repo.search(name, wanted);
    },
    pr: async (dir, branch) => {
      const { repo } = at(dir);
      if (repo.branch !== branch)
        throw refuse('changed', 'Another branch is checked out there by now.');
      const [name = 'shop', org = 'acme'] = repo.root.split('/').toReversed();
      return {
        number: 45,
        title: 'Let a customer change an order after paying',
        url: `https://github.com/${org}/${name}/pull/45`,
        state: 'open',
        checks: 'running',
      };
    },
    find: async (dirs, paths) =>
      paths.map((path) => {
        const from = path.startsWith('~/') ? home : '/';
        const tries = /^~?\//.test(path)
          ? [posix.join(from, path.replace(/^~?\//, ''))]
          : dirs.flatMap((dir) => [posix.join(dir, path), posix.join(rootOf(dir), path)]);
        for (const each of tries) {
          const { repo, name } = at(each);
          if (repo.get(name) !== undefined) return { path: each, kind: 'file', root: repo.root };
          if (name !== '' && repo.isDir(name)) return { path: each, kind: 'dir', root: each };
        }
        return null;
      }),
    names: async (dir) => {
      const { repo, name } = at(dir);
      return { names: repo.names(name), more: false };
    },
    read: async (path, near) => {
      const all = await bytesOf(there(path));
      if (near === undefined || all.length <= MAX_FILE_BYTES) {
        const text = await textOf(there(path));
        return { text, stamp: stampOf(text) };
      }
      const { bytes, part } = partNear(all, near);
      const text = decoded(bytes);
      return { text, stamp: stampOf(text), part };
    },
    bytes: async (path, { at: from, length }) => {
      const bytes = await bytesOf(there(path));
      const part = Buffer.from(bytes.subarray(from, from + length)).toString('base64');
      return { bytes: part, size: bytes.length, stamp: await versionOf(path) };
    },
    write: async (path, text, stamp) => {
      const { repo, name } = at(path);
      const was = await textOf(there(path));
      // Another save may have gone through while this one read it.
      const held = repo.get(name);
      if (stampOf(typeof held === 'string' ? held : was) !== stamp) {
        throw refuse('changed', 'The file has changed on the server meanwhile.');
      }
      repo.set(name, text);
      return { stamp: stampOf(text) };
    },
  };
};
