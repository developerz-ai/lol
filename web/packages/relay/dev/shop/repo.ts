// One repository of a scripted server, in memory: what its last commit has, what is there now, and what
// git would say of the difference.
import type { ChangedFile, ChangedFiles, FoundLine, FoundLines, Repo } from '@web/protocol';
import { MOST_LINES } from '@web/protocol';
import { patternOf, type Wanted } from '../../src/box/find';
import { refuse } from '../../src/problem';
import type { Bytes } from '../samples/bytes';
import { HOSTILE } from '../samples/hostile';
import { SAMPLES } from '../samples/make';
import { COMMIT, NOW, RENAMED, TURNS } from './texts';

type Make = () => Bytes | Promise<Bytes>;
export type Held = string | Make;

const BYTES: Readonly<Record<string, Make>> = { ...SAMPLES, ...HOSTILE };
const HOUR = 3_600_000;

const linesOf = (text: string): string[] =>
  text === '' ? [] : text.split('\n').slice(0, text.endsWith('\n') ? -1 : undefined);

/** How many lines are only in the one, and only in the other. */
const linesBetween = (was: string, now: string): readonly [added: number, removed: number] => {
  const [before, after] = [linesOf(was), linesOf(now)];
  while (before.length > 0 && after.length > 0 && before[0] === after[0]) {
    before.shift();
    after.shift();
  }
  while (before.length > 0 && after.length > 0 && before.at(-1) === after.at(-1)) {
    before.pop();
    after.pop();
  }
  // How many lines both have in the same order: for each line of the one, up to each of the other.
  let row = after.map(() => 0);
  for (const line of before) {
    const above = row;
    let left = 0;
    row = above.map((up, at) => {
      left = Math.max(left, up, after[at] === line ? (above[at - 1] ?? 0) + 1 : 0);
      return left;
    });
  }
  const both = row.at(-1) ?? 0;
  return [after.length - both, before.length - both];
};

export class ScriptedRepo {
  private readonly commit = new Map<string, Held>(Object.entries({ ...COMMIT, ...BYTES }));
  private readonly now = new Map<string, Held>(Object.entries({ ...NOW, ...BYTES }));
  private readonly times = new Map<string, number>();
  /** Folders with nothing in them. */
  private readonly empty = new Set<string>();
  private readonly renamed = new Map(RENAMED);
  private turn = 0;

  readonly branch = 'feat/refund-reasons';

  constructor(readonly root: string) {
    const began = Date.now() - HOUR;
    for (const [at, name] of Object.keys(NOW).entries()) this.times.set(name, began + at * 60_000);
  }

  get(name: string): Held | undefined {
    return this.now.get(name);
  }

  set(name: string, held: Held): void {
    this.now.set(name, held);
    this.times.set(name, Date.now());
  }

  /** All files under a folder, `''` for the root, from there. */
  names(dir: string): readonly string[] {
    const under = dir === '' ? '' : `${dir}/`;
    return [...this.now.keys()]
      .filter((name) => name.startsWith(under))
      .map((name) => name.slice(under.length))
      .sort();
  }

  /** The folders right in a folder. */
  dirs(dir: string): readonly string[] {
    const under = dir === '' ? '' : `${dir}/`;
    const empty = [...this.empty].filter((name) => name.startsWith(under));
    const all = [...this.names(dir), ...empty.map((name) => `${name.slice(under.length)}/`)];
    const first = all.filter((name) => name.includes('/')).map((name) => name.split('/')[0] ?? '');
    return [...new Set(first)].sort();
  }

  isDir(name: string): boolean {
    return (
      name === '' || this.empty.has(name) || this.dirs(name).length + this.names(name).length > 0
    );
  }

  has(name: string): boolean {
    return this.now.has(name) || this.isDir(name);
  }

  /** A name for something new: not taken, and no file has the name of a folder on the way. */
  private free(name: string): void {
    if (this.has(name)) throw refuse('exists', 'Something of that name is there already.');
    const parts = name.split('/');
    for (let at = 1; at < parts.length; at += 1) {
      if (!this.now.has(parts.slice(0, at).join('/'))) continue;
      throw refuse('exists', 'One of the folders on the way there is a file.');
    }
  }

  make(name: string, kind: 'file' | 'dir'): void {
    this.free(name);
    if (kind === 'file') this.set(name, '');
    else this.empty.add(name);
  }

  /** Takes a file or a folder out, with all that is in it; what it was in stays. */
  private take(name: string): {
    readonly files: readonly (readonly [string, Held])[];
    readonly dirs: readonly string[];
  } {
    if (!this.has(name)) throw refuse('not_found', 'It is not there any more.');
    const isIn = (one: string): boolean => one === name || one.startsWith(`${name}/`);
    const files = [...this.now].filter(([one]) => isIn(one));
    const dirs = [...this.empty].filter(isIn);
    if (dirs.length === 0 && !this.now.has(name) && files.length === 0) dirs.push(name);
    for (const [one] of files) {
      this.now.delete(one);
      this.renamed.delete(one);
    }
    for (const one of dirs) this.empty.delete(one);
    const above = name.split('/').slice(0, -1).join('/');
    if (above !== '' && !this.isDir(above)) this.empty.add(above);
    const rest = (one: string): string => one.slice(name.length);
    return { files: files.map(([one, held]) => [rest(one), held]), dirs: dirs.map(rest) };
  }

  delete(name: string): void {
    this.take(name);
  }

  move(name: string, into: ScriptedRepo, to: string): void {
    if (!this.has(name)) throw refuse('not_found', 'It is not there any more.');
    into.free(to);
    if (into === this && to.startsWith(`${name}/`)) {
      throw refuse('not_allowed', 'A folder cannot be moved into itself.');
    }
    const { files, dirs } = this.take(name);
    for (const [rest, held] of files) into.set(to + rest, held);
    for (const rest of dirs) into.empty.add(to + rest);
  }

  restore(name: string): void {
    const held = this.commit.get(name);
    if (held === undefined) throw refuse('not_found', 'It is not there any more.');
    this.set(name, held);
  }

  /** When it was last written; unset when it is gone. */
  timeOf(name: string): number | undefined {
    return this.now.has(name) ? this.times.get(name) : undefined;
  }

  before(name: string): Held | undefined {
    return this.commit.get(name);
  }

  private repo(): Repo {
    const { branch } = this;
    return {
      root: this.root,
      branch,
      commit: '4f2c9ae',
      upstream: `origin/${branch}`,
      ahead: 2,
      behind: 0,
    };
  }

  /** As git has them: what it knows by name, and then what is new to it. */
  changed(): ChangedFiles {
    const old = new Set(this.renamed.values());
    const known = [...new Set([...this.commit.keys(), ...this.renamed.keys()])].sort();
    const added = this.names('').filter(
      (name) => !this.commit.has(name) && !this.renamed.has(name),
    );
    const files = [...known, ...added].flatMap((name): readonly ChangedFile[] => {
      const was = this.renamed.get(name);
      const [before, now] = [this.commit.get(was ?? name), this.now.get(name)];
      if (before === now || (old.has(name) && now === undefined)) return [];
      const [path, at] = [`${this.root}/${name}`, this.timeOf(name)];
      const lines =
        typeof (before ?? '') === 'string' && typeof (now ?? '') === 'string'
          ? linesBetween((before as string) ?? '', (now as string) ?? '')
          : undefined;
      return [
        {
          ...{ path, name },
          state: now === undefined ? 'gone' : before === undefined ? 'new' : 'changed',
          ...(was === undefined ? {} : { was }),
          ...(lines === undefined ? {} : { added: lines[0], removed: lines[1] }),
          ...(at === undefined ? {} : { at }),
        },
      ];
    });
    return { files, more: false, repo: this.repo() };
  }

  search(dir: string, wanted: Wanted): FoundLines {
    let pattern: RegExp;
    try {
      pattern = new RegExp(patternOf(wanted), wanted.isCase ? 'gu' : 'giu');
    } catch (thrown) {
      throw refuse('invalid', `This is no pattern: ${(thrown as Error).message}.`);
    }
    const under = dir === '' ? '' : `${dir}/`;
    const lines = this.names(dir).flatMap((name): readonly FoundLine[] => {
      const held = this.now.get(under + name);
      if (typeof held !== 'string') return [];
      return held.split('\n').flatMap((text, at) => {
        const finds = [...text.matchAll(pattern)];
        if (finds.length === 0) return [];
        const places = finds.map(({ index, 0: find }) => [index, index + find.length] as const);
        return [{ name, line: at + 1, text, at: places.filter(([from, to]) => from < to) }];
      });
    });
    return { lines: lines.slice(0, MOST_LINES), more: lines.length > MOST_LINES };
  }

  /** The agent there writes a file once more, unless somebody has deleted it. */
  goOn(): void {
    const [name, edit] = TURNS[this.turn % TURNS.length] ?? [];
    this.turn += 1;
    const text = name === undefined ? undefined : this.now.get(name);
    if (name !== undefined && edit !== undefined && typeof text === 'string')
      this.set(name, edit(text));
  }
}
