// A program goes on writing while its database is read here, at any moment between two answers: the
// rows are those of one moment, or somebody is told that the file has changed.
import { expect, test } from '@ultimat3/testing';
import {
  allOf,
  bookBy,
  bySqlite,
  FILE,
  Live,
  random,
  whyNot,
} from '../../../../../test/database-file';
import type { LookProps } from '../contract';
import type { Cell } from '../grid/book';
import { answering } from '../testing/file';

type Files = Readonly<Record<string, Uint8Array>>;
interface Moment {
  readonly files: Files;
  /** What SQLite reads then. */
  readonly rows: readonly (readonly Cell[])[];
}

/** The files are those of the first moment for so many answers, then those of the next one. */
const passing = (moments: readonly Moment[], after: readonly number[]): LookProps['read'] => {
  let asked = 0;
  return async (path, { stamp, ...part }) => {
    const files: Files = moments[after.filter((many) => many <= asked).length]?.files ?? {};
    asked += 1;
    const got = await answering(files).read(path, part);
    const now = String(Bun.hash(files[path] ?? ''));
    if ('why' in got) return got;
    return stamp !== undefined && stamp !== now
      ? { why: { code: 'changed', message: 'It is another one.' } }
      : { ...got, stamp: now };
  };
};

/** What the page shows of the table, or why it does not. */
const shownBy = async (read: LookProps['read']) => {
  let shown: { readonly rows: Moment['rows']; readonly note: string | undefined } | undefined;
  const why = await whyNot(
    bookBy(FILE, read).then(async ([leaf]) => {
      const table = (await leaf?.open()) ?? expect.unreachable('there is no table');
      shown = { rows: await allOf(table), note: table.note };
    }),
  );
  return shown ?? why;
};

/** More answers than either of them takes. */
const MOST = 14;

/** At each place between two answers. How often it was shown, and how often not. */
const always = async (name: string, moments: readonly Moment[]) => {
  const counts = { shown: 0, changed: 0 };
  for (let first = 0; first < MOST; first += 1) {
    for (let next = first; next < (moments.length > 2 ? MOST : first + 1); next += 1) {
      const after = moments.length > 2 ? [first, next] : [first];
      const shown = await shownBy(passing(moments, after));
      if (typeof shown === 'object') {
        counts.shown += 1;
        const isOne = moments.some(({ rows }) => Bun.deepEquals(rows, shown.rows));
        // One that was begun and not ended is said, and then they can be of two.
        const isSaid = shown.note?.startsWith('A change to this database was begun') === true;
        expect([name, ...after, isOne || isSaid]).toEqual([name, ...after, true]);
      } else {
        expect([name, ...after, shown]).toEqual([name, ...after, 'changed']);
        counts.changed += 1;
      }
    }
  }
  return counts;
};

const fill = (many: number): string =>
  `WITH RECURSIVE n (i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < ${many})
   INSERT INTO t SELECT 'old ' || i || hex(zeroblob(500)) FROM n`;
const change = (to: string): string => `UPDATE t SET a = '${to}' || substr(a, 4)`;
const momentOf = (live: Live): Moment => ({ files: live.files(), rows: bySqlite(live.db, 't') });
/** Nobody has it open any more. */
const closed = ({ files, rows }: Moment): Moment => ({
  files: { [FILE]: files[FILE] ?? new Uint8Array() },
  rows,
});

// All of the small one comes with its first answer, and of the large one only its beginning.
for (const [size, many] of [
  ['small', 20],
  ['large', 200],
] as const) {
  test(`what stands beside a ${size} one is taken over, taken away or begun anew`, async () => {
    using live = new Live('CREATE TABLE t (a TEXT)', fill(many), 'PRAGMA wal_checkpoint(TRUNCATE)');
    const quiet = closed(momentOf(live));
    expect((quiet.files[FILE]?.length ?? 0) < 32 * 1024).toBe(size === 'small');
    live.run(change('new'));
    const written = momentOf(live);
    live.run('PRAGMA wal_checkpoint(TRUNCATE)');
    const taken = momentOf(live);
    live.run("UPDATE t SET a = 'last' WHERE rowid = 1");
    const anew = momentOf(live);
    live.run('PRAGMA wal_checkpoint(TRUNCATE)');
    const last = closed(momentOf(live));

    // The program that took it over was stopped, or is at it: some pages of the file are the new ones.
    const next = random(5);
    const [old, now] = [quiet, taken].map(({ files }) => files[FILE]) as [Uint8Array, Uint8Array];
    const half = Uint8Array.from(old);
    for (let at = 0; at < half.length; at += 4096) {
      if (next(2) === 1) half.set(now.subarray(at, at + 4096), at);
    }
    const amid = { ...written, files: { ...written.files, [FILE]: half } };

    const orders: Readonly<Record<string, readonly Moment[]>> = {
      'it is taken away': [written, closed(taken)],
      'it is emptied': [written, taken],
      'it is begun anew': [written, anew],
      'it appears': [quiet, written],
      'it was there in between': [quiet, closed(taken)],
      'half is taken over, then all': [amid, closed(taken)],
      'half is taken over, then it is begun anew': [amid, anew],
      'half is taken over, then more is written': [amid, last],
      'it is taken away and comes back': [written, closed(taken), anew],
      'it appears and is taken away': [quiet, written, closed(taken)],
      'half, all, and more': [amid, closed(taken), last],
      'half, anew, and that as well': [amid, anew, last],
    };
    for (const [name, moments] of Object.entries(orders)) {
      const { shown, changed } = await always(name, moments);
      // What only appears beside it has changed nothing that was read.
      expect([name, shown > 0, changed > 0]).toEqual([name, true, name !== 'it appears']);
    }
  });

  test(`a change in the place of a ${size} one is ended`, async () => {
    using live = new Live(
      'PRAGMA journal_mode = DELETE',
      'CREATE TABLE t (a TEXT)',
      fill(many),
      'PRAGMA cache_size = 1',
    );
    const quiet = momentOf(live);
    live.run('BEGIN', change('new'));
    const amid = { files: live.files(), rows: [] };
    expect(Bun.deepEquals(amid.files[FILE], quiet.files[FILE])).toBe(false);
    live.run('COMMIT');
    const whole = momentOf(live);
    const orders: Readonly<Record<string, readonly Moment[]>> = {
      'all of it': [quiet, whole],
      'the rest of it': [amid, whole],
      'it is taken back': [amid, quiet],
      'half of it, then all': [quiet, amid, whole],
    };
    for (const [name, moments] of Object.entries(orders)) {
      const { shown, changed } = await always(name, moments);
      expect([name, shown > 0, changed > 0]).toEqual([name, true, true]);
    }
  });
}
