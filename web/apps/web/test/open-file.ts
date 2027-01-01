// The files window with one file open, on a stage: what the server and git have of it is in `world`,
// and the parts of the window that a person looks at, or presses, have their names here.
import { afterAll, afterEach, beforeAll } from '@ultimat3/testing';
import type { ChangedFile } from '@web/protocol';
import { type FakeField, fakeField } from './fake-field';
import { FakeObserver } from './fake-observer';
import type { Driver } from './stage';

export const DIR = '/home/me/shop';
export const PATH = `${DIR}/src/a.ts`;

/** What this browser tab keeps. */
const tab = new Map<string, string>();
const later = globalThis.setTimeout;
export const browserOfFile = {
  // Git is asked every four seconds.
  setTimeout: (run: () => void, ms?: number) => later(run, ms === 4000 ? 5 : ms),
  IntersectionObserver: FakeObserver,
  InputEvent: Event,
  location: { href: 'https://lol.example.com/deck' },
  sessionStorage: {
    getItem: (key: string) => tab.get(key) ?? null,
    setItem: (key: string, value: string) => void tab.set(key, value),
  },
  getComputedStyle: () => ({ lineHeight: '20px', getPropertyValue: () => '' }),
};

export const WAS = 'const a = 1;\nold();\nconst b = 2;\ngone();\nconst c = 3;\n';
export const NOW = 'const a = 1;\nmine();\nconst b = 2;\nconst c = 3;\nmore();\n';

interface World {
  /** On the disk, and in the last commit. */
  now: string;
  was: string | null;
  /** What git says of it. */
  change: ChangedFile | undefined;
  commit: string;
  /** There, although git says that it is gone. */
  isThere: boolean;
  /** Of a third text, whatever git has told so far. */
  isStagedApart: boolean;
  isOldRelay: boolean;
  /** Until then nothing is read, or written. */
  late: Promise<void> | undefined;
  slow: Promise<void> | undefined;
  /** Whether `execCommand` does anything. */
  hasCommands: boolean;
}

const FRESH: World = {
  ...{
    now: NOW,
    was: WAS,
    change: undefined,
    commit: 'c',
    isThere: false,
    isStagedApart: false,
    isOldRelay: false,
  },
  ...{ late: undefined, slow: undefined, hasCommands: true },
};

export const openFile = (it: Driver) => {
  const world = { ...FRESH };
  let takeAway: () => void;
  beforeAll(() => {
    takeAway = fakeField(it, () => world.hasCommands);
  });
  afterAll(() => takeAway());

  const field = () => it.page().find('dialog textarea') as unknown as FakeField | null;
  /** After what stood there before, where that is open. */
  const code = (): string => it.page().all('dialog pre').at(-1)?.textContent ?? '';
  const head = (): string => it.text('dialog [data-file] header');
  const view = () =>
    it.page().find('dialog section section') as unknown as { scrollTop: number } | null;
  /** `|` is the caret. */
  const drawn = (): string => {
    const { value = '', selectionStart: at = 0 } = field() ?? {};
    return `${value.slice(0, at)}|${value.slice(at)}`;
  };
  const caret = (at: number, to = at): void => {
    Object.assign(field() ?? {}, { selectionStart: at, selectionEnd: to });
  };
  const press = (key: string, more: object = {}) => it.key('dialog textarea', key, { ...more });
  /** To the whole window, as the browser has it first. */
  const hold = async (key: string, more: object = {}): Promise<boolean> => {
    const event = new Event('keydown', { cancelable: true });
    const none = { altKey: false, ctrlKey: false, metaKey: false, shiftKey: false, code: '' };
    dispatchEvent(Object.assign(event, { key, ...none, ...more }));
    await it.settle();
    return event.defaultPrevented;
  };
  const marks = () => it.page().all('dialog [data-file] ul button');
  const kinds = (): readonly string[] => marks().map((one) => one.getAttribute('data-kind') ?? '');
  const panel = () => it.page().find('dialog section section section');
  const ask = (name: string): number => it.asked(name).length;
  /** The ways to look at it that are offered. */
  const ways = (): readonly string[] =>
    it
      .page()
      .all('dialog [data-file] fieldset button')
      .map((one) => one.textContent);
  const state = (state: ChangedFile['state'], more: Partial<ChangedFile> = {}): ChangedFile => ({
    ...{ path: PATH, name: 'src/a.ts', state, at: 1 },
    ...more,
  });
  /** Of what is on the disk, `null` for nothing. */
  const stamp = (): string | null =>
    world.change?.state === 'gone' && !world.isThere ? null : `of ${world.now}`;
  const open = async (more: object = {}): Promise<void> => {
    await it.until(() => it.stage().deck.session('home/9') !== undefined);
    const box = it.stage().deck.session('home/9')?.box ?? '';
    const branch = { branch: 'main', upstream: null, ahead: 0, behind: 0 };
    it.stage().answer('files.changed', () => ({
      files: world.change === undefined ? [] : [world.change],
      more: false,
      ...(world.isOldRelay ? {} : { repo: { root: DIR, commit: world.commit, ...branch } }),
    }));
    it.stage().answer('files.list', ({ dir }) => ({
      dir,
      entries: [{ name: 'src', kind: 'dir', size: 1 }],
      more: false,
    }));
    it.stage().answer('files.names', () => ({ names: ['src/a.ts'], more: false }));
    it.stage().answer('files.read', async () => {
      const got = { text: world.now, stamp: `of ${world.now}` };
      const isThere = stamp() !== null;
      // It is of the moment it was asked for, however long it takes.
      await world.late;
      if (!isThere) {
        throw it.stage().refuse({ code: 'not_found', message: 'It is not there any more.' });
      }
      return got;
    });
    it.stage().answer('files.before', () => {
      if (world.isOldRelay) throw it.stage().refuse({ code: 'invalid', message: 'What is that?' });
      return { text: world.was };
    });
    it.stage().answer('files.write', async ({ text, stamp: from }) => {
      await world.slow;
      if (from !== stamp()) {
        throw it.stage().refuse({ code: 'changed', message: 'The file has changed meanwhile.' });
      }
      world.now = text;
      return { stamp: `of ${world.now}` };
    });
    it.stage().answer('files.restore', ({ seen, isStagedToo }) => {
      if (seen !== stamp() || (world.isStagedApart && isStagedToo !== true)) {
        throw it.stage().refuse({ code: 'changed', message: 'It is another one by now.' });
      }
      world.now = world.was ?? '';
      world.change = undefined;
      return null;
    });
    const at = { path: PATH, kind: 'file', root: DIR, ...more } as const;
    it.stage().nav.open({ name: 'files', box, of: 'home/9', dir: DIR, at });
    await it.until(() => it.page().find('dialog [data-file]') !== null);
  };
  const read = async (): Promise<void> => {
    await open();
    await it.until(() => code() === world.now);
  };
  const edit = async (): Promise<void> => {
    await read();
    await it.press('Edit');
    await it.until(() => field() !== null);
  };
  /** An agent, or a commit: git says so when it is asked the next time. */
  const tell = async (next: ChangedFile | undefined, text = world.now): Promise<void> => {
    [world.change, world.now] = [next, text];
    const asked = ask('files.changed');
    await it.until(() => ask('files.changed') > asked);
    await it.settle();
  };

  afterEach(async () => {
    it.stage().nav.close();
    await it.settle();
    tab.clear();
    Object.assign(world, FRESH);
    FakeObserver.isOff = false;
  });

  return Object.assign(world, {
    ...{ ask, caret, code, drawn, edit, field, head, hold, kinds, marks },
    ...{ open, panel, press, read, state, tell, view, ways },
  });
};
