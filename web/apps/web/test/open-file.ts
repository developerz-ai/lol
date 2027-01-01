// The files window with one file open, on a stage: what the server and git have of it is in `world`,
// and the parts of the window that a person looks at, or presses, have their names here.
import { afterAll, afterEach, beforeAll } from '@ultimat3/testing';
import { type ChangedFile, EMPTY_STAMP, MAX_FILE_BYTES } from '@web/protocol';
import { partNear } from '../../../packages/relay/dev/part-near';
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
  isOldRelay: boolean;
  /** It is there or not, whatever git said of it the last time. */
  isGone: boolean;
  isBack: boolean;
  isFull: boolean;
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
    isOldRelay: false,
    isGone: false,
    isBack: false,
    isFull: false,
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
  const marks = () => it.page().all('dialog [data-file] ul [data-kind]');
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
  const stamp = (): string | null => {
    const isGone = world.isGone || (world.change?.state === 'gone' && !world.isBack);
    if (isGone) return null;
    return world.now === '' ? EMPTY_STAMP : `of ${world.now}`;
  };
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
    it.stage().answer('files.read', async ({ near }) => {
      const got = { text: world.now, stamp: stamp() ?? '' };
      const isThere = stamp() !== null;
      const all = new TextEncoder().encode(world.now);
      // It is of the moment it was asked for, however long it takes.
      await world.late;
      if (!isThere) {
        throw it.stage().refuse({ code: 'not_found', message: 'It is not there any more.' });
      }
      if (all.length > MAX_FILE_BYTES) {
        if (near === undefined || world.isOldRelay) {
          throw it
            .stage()
            .refuse({ code: 'too_big', message: 'This shows files of up to 256 KB.' });
        }
        const { bytes, part } = partNear(all, near);
        const text = new TextDecoder().decode(bytes);
        return { text, stamp: `of ${part.from} ${text}`, part };
      }
      return got;
    });
    it.stage().answer('files.before', () => {
      if (world.isOldRelay) throw it.stage().refuse({ code: 'invalid', message: 'What is that?' });
      return { text: world.was };
    });
    it.stage().answer('files.make', () => {
      if (stamp() !== null) {
        throw it.stage().refuse({ code: 'exists', message: 'Something of that name is there.' });
      }
      [world.now, world.isGone, world.isBack] = ['', false, true];
      return null;
    });
    it.stage().answer('files.write', async ({ text, stamp: from }) => {
      await world.slow;
      if (stamp() === null) {
        throw it.stage().refuse({ code: 'not_found', message: 'It is not there any more.' });
      }
      if (world.isFull) {
        throw it.stage().refuse({ code: 'disk_full', message: 'The disk of the server is full.' });
      }
      if (from !== stamp()) {
        throw it.stage().refuse({ code: 'changed', message: 'The file has changed meanwhile.' });
      }
      world.now = text;
      // Written by now: git says so when it is asked.
      if (world.change?.state === 'gone')
        world.change = { ...world.change, state: 'changed', at: 9 };
      return { stamp: stamp() ?? '' };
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
