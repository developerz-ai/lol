// The orders of a shop as rows: 5,000 of them in a CSV file, 20,000 in a database. What stands in
// each comes from its number, so that all are the same every time.
import { Database } from 'bun:sqlite';
import { type Bytes, bytesOf, joined, number32 } from './bytes';
import { png } from './pictures';

const CITIES = ['Hamburg', 'Köln', 'Berlin', 'Leipzig', 'Bern', 'Wien', 'Graz'];
const ITEMS = ['Mug, blue', 'Lamp', 'Shelf 24" oak', 'Chair', 'Rug', 'Bowl, small', 'Clock'];
const NOTES = [
  'Left at the door.\nThe bell is broken.',
  'Called, nobody there',
  'Said "thank you"',
];

const DAY = 86_400_000;
const START = Date.UTC(2026, 0, 1);

/** One after the other from a list, but not in its order. */
const from = (list: readonly string[], at: number, step: number): string =>
  list[(at * step + Math.floor(at / 11)) % list.length] ?? '';

const orderAt = (at: number, perDay: number) => ({
  day: new Date(START + Math.floor(at / perDay) * DAY).toISOString().slice(0, 10),
  city: from(CITIES, at, 3),
  item: from(ITEMS, at, 5),
  amount: 1 + ((at * 7) % 4),
  cents: 450 + ((at * 7919) % 9000),
  note: at % 23 === 5 ? from(NOTES, at, 2) : '',
});

const COUNT = 5000;

/** Under 256 KB, or it could not be read as text. Its coupons are a column without a value. */
export const orders = (): Bytes => {
  const quoted = (value: string): string =>
    /[",\n]/.test(value) ? `"${value.replaceAll('"', '""')}"` : value;
  const rows = Array.from({ length: COUNT }, (_, at) => {
    const { day, city, item, amount, cents, note } = orderAt(at, 40);
    const last = at === COUNT - 1 ? 'The last one, for now' : note;
    return [String(1001 + at), day, city, item, String(amount), (cents / 100).toFixed(2), '', last]
      .map(quoted)
      .join(',');
  });
  return bytesOf(`order,day,city,item,amount,price,coupon,note\n${rows.join('\n')}\n`);
};

/** What a server writes in a day: more than is shown of a text at once. */
export const log = (): Bytes => {
  const lines = Array.from({ length: 12_000 }, (_, at) => {
    const time = new Date(START + at * 9_500).toISOString();
    if (at % 700 === 699) return `${time} ERROR refund ${1001 + at}: no answer from the bank`;
    return `${time} INFO  GET /orders/${1001 + ((at * 31) % COUNT)} 200 ${3 + ((at * 7919) % 90)}ms`;
  });
  return bytesOf(`${lines.join('\n')}\n`);
};

const PAGE = 4096;
/** As a running program leaves them, and in every one of them other numbers: here always these. */
const SALT = joined(number32(0x5107_1204, false), number32(0x2026_0301, false));

/**
 * The file beside a database that is in use: each write that was finished is a run of whole pages
 * in it, the last of them with the size of the database. https://www.sqlite.org/fileformat2.html#walformat
 */
const walOf = (states: readonly Bytes[]): Bytes => {
  let [one, two] = [0, 0];
  /** Of all that came before it as well. */
  const summed = (bytes: Bytes): Bytes => {
    const data = new DataView(bytes.buffer, bytes.byteOffset, bytes.length);
    for (let at = 0; at < bytes.length; at += 8) {
      one = (one + data.getUint32(at) + two) >>> 0;
      two = (two + data.getUint32(at + 4) + one) >>> 0;
    }
    return joined(number32(one, false), number32(two, false));
  };
  const numbers = (...values: readonly number[]): Bytes =>
    joined(...values.map((value) => number32(value, false)));
  const head = joined(numbers(0x377f0683, 3_007_000, PAGE, 0), SALT);
  const parts = [head, summed(head)];
  states.slice(1).forEach((state, nth) => {
    const before = states[nth] ?? new Uint8Array();
    const isNew = (page: number): boolean => {
      const [at, end] = [page * PAGE, (page + 1) * PAGE];
      return Buffer.compare(before.subarray(at, end), state.subarray(at, end)) !== 0;
    };
    const count = state.length / PAGE;
    const changed = Array.from({ length: count }, (_, page) => page).filter(isNew);
    // The last one was begun and not finished: nobody may see it.
    const size = nth === states.length - 2 ? 0 : count;
    changed.forEach((page, at) => {
      const place = numbers(page + 1, at === changed.length - 1 ? size : 0);
      const content = state.slice(page * PAGE, (page + 1) * PAGE);
      parts.push(place, SALT, summed(joined(place, content)), content);
    });
  });
  return joined(...parts);
};

const ORDERS = 20_000;
const SCHEMA = `
  create table customers (id integer primary key, name text not null, city text, mail text);
  create table orders (id integer primary key, customer integer not null references customers,
    day text not null, item text not null, amount integer not null default 1, cents integer not null,
    kilos real, note text);
  create index orders_by_customer on orders (customer);
  create table refunds (id integer primary key, "order" integer not null, cents integer, reason text);
  create table labels ("order" integer primary key, kind text not null, picture blob);
`;

/** A database in use: its last three orders and its last refund stand only in the file beside it. */
export const database = (): { readonly 'app.sqlite': Bytes; readonly 'app.sqlite-wal': Bytes } => {
  using db = new Database(':memory:');
  // What was in a page before is not left in it, whatever the memory held.
  db.run(`pragma page_size = ${PAGE}`);
  db.run('pragma secure_delete = on');
  /** All of it now, with the sign that there may be a file beside it. */
  const state = (): Bytes => {
    const bytes = new Uint8Array(db.serialize());
    bytes.fill(2, 18, 20);
    return bytes;
  };
  db.run(SCHEMA);
  const customer = db.prepare('insert into customers values (?, ?, ?, ?)');
  const order = db.prepare('insert into orders values (?, ?, ?, ?, ?, ?, ?, ?)');
  const refund = db.prepare('insert into refunds values (?, ?, ?, ?)');
  const label = db.prepare('insert into labels values (?, ?, ?)');
  const addOrder = (id: number, words?: string): void => {
    const { day, item, amount, cents, note } = orderAt(id, 80);
    const kilos = id % 9 === 0 ? null : ((id * 13) % 250) / 8;
    order.run(id, 1 + ((id * 31) % 300), day, item, amount, cents, kilos, words ?? (note || null));
  };
  db.transaction(() => {
    for (let id = 1; id <= 300; id += 1) {
      const mail = id % 4 === 0 ? null : `customer${id}@example.com`;
      customer.run(id, `Customer ${id}`, from(CITIES, id, 3), mail);
    }
    for (let id = 1; id <= ORDERS; id += 1) addOrder(id);
    for (let id = 1; id <= 36; id += 1) {
      refund.run(id, id * 541, 500 + id * 25, id % 5 === 0 ? null : 'Damaged on its way');
    }
    for (const [at, kind] of ['parcel', 'letter', 'none'].entries()) {
      // Larger than a page of the database, so that it goes on in others.
      const picture = png(200, 120, (x, y) => [
        (at * 90 + 160 * x * y) % 256,
        170 * x,
        200 * y,
        255,
      ]);
      label.run(541 * (at + 1), kind, kind === 'none' ? null : picture);
    }
  })();
  const states = [state()];
  const write = (work: () => void): void => {
    db.transaction(work)();
    states.push(state());
  };
  write(() => {
    addOrder(ORDERS + 1);
    addOrder(ORDERS + 2);
  });
  write(() => {
    addOrder(ORDERS + 3, 'Came in a minute ago');
    refund.run(37, ORDERS + 3, 1204, 'Sent back a minute ago');
  });
  write(() => addOrder(ORDERS + 4, 'Never finished'));
  return { 'app.sqlite': states[0] ?? new Uint8Array(), 'app.sqlite-wal': walOf(states) };
};
