// A server with a few files behind the stage: what the window makes, moves and throws away there is
// so, and git says of it what it would.
import { type ChangedFile, type FileList, MAX_FILE_BYTES } from '@web/protocol';
import { partNear } from '../../../packages/relay/dev/part-near';
import type { Driver } from './stage';

export interface Server {
  readonly root: string;
  /** What is in each file, by its path from the root. */
  readonly files: Map<string, string>;
  /** As the last commit has them; a file that is not in it is new. */
  readonly commit: Map<string, string>;
  /** From now on this is refused, with these words. */
  refuse(
    call: 'files.make' | 'files.move' | 'files.delete' | 'files.search' | 'put',
    code?: string,
  ): void;
  /** A file that is brought is half there, until the returned function is called. */
  hold(): () => void;
}

export const serve = (
  it: Driver,
  root: string,
  begin: Readonly<Record<string, string>>,
): Server => {
  const files = new Map(Object.entries(begin));
  const commit = new Map(files);
  const dirs = new Set<string>();
  let isHeld: Promise<void> | undefined;
  const refused = new Map<string, string>();
  const { answer, refuse } = it.stage();
  const nameOf = (path: string): string => path.slice(root.length + 1);
  const guard = (call: string): void => {
    const code = refused.get(call);
    if (code !== undefined) throw refuse({ code, message: `${call} was refused.` } as never);
  };
  const isIn = (dir: string, name: string): boolean => name === dir || name.startsWith(`${dir}/`);
  const written = new Map<string, { readonly text: string; readonly at: number }>();
  /** When it was last written: a test only says what is in it. `null` for none. */
  const atOf = (name: string): number | null => {
    const text = files.get(name);
    if (text === undefined) return null;
    const last = written.get(name);
    if (last?.text === text) return last.at;
    const at = (last?.at ?? 1000) + 1;
    written.set(name, { text, at });
    return at;
  };
  const versionOf = (name: string): string => `1-${atOf(name)}`;
  // Nobody here looks at what is no text: it is asked for the stamp.
  answer('files.bytes', ({ path }) => {
    const text = files.get(nameOf(path));
    if (text === undefined) throw refuse({ code: 'not_found', message: 'It is not there.' });
    return { bytes: '', size: text.length, stamp: versionOf(nameOf(path)) };
  });
  answer('files.list', ({ dir }): FileList => {
    const under = dir === root ? '' : `${nameOf(dir)}/`;
    const all = [...files.keys(), ...[...dirs].map((each) => `${each}/`)];
    const here = all.filter((name) => name.startsWith(under) && name !== under);
    const names = new Map(
      here.map((name) => {
        const [first = '', ...rest] = name.slice(under.length).split('/');
        return [first, rest.length > 0 ? ('dir' as const) : ('file' as const)];
      }),
    );
    const entries = [...names].map(([name, kind]) => ({ name, kind, size: 1 }));
    return {
      dir,
      entries: entries.toSorted(
        (a, b) => a.kind.localeCompare(b.kind) || a.name.localeCompare(b.name),
      ),
      more: false,
    };
  });
  answer('files.changed', ({ dir }) => {
    const changed = [...new Set([...files.keys(), ...commit.keys()])].flatMap(
      (name): readonly ChangedFile[] => {
        const [was, now] = [commit.get(name), files.get(name)];
        if (was === now) return [];
        const state = was === undefined ? 'new' : now === undefined ? 'gone' : 'changed';
        const at = atOf(name);
        return [
          {
            ...{ path: `${root}/${name}`, name, state },
            ...(at !== null && { at }),
          },
        ];
      },
    );
    const repo = {
      ...{ root, branch: 'main', commit: '1a2b3c4', upstream: null, ahead: 0, behind: 0 },
    };
    return dir.startsWith(root)
      ? { files: changed, more: false, repo }
      : { files: [], more: false };
  });
  answer('files.names', () => ({ names: [...files.keys()], more: false }));
  answer('files.read', ({ path, near }) => {
    const text = files.get(nameOf(path));
    if (text === undefined) throw refuse({ code: 'not_found', message: 'It is not there.' });
    const all = new TextEncoder().encode(text);
    if (near === undefined || all.length <= MAX_FILE_BYTES) return { text, stamp: `of ${text}` };
    const { bytes, part } = partNear(all, near);
    const shown = new TextDecoder().decode(bytes);
    return { text: shown, stamp: `of ${shown}`, part };
  });
  answer('files.write', ({ path, text, stamp }) => {
    if (stamp !== `of ${files.get(nameOf(path))}`) {
      throw refuse({ code: 'changed', message: 'The file has changed meanwhile.' });
    }
    files.set(nameOf(path), text);
    return { stamp: `of ${text}` };
  });
  answer('files.before', ({ path }) => ({ text: commit.get(nameOf(path)) ?? null }));
  answer('files.make', ({ path, kind }) => {
    guard('files.make');
    if (kind === 'file') files.set(nameOf(path), '');
    else dirs.add(nameOf(path));
    return null;
  });
  answer('files.move', ({ from, to }) => {
    guard('files.move');
    for (const [name, text] of [...files]) {
      if (!isIn(nameOf(from), name)) continue;
      files.delete(name);
      files.set(nameOf(to) + name.slice(nameOf(from).length), text);
    }
    return null;
  });
  answer('files.delete', ({ path, kind, seen }) => {
    guard('files.delete');
    if (![...files.keys(), ...dirs].some((name) => isIn(nameOf(path), name))) {
      throw refuse({ code: 'not_found', message: 'It is not there any more.' });
    }
    const isSeen = seen === undefined || seen === atOf(nameOf(path));
    if (!isSeen || files.has(nameOf(path)) !== (kind === 'file')) {
      throw refuse({ code: 'changed', message: 'It is another thing.' });
    }
    for (const name of [...files.keys()]) if (isIn(nameOf(path), name)) files.delete(name);
    return null;
  });
  it.stage().onPut(async (path, file, options) => {
    const name = nameOf(path);
    const isFolder =
      dirs.has(name) || [...files.keys()].some((each) => each.startsWith(`${name}/`));
    const look = (): void => {
      if (isFolder || (files.has(name) && options?.seen === undefined)) {
        throw refuse({ code: 'exists', message: 'Something of that name is there already.' });
      }
      if (files.has(name) && options?.seen !== versionOf(name)) {
        throw refuse({ code: 'changed', message: 'It is not what you saw any more.' });
      }
    };
    look();
    guard('put');
    const text = await file.text();
    options?.onProgress?.(Math.floor(file.size / 2));
    await isHeld;
    if (options?.signal?.aborted) throw refuse({ code: 'cancelled', message: 'It was given up.' });
    look();
    files.set(name, text);
  });
  answer('files.search', ({ text }) => {
    guard('files.search');
    const lines = [...files].flatMap(([name, all]) =>
      all.split('\n').flatMap((line, at) => {
        const from = line.indexOf(text);
        const places = [[from, from + text.length] as const];
        return from < 0 ? [] : [{ name, line: at + 1, text: line, at: places }];
      }),
    );
    return { lines, more: false };
  });
  return {
    root,
    files,
    commit,
    hold: () => {
      const { promise, resolve } = Promise.withResolvers<void>();
      isHeld = promise;
      return () => {
        isHeld = undefined;
        resolve();
      };
    },
    refuse: (call, code = 'exists') => {
      refused.set(call, code);
    },
  };
};
