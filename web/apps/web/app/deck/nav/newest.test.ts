import { expect, test } from 'bun:test';
import { FakeHost } from '../../../test/relay';
import { keepDraft } from '../files/drafts';
import { sayOn } from '../session/on-way';
import { relayError } from '../store/error';
import { upload } from '../store/upload';
import { ASK_EVERY_MS, JUST_CAME_MS, nothingOpen, staysNewest, UNSEEN_MS } from './newest';

const setup = (controller: unknown = {}) => {
  const host = new FakeHost();
  const worker = Object.assign(new EventTarget(), { controller });
  const page = Object.assign(new EventTarget(), { visibilityState: 'visible' });
  const it = { isFree: true, reloads: 0, asked: 0, told: 0 };
  const stop = staysNewest({
    worker: worker as never,
    page: page as never,
    isFree: () => it.isFree,
    reload: () => {
      it.reloads += 1;
    },
    ask: () => {
      it.asked += 1;
    },
    tell: () => {
      it.told += 1;
    },
    now: () => host.now(),
    later: (run, ms) => host.later(run, ms),
    every: (run, ms) => {
      let callOff = host.later(function again() {
        if (page.visibilityState === 'visible') run();
        callOff = host.later(again, ms);
      }, ms);
      return () => callOff();
    },
  });
  const show = (shown: boolean): void => {
    page.visibilityState = shown ? 'visible' : 'hidden';
    page.dispatchEvent(new Event('visibilitychange'));
  };
  const release = (): boolean => worker.dispatchEvent(new Event('controllerchange'));
  const touch = (): boolean => page.dispatchEvent(new Event('pointerdown'));
  return { host, it, show, release, touch, stop };
};

test('an app that is brought back to the front asks, and shows the new release at once', async () => {
  const { host, it, show, release } = setup();
  show(false);
  await host.pass(8 * 60 * 60_000); // left open over night, and over a release
  expect(it.asked).toBe(0);
  show(true);
  expect(it.asked).toBe(1);
  await host.pass(2_000);
  release();
  expect(it).toMatchObject({ reloads: 1, told: 0 });
});

test('whoever has begun is told of it once, and is not cut off', async () => {
  const { host, it, show, release, touch } = setup();
  show(false);
  await host.pass(UNSEEN_MS * 3);
  show(true);
  touch();
  release();
  expect(it).toMatchObject({ reloads: 0, told: 1 });
  show(false);
  show(true);
  expect(it).toMatchObject({ reloads: 0, told: 1 });
});

test('one that came while nobody looked is there for who comes back', async () => {
  const { it, show, release } = setup();
  show(false);
  release();
  show(true);
  expect(it).toMatchObject({ reloads: 1, told: 0 });
});

test('looked at all day it asks now and then, and not for each look away', async () => {
  const { host, it, show } = setup();
  await host.pass(ASK_EVERY_MS * 2);
  expect(it.asked).toBe(2);
  for (let i = 0; i < 5; i += 1) {
    show(false);
    show(true);
  }
  expect(it.asked).toBe(2);
});

test('a tab nobody looks at takes the new release, and one somebody reads does not', async () => {
  const { host, it, show, release } = setup();
  show(false);
  await host.pass(UNSEEN_MS * 3);
  expect(it.reloads).toBe(0); // there is none
  show(true);
  await host.pass(JUST_CAME_MS + 1);
  release();
  await host.pass(UNSEEN_MS * 3);
  expect(it).toMatchObject({ reloads: 0, told: 1 });
  show(false);
  await host.pass(UNSEEN_MS - 1);
  show(true); // back before it was due
  await host.pass(UNSEEN_MS * 3);
  expect(it.reloads).toBe(0);
  show(false);
  await host.pass(UNSEEN_MS);
  expect(it.reloads).toBe(1);
});

test('one that comes while the tab is behind another is taken as well', async () => {
  const { host, it, show, release } = setup();
  show(false);
  release();
  await host.pass(UNSEEN_MS);
  expect(it.reloads).toBe(1);
});

test('nothing that is being written is lost for it', async () => {
  const { host, it, show, release } = setup();
  it.isFree = false;
  release();
  show(false);
  await host.pass(UNSEEN_MS);
  expect(it.reloads).toBe(0);
  it.isFree = true;
  show(true);
  show(false);
  await host.pass(UNSEEN_MS);
  expect(it.reloads).toBe(1);
});

test('the first visit has nothing older to leave, and takes the release after it', async () => {
  const { host, it, show, release } = setup(null);
  release();
  show(false);
  await host.pass(UNSEEN_MS * 3);
  expect(it.reloads).toBe(0);
  release();
  await host.pass(UNSEEN_MS);
  expect(it.reloads).toBe(1);
});

test('a page that ends leaves nothing behind', async () => {
  const { host, it, show, release, touch, stop } = setup();
  touch();
  release();
  show(false);
  stop();
  release();
  await host.pass(UNSEEN_MS);
  expect(it.reloads).toBe(0);
});

test('a sheet, a question, or a file that is not saved keeps the page as it is', () => {
  const page = (found: unknown, fields: readonly object[] = []) =>
    ({ querySelector: () => found, querySelectorAll: () => fields }) as never;
  expect(nothingOpen(undefined, page(null))).toBe(true);
  expect(nothingOpen({ name: 'start' }, page(null))).toBe(false);
  expect(nothingOpen(undefined, page({}))).toBe(false);
  keepDraft('home/1', '/a', { text: 'mine', stamp: 'x', ends: '\n' });
  expect(nothingOpen(undefined, page(null))).toBe(false);
  keepDraft('home/1', '/a', undefined);
  expect(nothingOpen(undefined, page(null))).toBe(true);
  // A key somebody has typed into the settings is nowhere else.
  const field = (value: string, more: Readonly<Record<string, string>> = {}) => ({
    ...{ value, type: more.type ?? 'text' },
    getAttribute: (name: string) => more[name] ?? null,
  });
  expect(nothingOpen(undefined, page(null, [field(''), field('sk-')]))).toBe(false);
  const others = [
    field('on', { type: 'radio' }),
    field('a line to lol', { 'data-kept': '' }),
    field('ls', { class: 'xterm-helper-textarea' }),
  ];
  expect(nothingOpen(undefined, page(null, others))).toBe(true);
});

test('a line on its way to lol keeps the page, whatever becomes of it', async () => {
  const page = { querySelector: () => null, querySelectorAll: () => [] } as never;
  const told: (string | undefined)[] = [];
  const [one, two] = [Promise.withResolvers<void>(), Promise.withResolvers<void>()];
  const say = (answer: Promise<void>) =>
    sayOn(
      'home/1',
      'go on',
      () => answer,
      (refused) => void told.push(refused),
    );
  const all = [say(one.promise), say(two.promise)];
  expect(nothingOpen(undefined, page)).toBe(false);
  one.resolve();
  await all[0];
  expect(nothingOpen(undefined, page)).toBe(false);
  two.reject(relayError({ code: 'offline', message: 'Not now.' }));
  await expect(all[1]).rejects.toThrow('Not now.');
  expect(nothingOpen(undefined, page)).toBe(true);
  expect(told).toEqual([undefined, 'go on']);
});

test('a file on its way to a task keeps the page too, until it is there or was refused', async () => {
  const page = { querySelector: () => null, querySelectorAll: () => [] } as never;
  const host = new FakeHost();
  const [one, two] = [Promise.withResolvers<unknown>(), Promise.withResolvers<unknown>()];
  host.onPost = (url) => (url.searchParams.get('name') === 'one' ? one : two).promise;
  const send = (name: string): Promise<string> =>
    upload({
      address: 'https://relay.example.com',
      to: { session: 's1', name },
      file: new File(['abc'], 'a.png'),
      token: async () => 'secret',
      host,
      words: (code) => ({ code, message: code }),
    });
  const all = [send('one'), send('two')];
  expect(nothingOpen(undefined, page)).toBe(false);
  one.resolve({ id: 'u', at: 3, path: 'tmp/a.png' });
  expect(await all[0]).toBe('tmp/a.png');
  expect(nothingOpen(undefined, page)).toBe(false);
  two.reject(relayError({ code: 'not_found', message: 'This session is gone.' }));
  await expect(all[1]).rejects.toThrow('This session is gone.');
  expect(nothingOpen(undefined, page)).toBe(true);
});
