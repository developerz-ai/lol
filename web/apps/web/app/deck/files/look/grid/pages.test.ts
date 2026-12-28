import { expect, test } from '@ultimat3/testing';
import type { Row } from './book';
import { Pages, rowsPerPage } from './pages';

const PER = 100;

/** Rows that say their number, each page of which comes when the test says so. */
const slow = (size: number) => {
  const asked: string[] = [];
  const waiting: { readonly come: () => void; readonly fail: (error: unknown) => void }[] = [];
  const rowsOf = (from: number, to: number): readonly Row[] =>
    Array.from({ length: to - from }, (_, at) => [{ text: String(from + at) }]);
  const [came, failures]: [string[], unknown[]] = [[], []];
  const pages = new Pages({
    table: {
      size,
      rows: (from, to) => {
        asked.push(`${from}-${to}`);
        return new Promise((resolve, reject) =>
          waiting.push({ come: () => resolve(rowsOf(from, to)), fail: reject }),
        );
      },
    },
    per: PER,
    first: rowsOf(0, Math.min(PER, size)),
    came: (from, to) => void came.push(`${from}-${to}`),
    failed: (error) => void failures.push(error),
  });
  const next = async (error?: unknown): Promise<void> => {
    const one = waiting.shift();
    if (error === undefined) one?.come();
    else one?.fail(error);
    await Bun.sleep(1);
  };
  return { pages, asked, came, failures, next };
};

test('a page is asked for once, the one in the middle first, one at a time', async () => {
  const { pages, asked, came, next } = slow(1050);
  pages.want(0, 80);
  expect([asked, pages.row(5)]).toEqual([[], [{ text: '5' }]]);
  pages.want(290, 530);
  pages.want(290, 530);
  expect(asked).toEqual(['400-500']);
  expect(pages.row(450)).toBeUndefined();
  await next();
  expect(pages.row(450)).toEqual([{ text: '450' }]);
  await next();
  await next();
  await next();
  expect(asked).toEqual(['400-500', '300-400', '500-600', '200-300']);
  expect(came).toEqual(asked);
  // The last one is as long as the table says.
  pages.want(1000, 1050);
  expect(asked.at(-1)).toBe('1000-1050');
  await next();
  // A reader that has fewer rows than it said: they are empty, and not asked for again and again.
  expect([pages.row(1049), pages.row(1080)]).toEqual([[{ text: '1049' }], []]);
});

test('what was scrolled past is not asked for, and dropped when it comes', async () => {
  const { pages, asked, came, next } = slow(1_000_000);
  for (let at = 1000; at < 900_000; at += 1000) pages.want(at, at + 40);
  pages.want(900_000, 900_040);
  expect(asked).toEqual(['1000-1100']);
  await next();
  expect(asked).toEqual(['1000-1100', '900000-900100']);
  expect([came, pages.row(1000)]).toEqual([[], undefined]);
  await next();
  expect(came).toEqual(['900000-900100']);
  // One that somebody waits for comes as well, wherever it is.
  pages.want(900_000, 900_040, 5000);
  expect(asked.at(-1)).toBe('5000-5100');
});

test('of the pages that were seen the nearest are kept', async () => {
  const { pages, asked, next } = slow(1_000_000);
  for (let page = 1; page <= 60; page += 1) {
    pages.want(page * PER, page * PER + 40);
    await next();
  }
  expect(asked).toHaveLength(60);
  const kept = Array.from({ length: 61 }, (_, page) => page).filter(
    (page) => pages.row(page * PER) !== undefined,
  );
  expect([kept.length, kept.at(0), kept.at(-1)]).toEqual([41, 20, 60]);
});

test('one that cannot be read is said once, and not when nobody looks at it any more', async () => {
  const { pages, asked, failures, next } = slow(1_000_000);
  pages.want(1000, 1040);
  pages.want(2000, 2040);
  await next('of those before');
  expect([failures, asked]).toEqual([[], ['1000-1100', '2000-2100']]);
  await next('of these');
  expect([failures, asked.length]).toEqual([['of these'], 2]);
  // The window was closed.
  pages.want(3000, 3040);
  pages.end();
  await next('late');
  expect([failures.length, pages.row(0)]).toEqual([1, undefined]);
});

test('a page of wide rows has fewer of them', () => {
  expect([0, 1, 200, 400, 16_384].map(rowsPerPage)).toEqual([100, 100, 100, 50, 10]);
});
