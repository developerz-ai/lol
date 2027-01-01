import { Database } from 'bun:sqlite';
import { afterAll, expect, test } from 'bun:test';
import {
  existsSync,
  lstatSync,
  mkdirSync,
  mkdtempSync,
  readdirSync,
  readFileSync,
  rmSync,
  symlinkSync,
  writeFileSync,
} from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import type { BoxSpec, KeyPair } from '../box/port';
import { Unsealable } from '../secret';
import { migrate, STEPS } from './schema';
import { backup, forgetKept, goBack, keep, keptOf, Store } from './store';

const SECRET = 'a secret that is long enough for this';
const home = mkdtempSync(join(tmpdir(), 'relay-store-'));
afterAll(() => rmSync(home, { recursive: true }));

const me = { uid: 'gh:1', login: 'ann', name: 'Ann', avatar: null };
const key: KeyPair = {
  publicKey: 'pub',
  fingerprint: 'fp',
  source: 'made',
  privateKey: 'PRIVATE-1',
};
const box: BoxSpec = {
  id: 'b1',
  name: 'one',
  host: '203.0.113.7',
  port: 22,
  user: 'root',
  order: 0,
  limit: 2,
};
const provider = {
  name: 'p',
  url: 'https://a.example.com',
  key: 'KEY-OF-P-1',
  sort: null,
  models: 3,
  addedAt: 5,
};

test('data of a newer relay is refused, and a step that fails changes nothing', () => {
  const db = new Database(':memory:', { strict: true });
  db.run('PRAGMA user_version = 99');
  expect(() => migrate(db)).toThrow('step 99');

  const old = new Database(':memory:', { strict: true });
  migrate(old);
  const broken = [...STEPS, 'CREATE TABLE extra (x TEXT); CREATE TABLE members (x TEXT);'];
  expect(() => migrate(old, broken)).toThrow();
  expect(old.query('PRAGMA user_version').get()).toEqual({ user_version: STEPS.length });
  expect(old.query("SELECT 1 FROM sqlite_master WHERE name = 'extra'").get()).toBeNull();
});

test('a file of an older relay takes the new steps and keeps its rows', () => {
  const path = join(home, 'old.db');
  const store = Store.open(path, SECRET);
  store.join(me, key, 1);
  store.of(me.uid).addBox(box);
  store.close();
  const db = new Database(path, { strict: true });
  migrate(db, [...STEPS, "ALTER TABLE boxes ADD COLUMN colour TEXT NOT NULL DEFAULT 'blue'"]);
  expect(db.query('SELECT id, member, colour FROM boxes').all()).toEqual([
    { id: 'b1', member: 'gh:1', colour: 'blue' },
  ]);
  expect(db.query('PRAGMA user_version').get()).toEqual({ user_version: STEPS.length + 1 });
  db.close();
});

test('a file from before old keys were kept takes that step, and keeps one from then on', () => {
  const path = join(home, 'first.db');
  const first = new Database(path, { create: true, strict: true });
  migrate(first, STEPS.slice(0, 1));
  first.run('PRAGMA foreign_keys = ON');
  const before = new Store(first, SECRET);
  before.join(me, key, 1);
  before.of(me.uid).addBox(box);
  before.close();

  const now = Store.open(path, SECRET).of(me.uid);
  expect(now.key()).toEqual(key);
  expect(now.oldKey('b1')).toBeNull();
  now.replaceKey({ ...key, publicKey: 'new', privateKey: 'PRIVATE-2' }, 9, new Set());
  expect(now.oldKey('b1')).toEqual({ privateKey: 'PRIVATE-1', until: 9 });
  // The relay from before does not start on it, and says which image does.
  const later = new Database(path, { strict: true });
  expect(() => migrate(later, STEPS.slice(0, 1))).toThrow('step 2, this relay knows 1');
  later.close();
});

test('programs that open a new file at once all get in, and are the same relay', async () => {
  const script = `const { Store } = await import(process.argv[1]);
    const store = Store.open(process.argv[2], process.argv[3]);
    console.log(store.id());`;
  const store = join(import.meta.dir, 'store.ts');
  // Eight rounds: a single one goes well now and then, whatever the order.
  for (let round = 0; round < 8; round += 1) {
    const path = join(home, `new-${round}.db`);
    const started = Array.from({ length: 3 }, () =>
      Bun.spawn([process.execPath, '-e', script, store, path, SECRET], {
        stdin: 'ignore',
        stderr: 'pipe',
      }),
    );
    const said = await Promise.all(
      started.map(async (one) => [
        await new Response(one.stdout).text(),
        await new Response(one.stderr).text(),
      ]),
    );
    expect(said.map(([, error]) => error)).toEqual(['', '', '']);
    expect(new Set(said.map(([id]) => id)).size).toBe(1);
  }
}, 60_000);

test('another secret is found when the store opens', () => {
  const path = join(home, 'secret.db');
  Store.open(path, SECRET).close();
  try {
    Store.open(path, 'another secret that is long enough');
    expect.unreachable();
  } catch (thrown) {
    expect(Unsealable.is(thrown)).toBe(true);
  }
});

test('no key and no token stands readable in the file', () => {
  const path = join(home, 'plain.db');
  const store = Store.open(path, SECRET);
  store.join(me, key, 1);
  const mine = store.of(me.uid);
  mine.saveProvider(provider);
  mine.setNotifyToken('NOTIFY-TOKEN-1');
  expect(mine.key()).toEqual(key);
  expect(mine.providers()).toEqual([provider]);
  expect(mine.notifyToken()).toBe('NOTIFY-TOKEN-1');
  mine.addBox(box);
  mine.replaceKey({ ...key, publicKey: 'new', privateKey: 'PRIVATE-2' }, 9, new Set());
  expect(mine.oldKey('b1')?.privateKey).toBe('PRIVATE-1');
  store.close();
  const bytes = readFileSync(path, 'latin1');
  for (const secret of ['PRIVATE-1', 'PRIVATE-2', 'KEY-OF-P-1', 'NOTIFY-TOKEN-1']) {
    expect(bytes).not.toContain(secret);
  }
});

test('a new key is on the disk before a server is told to forget the one before it', () => {
  const path = join(home, 'power.db');
  const store = Store.open(path, SECRET);
  store.join(me, key, 1);
  // How much of a commit has to survive a power cut (1 NORMAL, 2 FULL), as each key is written.
  const spy = new Database(path, { strict: true });
  spy.run('CREATE TABLE seen (level INTEGER)');
  spy.run(
    `CREATE TRIGGER spy AFTER UPDATE ON keys
     BEGIN INSERT INTO seen SELECT synchronous FROM pragma_synchronous; END`,
  );
  const mine = store.of(me.uid);
  mine.setKey(key);
  mine.replaceKey({ ...key, publicKey: 'new' }, 9, new Set());
  mine.setKey(key); // and what comes after it costs no more than before
  expect(spy.query('SELECT level FROM seen').values()).toEqual([[1], [2], [1]]);
  spy.close();
  store.close();
});

test('the rows of a member are reached only as that member', () => {
  const store = Store.open(':memory:', SECRET);
  store.join(me, key, 1);
  store.join({ ...me, uid: 'gh:2', login: 'mallory' }, { ...key, privateKey: 'other' }, 2);
  const [mine, theirs] = [store.of('gh:1'), store.of('gh:2')];
  mine.addBox(box);
  mine.saveProvider(provider);
  mine.notes('b1').set('host-key', 'abc');
  mine.setState('b1', 'b1.1', 'working');

  theirs.saveBoxes([{ ...box, name: 'stolen' }]);
  theirs.removeBox('b1');
  theirs.notes('b1').set('host-key', 'evil');
  theirs.notes('b1').set('host-key', null);
  theirs.setState('b1', 'b1.1', 'done');
  theirs.setState('b1', 'b1.1', null);
  mine.replaceKey({ ...key, publicKey: 'new' }, 9, new Set());
  theirs.dropOldKeys(null);
  theirs.dropOldKeys('b1');
  theirs.keepOldKey('b1', 99);
  theirs.takenOff('b1', key.publicKey);
  expect([theirs.oldKey('b1'), theirs.oldKeys('b1')]).toEqual([null, []]);
  expect([theirs.madeBefore('b1'), theirs.waiting()]).toEqual([[], []]);
  expect(theirs.removeProvider('p')).toBe(false);
  expect(theirs.boxes()).toEqual([]);
  expect(theirs.providers()).toEqual([]);
  expect(theirs.notes('b1').get('host-key')).toBeNull();
  expect(theirs.notes('b1').names('')).toEqual([]);
  expect(theirs.state('b1.1')).toBeNull();

  expect(mine.boxes()).toEqual([box]);
  expect(mine.oldKey('b1')?.until).toBe(9);
  expect(mine.notes('b1').get('host-key')).toBe('abc');
  expect(mine.state('b1.1')).toBe('working');
  expect(mine.providers()).toEqual([provider]);
});

test('notes are found by the start of their name and go with the box', () => {
  const store = Store.open(':memory:', SECRET);
  store.join(me, key, 1);
  const mine = store.of(me.uid);
  mine.addBox(box);
  const notes = mine.notes('b1');
  notes.set('queue:2', 'b');
  notes.set('queue:1', 'a');
  notes.set('queue:1', 'a2');
  notes.set('seen%', 'x');
  notes.set('seen_1', 'y');
  expect(notes.names('queue:')).toEqual(['queue:1', 'queue:2']);
  expect(notes.names('seen%')).toEqual(['seen%']); // no wildcard
  expect(notes.get('queue:1')).toBe('a2');
  notes.set('queue:1', null);
  expect(notes.get('queue:1')).toBeNull();
  mine.removeBox('b1');
  notes.set('late', 'z');
  expect(notes.names('')).toEqual([]);
});

test('who leaves takes everything along; the relay keeps its id', () => {
  const store = Store.open(':memory:', SECRET);
  const id = store.id();
  store.join(me, key, 86_400_000);
  store.of(me.uid).addBox(box);
  expect(store.listed()).toEqual([{ login: 'ann', uid: 'gh:1', joinedAt: 86_400_000, boxes: 1 }]);
  store.rename({ ...me, login: 'anna' });
  expect(store.members()[0]?.login).toBe('anna');
  store.leave(me.uid);
  expect(store.has(me.uid)).toBe(false);
  expect(store.of(me.uid).boxes()).toEqual([]);
  expect(store.of(me.uid).key().privateKey).toBe('');
  expect(store.of(me.uid).model()).toBeNull();
  expect(store.of(me.uid).notifyToken()).toBeNull();
  expect(store.id()).toBe(id);
});

test('of who left nothing can be read in the files, while the relay runs on', () => {
  const path = join(home, 'left.db');
  const store = Store.open(path, SECRET);
  store.join(me, key, 1);
  store.join({ ...me, uid: 'gh:2', login: 'bob' }, key, 2);
  store.of(me.uid).addBox(box);
  store.of('gh:2').addBox({ ...box, id: 'b2', host: '203.0.113.8' });
  const onDisk = (text: string): boolean =>
    [path, `${path}-wal`].some((file) => existsSync(file) && readFileSync(file).includes(text));
  expect(onDisk(box.host)).toBe(true);
  store.leave(me.uid);
  expect([onDisk(box.host), onDisk('203.0.113.8')]).toEqual([false, true]);
  store.close();
});

test('who has left reaches no rows of who joined again, and a last note of a box goes nowhere', () => {
  const store = Store.open(':memory:', SECRET);
  store.join(me, key, 1);
  const before = store.of(me.uid);
  before.addBox(box);
  const notes = before.notes(box.id);
  store.leave(me.uid);
  before.end();
  store.join(me, key, 2);
  const acts = [
    () => before.key(),
    () => before.boxes(),
    () => before.providers(),
    () => before.addBox(box),
    () => before.setKey(key),
    () => before.replaceKey(key, 1, new Set()),
    () => before.saveProvider(provider),
    () => before.setModel('m'),
    () => before.setNotifyToken('n'),
  ];
  for (const act of acts) expect(act).toThrow('You have left this relay.');
  notes.set('host-key', 'abc');
  expect(notes.get('host-key')).toBeNull();
  expect(store.of(me.uid).boxes()).toEqual([]);
});

test('a backup made in use is whole', () => {
  const path = join(home, 'live.db');
  const store = Store.open(path, SECRET);
  store.join(me, key, 1);
  const copy = join(home, 'copy.db');
  backup(path, copy);
  store.leave(me.uid);
  const restored = Store.open(copy, SECRET);
  expect(restored.of(me.uid).key()).toEqual(key);
  restored.close();
  store.close();
});

test('a backup takes the place of the one before, and of nothing else', () => {
  const path = join(home, 'daily.db');
  const store = Store.open(path, SECRET);
  const copy = join(home, 'daily-copy.db');
  backup(path, copy);
  // Somebody looked into it and was cut off: what stands beside it is of the one before.
  writeFileSync(`${copy}-wal`, 'of the one before');
  store.join(me, key, 1);
  backup(path, copy);
  const restored = Store.open(copy, SECRET);
  expect(restored.has(me.uid)).toBe(true);
  restored.close();

  const secret = join(home, 'daily-secret');
  writeFileSync(secret, SECRET);
  const link = join(home, 'daily-link.db');
  symlinkSync(path, link);
  // Another program's database, as far as ours; and a copy of another relay's.
  const theirs = join(home, 'daily-theirs.db');
  const notes = new Database(theirs, { create: true });
  notes.run('CREATE TABLE notes (text TEXT)');
  notes.run('PRAGMA user_version = 1');
  notes.close();
  const other = join(home, 'daily-other.db');
  Store.open(other, SECRET).close();
  const whole = [theirs, other].map((file) => readFileSync(file));
  for (const wrong of [secret, path, link, theirs, other]) {
    expect(() => backup(path, wrong)).toThrow('X_LOL_RELAY_COPY');
  }
  expect([theirs, other].map((file) => readFileSync(file))).toEqual(whole);
  writeFileSync(join(home, 'daily-new.db-wal'), 'mine');
  expect(() => backup(path, join(home, 'daily-new.db'))).toThrow('daily-new.db-wal is there');
  for (const nowhere of ['daily-gone.db', 'daily-alone.db-shm']) {
    symlinkSync(join(home, 'nowhere'), join(home, nowhere));
    const wanted = join(home, nowhere.replace('-shm', ''));
    expect(() => backup(path, wanted)).toThrow(`${nowhere} is there`);
    expect(lstatSync(join(home, nowhere)).isSymbolicLink()).toBe(true);
  }
  expect(readFileSync(join(home, 'daily-new.db-wal'), 'utf8')).toBe('mine');
  // What only has such a name is not its to delete.
  mkdirSync(`${copy}.half-abc123`);
  writeFileSync(`${copy}.half-abc123/notes`, 'mine');
  backup(path, copy);
  expect(readFileSync(`${copy}.half-abc123/notes`, 'utf8')).toBe('mine');
  expect(readFileSync(secret, 'utf8')).toBe(SECRET);
  expect(store.has(me.uid)).toBe(true);
  store.close();
  // Looking into another relay's leaves what SQLite keeps beside one in use.
  const ours = readdirSync(home).filter((name) => /^daily(?!-other.db-)/.test(name));
  expect(ours).toHaveLength(10);
});

test('after an update that did not work the relay from before finds what it can read', () => {
  const path = join(home, 'update.db');
  const names = () => {
    const opened = Store.open(path, SECRET);
    const all = opened.members().map(({ login }) => login);
    opened.close();
    return all;
  };
  const store = Store.open(path, SECRET);
  store.join(me, key, 1);
  expect(goBack(path)).toBe(false); // nothing was kept
  keep(path);
  store.join({ ...me, uid: 'gh:2', login: 'bob' }, key, 2);
  store.close();
  // The new one changed no table: what was written since is not lost.
  expect(goBack(path)).toBe(false);
  expect(names()).toEqual([me.login, 'bob']);
  expect(readdirSync(home).filter((name) => name.startsWith('update.db.'))).toEqual([]);

  keep(path);
  keep(path); // one that was left there is no hindrance
  // A newer one, killed: its last words are in the file beside.
  const script = `const { Database } = require('bun:sqlite');
    const db = new Database(process.argv[1]);
    db.run("UPDATE members SET login = 'new'");
    db.run('PRAGMA user_version = 99');
    process.kill(process.pid, 'SIGKILL');`;
  Bun.spawnSync([process.execPath, '-e', script, path]);
  expect(existsSync(`${path}-wal`)).toBe(true);
  expect(names).toThrow('newer relay');
  expect(goBack(path)).toBe(true);
  expect(names()).toEqual([me.login, 'bob']);
  expect(goBack(path)).toBe(false);
});

test('half a copy never goes over data that is whole', () => {
  const path = join(home, 'half.db');
  const store = Store.open(path, SECRET);
  store.join(me, key, 1);
  store.close();
  // The power went, or the disk was full, while it was written.
  mkdirSync(`${path}.before.half-abc123`);
  writeFileSync(`${path}.before.half-abc123/copy.db`, 'SQLite format 3');
  expect(goBack(path)).toBe(false);
  writeFileSync(`${path}.before`, 'SQLite format 3');
  expect(goBack(path)).toBe(false);
  expect(readdirSync(home).filter((name) => name.startsWith('half.db.'))).toEqual([]);
  const after = Store.open(path, SECRET);
  expect(after.has(me.uid)).toBe(true);
  after.close();
  mkdirSync(`${path}.before.half-abc123`);
  writeFileSync(`${path}.before.half-abc123/copy.db`, 'SQLite format 3');
  mkdirSync(`${path}.before.half-theirs`);
  writeFileSync(`${path}.before.half-theirs/copy.db.notes`, 'mine');
  keep(path);
  const left = readdirSync(home).filter((name) => name.startsWith('half.db.'));
  expect(left.toSorted()).toEqual(['half.db.before', 'half.db.before.half-theirs']);
});

test('a copy is told from the next one, so that nobody deletes what is not theirs', async () => {
  const path = join(home, 'which.db');
  Store.open(path, SECRET).close();
  expect(keptOf(path)).toBeNull();
  keep(path);
  const first = keptOf(path);
  await Bun.sleep(5);
  keep(path);
  const second = keptOf(path);
  expect(second).not.toBe(first);
  forgetKept(path, first);
  expect(keptOf(path)).toBe(second);
  forgetKept(path, second);
  expect(keptOf(path)).toBeNull();
});

test('data that nobody can read any more is not kept for that', () => {
  const path = join(home, 'broken.db');
  Store.open(path, SECRET).close();
  keep(path);
  writeFileSync(path, 'no database');
  expect(goBack(path)).toBe(true);
  Store.open(path, SECRET).close();
});
