import { expect, test } from 'bun:test';
import type { Terminal } from './box/port';
import { FULL, Page } from './page';
import { MOST_TERMINALS, MOST_WAITING, Pages } from './pages';
import { caught } from './testing/caught';

const terminal: Terminal = {
  pause: () => {},
  resume: () => {},
  close: () => {},
  write: () => {},
  resize: () => {},
  seen: () => {},
};

const make = () => {
  const logs: string[] = [];
  const pages = new Pages((line) => logs.push(line));
  const add = () => {
    const state = { waiting: 0, closed: '' };
    const page = new Page(
      {
        send: () => {},
        buffered: () => state.waiting,
        close: (code, reason) => {
          state.closed = `${code} ${reason}`;
        },
      },
      0,
    );
    pages.add(page);
    /** So much waits, and one more byte is sent. */
    const wait = (bytes: number) => {
      state.waiting = bytes;
      page.data(1, new Uint8Array(1));
    };
    const start = (count: number) => {
      for (let at = 0; at < count; at += 1) {
        page.attach(page.nextTerm(), { session: 'b.1', terminal });
      }
    };
    return { page, state, wait, start };
  };
  return { pages, logs, add };
};

const BEHIND = '1013 too far behind';

test('over the bound of all pages together the one that lags most is closed, and only that', () => {
  const { add, logs } = make();
  const [a, b, c] = [add(), add(), add()];
  a.wait(MOST_WAITING * 0.3);
  b.wait(MOST_WAITING * 0.4);
  c.wait(MOST_WAITING * 0.3);
  expect([a, b, c].map(({ state }) => state.closed)).toEqual(['', '', '']);
  c.wait(MOST_WAITING * 0.35); // not the most, but the one that takes it over
  expect([a, b, c].map(({ state }) => state.closed)).toEqual(['', BEHIND, '']);
  expect(logs).toHaveLength(1);
  a.wait(MOST_WAITING * 2);
  expect([a.state.closed, c.state.closed]).toEqual([BEHIND, '']);
});

test('the terminals of all pages have one bound, and those that only start count', async () => {
  const { pages, add } = make();
  const [a, b] = [add(), add()];
  a.start(MOST_TERMINALS - 2);
  b.start(1);
  pages.checkTerminals(b.page);
  const starting = b.page.nextTerm();
  expect(await caught(() => pages.checkTerminals(b.page))).toMatchObject({
    code: 'too_many',
    fix: 'Close some of them, here or on another device.',
  });
  b.page.detach(starting); // the server refused it
  pages.checkTerminals(b.page);
  expect([a.state.closed, b.state.closed]).toEqual(['', '']);
});

test('a page that lags gives its terminals to one that asks, not to itself', async () => {
  const { pages, add } = make();
  const [a, b, c] = [add(), add(), add()];
  a.start(MOST_TERMINALS);
  c.wait(FULL * 2); // lags more, and has no terminal to give
  a.wait(FULL - 1); // not behind
  expect((await caught(() => pages.checkTerminals(b.page))).code).toBe('too_many');
  a.wait(FULL);
  expect((await caught(() => pages.checkTerminals(a.page))).code).toBe('too_many');
  pages.checkTerminals(b.page);
  expect([a.state.closed, b.state.closed, c.state.closed]).toEqual([BEHIND, '', '']);
});
