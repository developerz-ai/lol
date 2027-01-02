// A file in the window, as it is meant and as it is written: which of the two is there first, and
// what the viewers are given. What they draw is not here: their script is one that says what it got.
import { afterAll, afterEach, beforeAll } from 'bun:test';
import { mkdtemp, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { expect, test } from '@ultimat3/testing';
import type { ChangedFile } from '@web/protocol';
import { type Driver, describeStage } from '../../../../test/stage';
import type { LookProps } from './contract';

const tab = new Map<string, string>();
let isUp = true;
let isEmpty = false;
let state: ChangedFile['state'] | undefined;
let shown: LookProps | undefined;
const ended: string[] = [];

/** The script of the viewers, in a folder of its own: it hands on what it is mounted with. */
let folder = '';
beforeAll(async () => {
  folder = await mkdtemp(join(tmpdir(), 'lol-look-'));
  await Bun.write(
    join(folder, 'look.js'),
    'export const mount = (_, props) => globalThis.lolLook(props);',
  );
});
afterAll(() => rm(folder, { recursive: true }));

const globals = {
  lolLook: (props: LookProps) => {
    shown = props;
    return () => {
      ended.push(props.path);
      shown = undefined;
    };
  },
  sessionStorage: {
    getItem: (key: string) => tab.get(key) ?? null,
    setItem: (key: string, value: string) => void tab.set(key, value),
  },
  getComputedStyle: () => ({ lineHeight: '20px', getPropertyValue: () => '' }),
  fetch: async (address: string) => {
    if (!isUp) throw new TypeError('Failed to fetch');
    expect(address).toBe('/deck/files/look');
    return new Response(`<div data-x-entry="/islands/..${folder}/look.js"></div>`);
  },
};

const DIR = '/home/me/shop';
const NAMES = ['README.md', 'logo.svg', 'photo.png', 'data.bin', 'main.ts', 'other.md', 'lfs.png'];

const panes = (it: Driver): void => {
  const code = () => it.page().find('dialog pre')?.textContent ?? '';
  const open = async (at?: {
    readonly path: string;
    readonly line?: number;
    readonly isChange?: boolean;
  }): Promise<void> => {
    await it.until(() => it.stage().deck.session('home/9') !== undefined);
    const box = it.stage().deck.session('home/9')?.box ?? '';
    const name = 'README.md';
    it.stage().answer('files.changed', () => ({
      files: state === undefined ? [] : [{ path: `${DIR}/${name}`, name, state, at: 1 }],
      more: false,
      repo: { root: DIR, branch: 'main', commit: 'c', upstream: null, ahead: 0, behind: 0 },
    }));
    it.stage().answer('files.before', () => ({ text: 'text before\n' }));
    it.stage().answer('files.names', () => ({ names: NAMES, more: false }));
    it.stage().answer('files.list', ({ dir }) => ({
      dir,
      entries: NAMES.map((name) => ({ name, kind: 'file', size: 1 }) as const),
      more: false,
    }));
    it.stage().answer('files.read', ({ path }) => {
      if (path.endsWith('.bin')) throw it.stage().refuse({ code: 'not_text', message: 'No text.' });
      return { text: isEmpty ? '' : `text of ${path}`, stamp: '1' };
    });
    it.stage().answer('files.bytes', ({ path, at, length }) => {
      if (path.endsWith('gone.png')) {
        throw it.stage().refuse({ code: 'not_found', message: 'It is not there.' });
      }
      if (isEmpty) return { bytes: '', size: 0, stamp: '1' };
      return { bytes: btoa(`${at}+${length}`), size: 9, stamp: '1' };
    });
    const place = at === undefined ? {} : { at: { ...at, kind: 'file', root: DIR } as const };
    it.stage().nav.open({ name: 'files', box, of: 'home/9', dir: DIR, ...place });
    await it.until(() => it.button('README.md') !== undefined);
  };
  const isDrawn = (name: string) => () => shown?.path === `${DIR}/${name}`;
  const pressed = (words: string) => it.button(words)?.getAttribute('aria-pressed');
  afterEach(async () => {
    it.stage().nav.close();
    await it.settle();
    tab.clear();
    [isUp, isEmpty, state] = [true, false, undefined];
  });

  // Before the others: a script that came is kept for good.
  test('a script that does not come is said, and asked for again', async () => {
    isUp = false;
    await open();
    await it.press('photo.png');
    await it.until(() => it.text('dialog').includes('did not load'));
    isUp = true;
    await it.press('Try again');
    await it.until(isDrawn('photo.png'));
    expect(it.text('dialog')).not.toContain('did not load');
  });

  test('a document is rendered first, and its text is one press away, for the next one too', async () => {
    await open();
    await it.press('README.md');
    await it.until(isDrawn('README.md'));
    expect([pressed('Rendered'), pressed('Source'), code()]).toEqual(['true', 'false', '']);
    await it.press('Source');
    await it.until(() => code() === `text of ${DIR}/README.md`);
    expect([pressed('Rendered'), pressed('Source'), ended.at(-1)]).toEqual([
      'false',
      'true',
      `${DIR}/README.md`,
    ]);
    // Pressed again it stays.
    await it.press('Source');
    expect(code()).not.toBe('');
    // Kept for its kind, and for no other.
    await it.press('other.md');
    await it.until(() => code() === `text of ${DIR}/other.md`);
    await it.press('logo.svg');
    await it.until(isDrawn('logo.svg'));
    await it.press('README.md');
    await it.until(() => code() !== '');
    await it.press('Rendered');
    await it.until(isDrawn('README.md'));
    await it.press('other.md');
    await it.until(isDrawn('other.md'));
  });

  test('a document that has changed is looked at in three ways', async () => {
    state = 'changed';
    await open({ path: `${DIR}/README.md` });
    await it.until(isDrawn('README.md'));
    const ways = () => it.page().find('dialog [data-file] fieldset')?.textContent;
    await it.until(() => ways() === 'RenderedSourceChanges');
    it.page().fire(it.page().all('dialog [data-file] fieldset button')[2] as never, 'click');
    await it.until(() => it.text('dialog [data-file]').includes('text before'));
    expect(shown).toBeUndefined();
    await it.press('Rendered');
    await it.until(isDrawn('README.md'));
    // Changes are looked at once: they are not how somebody reads files of this kind.
    expect(tab.get('lol.files.source')?.trim() ?? '').toBe('');
  });

  test('opened from the list of what has changed it begins with that, and one that is gone has no more', async () => {
    state = 'changed';
    await open({ path: `${DIR}/README.md`, isChange: true });
    await it.until(() => it.text('dialog [data-file]').includes('text before'));
    expect(shown).toBeUndefined();
    it.stage().nav.close();
    await it.settle();
    state = 'gone';
    await open({ path: `${DIR}/README.md` });
    await it.until(() => it.text('dialog [data-file]').includes('text before'));
    expect([shown, it.page().find('dialog [data-file] fieldset')]).toEqual([undefined, null]);
  });

  test('one with nothing in it yet is there to be written, whatever it is going to be', async () => {
    isEmpty = true;
    const field = () => it.page().find('dialog textarea');
    for (const name of ['README.md', 'logo.svg']) {
      await open({ path: `${DIR}/${name}` });
      await it.until(isDrawn(name));
      // The first thing the viewers do.
      await shown?.read(`${DIR}/${name}`, { at: 0, length: 1 });
      await it.until(() => field() !== null);
      expect([pressed('Source'), document.activeElement === (field() as never)]).toEqual([
        ...(['true', true] as const),
      ]);
      // Who wants to see it rendered does.
      await it.press('Rendered');
      await it.until(isDrawn(name));
      await shown?.read(`${DIR}/${name}`, { at: 0, length: 1 });
      await it.settle();
      expect(pressed('Rendered')).toBe('true');
      it.stage().nav.close();
      await it.settle();
    }
    // Nobody has chosen how to read others of the kind.
    isEmpty = false;
    await open({ path: `${DIR}/other.md` });
    await it.until(isDrawn('other.md'));
    // A file beside it that a document asks for says nothing of the document.
    isEmpty = true;
    await shown?.read(`${DIR}/photo.png`, { at: 0, length: 1 });
    await it.settle();
    expect(field()).toBeNull();
  });

  test('a line that is asked for is one of the source, whatever was chosen', async () => {
    await open({ path: `${DIR}/README.md`, line: 42 });
    await it.until(() => code() !== '');
    expect(pressed('Source')).toBe('true');
    // From there to the rendered one, and by a link in it to a line of another file.
    await it.press('Rendered');
    await it.until(isDrawn('README.md'));
    shown?.go(`${DIR}/other.md`, 3);
    await it.until(() => code() === `text of ${DIR}/other.md`);
  });

  test('a picture has no text to go to, and is read by its parts', async () => {
    await open();
    await it.press('photo.png');
    await it.until(isDrawn('photo.png'));
    expect(it.button('Source')).toBeUndefined();
    const path = `${DIR}/photo.png`;
    expect(await shown?.read(path, { at: 5, length: 7, stamp: '1' })).toMatchObject({
      bytes: btoa('5+7'),
    });
    expect(it.asked('files.bytes').at(-1)).toMatchObject({ path, at: 5, length: 7, stamp: '1' });
    expect(await shown?.read(`${DIR}/gone.png`, { at: 0, length: 1 })).toMatchObject({
      why: { code: 'not_found' },
    });
    // On a phone the tree comes back.
    it.page().fire('dialog [data-file] header button', 'click');
    await it.until(() => shown === undefined);
  });

  test('what turns out to be no text is said by the viewers, and source code never asks them', async () => {
    await open();
    await it.press('main.ts');
    await it.until(() => code() !== '');
    expect([it.button('Source'), shown]).toEqual([undefined, undefined]);
    await it.press('data.bin');
    await it.until(isDrawn('data.bin'));
    expect(it.button('Source')).toBeUndefined();
  });

  test('a text that an older relay does not give is left to the viewers, with the relay’s words', async () => {
    await open();
    it.stage().answer('files.read', () => {
      throw it.stage().refuse({ code: 'too_big', message: 'Files of up to 256 KB.' });
    });
    await it.press('main.ts');
    await it.until(isDrawn('main.ts'));
    expect(shown?.tooLarge).toBe('Files of up to 256 KB.');
    // And so is one that has a picture of itself, whichever way one came to it.
    await it.press('README.md');
    await it.until(isDrawn('README.md'));
    await it.press('Source');
    await it.until(() => it.asked('files.read').length > 1 && isDrawn('README.md')());
    it.stage().answer('files.read', () => {
      throw it.stage().refuse({ code: 'not_text', message: 'No text.' });
    });
    await it.press('data.bin');
    await it.until(isDrawn('data.bin'));
    expect(shown?.tooLarge).toBeUndefined();
  });

  test('text under the name of a picture is read as text, and asked for no more than once', async () => {
    await open();
    await it.press('lfs.png');
    await it.until(isDrawn('lfs.png'));
    shown?.onText?.();
    await it.until(() => code() === `text of ${DIR}/lfs.png`);
    expect(it.button('Source')).toBeUndefined();
    // One the server does not take for text either stays with the viewers.
    it.stage().answer('files.read', () => {
      throw it.stage().refuse({ code: 'too_big', message: 'Too large.' });
    });
    await it.press('photo.png');
    await it.until(isDrawn('photo.png'));
    shown?.onText?.();
    await it.until(() => ended.at(-1) === `${DIR}/photo.png` && isDrawn('photo.png')());
    expect(shown?.onText).toBeUndefined();
  });

  test('the switch leaves the keys in what it has brought', async () => {
    await open();
    await it.press('README.md');
    await it.until(isDrawn('README.md'));
    const focused = () => document.activeElement;
    const focus = (words: string) =>
      (it.button(words) as { focus?(): void } | undefined)?.focus?.();
    focus('Source');
    await it.press('Source');
    await it.until(() => code() !== '');
    expect(['PRE', 'SECTION']).toContain(focused()?.nodeName ?? '');
    focus('Rendered');
    await it.press('Rendered');
    await it.until(isDrawn('README.md'));
    expect(focused()?.hasAttribute('data-file')).toBe(true);
    expect(shown?.focus).toBe(true);
    // Whoever has the keys elsewhere keeps them.
    focus('main.ts');
    const before = focused();
    await it.press('Source');
    await it.until(() => code() !== '');
    expect(focused()).toBe(before);
  });

  test('what was typed and not saved is there before what is rendered', async () => {
    await open();
    await it.press('README.md');
    await it.press('Source');
    await it.until(() => it.button('Edit') !== undefined);
    await it.press('Edit');
    await it.type('dialog textarea', 'mine');
    await it.type('dialog textarea', 'mine, für dich');
    await it.press('Rendered');
    await it.until(isDrawn('README.md'));
    expect(it.text('dialog [data-file] header')).toContain('Not saved');
    // It is rendered as it was typed, and what it shows beside that is the server's.
    const asked = it.asked('files.bytes').length;
    const all = new TextEncoder().encode('mine, für dich');
    const part = (at: number, length: number): string =>
      btoa(String.fromCharCode(...all.subarray(at, at + length)));
    for (const [at, length] of [
      [0, 100],
      [6, 3],
    ] as const) {
      expect(await shown?.read(`${DIR}/README.md`, { at, length })).toMatchObject({
        ...{ bytes: part(at, length), size: all.length },
      });
    }
    expect(it.asked('files.bytes')).toHaveLength(asked);
    expect(await shown?.read(`${DIR}/photo.png`, { at: 0, length: 1 })).toMatchObject({
      bytes: btoa('0+1'),
    });
    await it.press('main.ts');
    await it.until(() => code() !== '');
    expect(it.text('dialog [data-file] header')).not.toContain('Not saved');
    await it.press('README.md');
    await it.until(() => it.text('dialog').includes('Not saved'));
    await it.type('dialog textarea', `text of ${DIR}/README.md`);
  });
};

describeStage('shells', panes, { globals });
