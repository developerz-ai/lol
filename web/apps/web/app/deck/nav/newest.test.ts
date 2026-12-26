import { expect, test } from 'bun:test';
import { FakeHost } from '../../../test/relay';
import { keepDraft } from '../files/drafts';
import { nothingOpen, staysNewest, UNSEEN_MS } from './newest';

const setup = (controller: unknown = {}) => {
  const host = new FakeHost();
  const worker = Object.assign(new EventTarget(), { controller });
  const page = Object.assign(new EventTarget(), { visibilityState: 'visible' });
  const it = { isFree: true, reloads: 0 };
  const stop = staysNewest({
    worker: worker as never,
    page: page as never,
    isFree: () => it.isFree,
    reload: () => {
      it.reloads += 1;
    },
    later: (run, ms) => host.later(run, ms),
  });
  const show = (shown: boolean): void => {
    page.visibilityState = shown ? 'visible' : 'hidden';
    page.dispatchEvent(new Event('visibilitychange'));
  };
  const release = (): boolean => worker.dispatchEvent(new Event('controllerchange'));
  return { host, it, show, release, stop };
};

test('a tab nobody looks at takes the new release, and one somebody reads does not', async () => {
  const { host, it, show, release } = setup();
  show(false);
  await host.pass(UNSEEN_MS * 3);
  expect(it.reloads).toBe(0); // there is none
  show(true);
  release();
  await host.pass(UNSEEN_MS * 3);
  expect(it.reloads).toBe(0);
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
  const { host, it, show, release, stop } = setup();
  release();
  show(false);
  stop();
  release();
  await host.pass(UNSEEN_MS);
  expect(it.reloads).toBe(0);
});

test('a sheet, a question, or a file that is not saved keeps the page as it is', () => {
  const page = (found: unknown) => ({ querySelector: () => found }) as never;
  expect(nothingOpen(undefined, page(null))).toBe(true);
  expect(nothingOpen({ name: 'start' }, page(null))).toBe(false);
  expect(nothingOpen(undefined, page({}))).toBe(false);
  keepDraft('home/1', '/a', { text: 'mine', stamp: 'x', ends: '\n' });
  expect(nothingOpen(undefined, page(null))).toBe(false);
  keepDraft('home/1', '/a', undefined);
  expect(nothingOpen(undefined, page(null))).toBe(true);
});
