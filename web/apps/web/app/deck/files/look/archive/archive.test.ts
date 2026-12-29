// An archive as somebody sees it: its tree, a look into a file and back, one that is cut or too large.
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { gzipSync } from 'node:zlib';
import { expect, test } from '@ultimat3/testing';
import { climbs } from '../../../../../../../packages/relay/dev/samples/hostile';
import { picture, zip } from '../../../../../../../packages/relay/dev/samples/make';
import { asBrowser, entries, type Packed, shownIn, tarOf } from '../../../../../test/archive-file';
import { stopwatch } from '../../../../../test/stopwatch';
import { codeIn } from '../errors';
import { aPage, type El } from '../testing/page';
import { here, openZip } from '../zip';
import { STEP } from './list';

const FILES = {
  'README.md': '# Shop\n',
  'src/main/app/Order.java': 'class Order {}\n',
  'src/main/app/money/Cents.java': 'class Cents {}\n',
  'img/hills.png': picture(),
  'docs/': '',
};

test('a zip is a tree of its folders, each opened by a press, and says how much it is', async () => {
  using _ = aPage();
  for (const name of ['a.zip', 'a.jar', 'a.vsix']) {
    const { rows, button, told } = await shownIn(name, zip(FILES));
    expect(rows()).toEqual(['+ docs', '+ img', '+ src/main/app', 'README.md 7B']);
    expect(told.facts).toMatch(/^4 files, \d+kB unpacked$/);
    button('src').fire('click');
    button('docs').fire('click');
    expect(rows()).toEqual([
      '- docs',
      '  It has nothing in it.',
      '+ img',
      '- src/main/app',
      '  + money',
      '  Order.java 15B',
      'README.md 7B',
    ]);
    button('src').fire('click');
    expect(rows()).toContain('+ src/main/app');
    // What was open in it is so again.
    button('src').fire('click');
    expect(rows()).toContain('  + money');
  }
  const one = await shownIn('one.zip', zip({ 'shop/a.txt': '1' }));
  expect([one.told.facts, one.rows()]).toEqual(['1 file, 1B unpacked', ['- shop', '  a.txt 1B']]);
  const none = await shownIn('none.zip', zip({}));
  expect(none.rows()).toEqual(['It has nothing in it.']);
});

test('a file in it stands in the place of the list, and Backspace leads back to its row', async () => {
  using _ = aPage();
  const { rows, button, view, lookAt, shown, el } = await shownIn('a.zip', zip(FILES));
  button('src').fire('click');
  const list = shown.scroller as unknown as El;
  list.scrollTop = 70;
  const row = button('Order.java');
  const inside = await lookAt('Order.java');
  expect(inside.textContent).toBe('class Order {}\n');
  expect(inside.all('span').map(({ textContent }) => textContent)).toContain('class');
  expect(inside.getAttribute('aria-label')).toBe('src/main/app/Order.java');
  expect([list.hidden, shown.scroller, document.activeElement]).toEqual([
    true,
    inside,
    inside,
  ] as never);
  const place = el.children.at(-1) as El;
  list.scrollTop = 0; // as a browser does where nothing is seen
  expect(place.fire('keydown', { key: 'a' })).toBe(false);
  expect(place.fire('keydown', { key: 'Backspace' })).toBe(true);
  expect([list.hidden, list.scrollTop, view()]).toEqual([false, 70, undefined]);
  expect(shown.scroller as unknown).toBe(list);
  expect(document.activeElement as unknown).toBe(row);
  expect(rows()).toContain('- src/main/app');
  // By the button too.
  await lookAt('README.md');
  button('Back to the list').fire('click');
  expect(view()).toBeUndefined();
});

test('a row that is pressed twice is opened once', async () => {
  using _ = aPage();
  const it = await shownIn('a.zip', zip({ 'a.txt': 'one', 'b.txt': 'two' }));
  const [a, b] = [it.button('a.txt'), it.button('b.txt')];
  await it.lookAt('a.txt');
  a.fire('click');
  b.fire('click');
  expect(it.el.all('section').map(({ textContent }) => textContent)).toEqual(['one']);
});

test('a tar shows its links and devices with nothing to press', async () => {
  using _ = aPage();
  const { rows, el } = await shownIn(
    'a.tar',
    tarOf([
      { name: 'bin/run', content: 'x' },
      { name: 'bin/start', type: '2', to: '../../etc/\u202epasswd' },
      { name: 'bin/null', type: '3' },
    ]),
  );
  expect(rows()).toEqual(['- bin', '  null', '  run 1B', '  start → ../../etc/passwd']);
  expect(el.all('button').map(({ textContent }) => textContent)).toEqual(['bin', 'run1B']);
});

test('a sign that turns the reading direction comes out of a zip and is not on the page', async () => {
  using _ = aPage();
  const file = climbs();
  const { entries: found } = await openZip(here(file));
  const name = 'photo\u202egnp.exe';
  const turned = found.find((one) => one.name === name);
  if (turned === undefined) expect.unreachable('it did not arrive');
  // Every reader is told that the name is in UTF-8, by its own head and by the list.
  const data = new DataView(file.buffer);
  const row = Buffer.from(file).lastIndexOf(name) - 46;
  expect([data.getUint16(turned.at + 6, true), data.getUint16(row + 8, true)]).toEqual([
    1 << 11,
    1 << 11,
  ]);
  const { el, rows, lookAt } = await shownIn('climbs.zip', file);
  expect(rows()).toContain('photognp.exe 2B');
  const inside = await lookAt('photognp.exe');
  expect(inside.getAttribute('aria-label')).toBe('photognp.exe');
  expect(el.textContent).toContain('photognp.exe');
  expect(el.textContent).not.toContain('\u202e');
});

const RELEASE: readonly Packed[] = [
  { name: './', type: '5' },
  { name: './shop/', type: '5' },
  {
    name: './shop/noise.bin',
    content: Uint8Array.from({ length: 3_000_000 }, () => Math.random() * 256),
  },
  { name: './shop/notes.txt', content: 'the end\n' },
];

test('a tar in a gzip is unpacked once for its list, and comes over the line once', async () => {
  using _ = aPage();
  for (const name of ['a.tgz', 'a.tar.gz', 'called.gz']) {
    const { rows, lookAt, button, asked, told } = await shownIn(name, gzipSync(tarOf(RELEASE)));
    expect(rows()).toEqual(['- shop', '  noise.bin 3MB', '  notes.txt 8B']);
    expect(told.facts).toBe('2 files, 3MB unpacked');
    const before = asked.length;
    expect((await lookAt('notes.txt')).textContent).toBe('the end\n');
    button('Back').fire('click');
    expect((await lookAt('noise.bin')).textContent).toStartWith('Data3MB.');
    expect(asked).toHaveLength(before);
  }
});

test('an archive that is cut shows what stands before that, and says that it is not all', async () => {
  using _ = aPage();
  const words = 'The rest of this archive cannot be read';
  const packed = gzipSync(tarOf(RELEASE));
  const half = await shownIn('a.tgz', packed.subarray(0, packed.length / 2));
  expect(half.told.facts).toBe('the first file, 3MB unpacked');
  expect(half.el.all('p')[0]?.textContent).toStartWith(words);
  expect(half.rows()).toEqual(['- shop', '  noise.bin 3MB']);
  const tar = entries([
    { name: 'a.txt', content: 'whole' },
    { name: 'b.txt', content: 'line\n'.repeat(1000) },
  ]);
  const cut = await shownIn('a.tar', tar.subarray(0, 3 * 512 + 1000));
  expect(cut.told.facts).toBe('the first 2 files, 5kB unpacked');
  const { textContent } = await cut.lookAt('b.txt');
  expect(textContent).toStartWith('What comes after this cannot be read');
  expect(textContent).toEndWith('line\n'.repeat(200));
  const list = zip({ 'a.txt': 'a', 'b.txt': 'b', 'c.txt': 'c' });
  // Of three rows in its list the second is damaged.
  list[list.length - 22 - 2 * (46 + 5)] = 0;
  const some = await shownIn('a.zip', list);
  expect(some.told.facts).toBe('the first file, 1B unpacked');
  expect(some.el.all('p')[0]?.textContent).toStartWith(words);
  expect(some.rows()).toEqual(['a.txt 1B']);
  const error = await shownIn('a.zip', zip(FILES).subarray(0, 5000)).catch((thrown) => thrown);
  expect(codeIn(error)).toBe('broken');
});

test('of one that is too large there are the first files, and it says that there are more', async () => {
  using _ = aPage();
  const large = { name: 'zeros', content: new Uint8Array(270 * 1024 * 1024) };
  const words = 'This archive is too large to look through all of it.';
  const one = await shownIn('a.tgz', gzipSync(tarOf([large, { name: 'last' }]), { level: 1 }));
  expect(one.told.facts).toBe('the first file, 270MB unpacked');
  expect(one.el.all('p')[0]?.textContent).toBe(`${words} This is the first file of it.`);
  const files = [{ name: 'a.txt', content: 'x' }, large, { name: 'last' }];
  const two = await shownIn('a.tgz', gzipSync(tarOf(files), { level: 1 }));
  expect(two.el.all('p')[0]?.textContent).toBe(`${words} These are the first 2 files.`);
  expect(two.rows()).toEqual(['a.txt 1B', 'zeros 270MB']);
});

test('one that is not read here is named by its first bytes, whatever it is called', async () => {
  using _ = aPage();
  for (const [start, words] of [
    ["7z\xbc\xaf'\x1c", 'Archive, 7-Zip'],
    ['Rar!\x1a\x07', 'Archive, RAR'],
    ['\xfd7zXZ\0', 'Archive, xz'],
    ['BZh9', 'Archive, bzip2'],
    ['(\xb5/\xfd', 'Archive, zstd'],
    ['\0'.repeat(1024), 'Data'],
  ] as const) {
    const { el, shown } = await shownIn('a.zip', Buffer.from(start, 'latin1'));
    expect(el.textContent).toStartWith(words);
    shown.dispose();
  }
  // A tar whose first name begins as a picture does.
  const { rows } = await shownIn('cars.tar', tarOf([{ name: 'BMW/3.txt', content: 'x' }]));
  expect(rows()).toEqual(['- BMW', '  3.txt 1B']);
});

test('a tar without files is empty, and zeros by another name are not', async () => {
  using _ = aPage();
  for (const [name, file] of [
    ['none.tar', new Uint8Array(10_240)],
    ['none.tgz', gzipSync(new Uint8Array(10_240))],
    ['none.tar.gz', gzipSync(new Uint8Array(1024))],
  ] as const) {
    const { rows, told } = await shownIn(name, file);
    expect([name, told.facts, ...rows()]).toEqual([
      name,
      '0 files, 0B unpacked',
      'It has nothing in it.',
    ]);
  }
  for (const [name, file] of [
    ['a.zip', new Uint8Array(10_240)],
    ['a.gz', gzipSync(new Uint8Array(10_240))],
    ['short.tar', new Uint8Array(600)],
  ] as const) {
    expect([name, (await shownIn(name, file)).el.textContent.slice(0, 4)]).toEqual([name, 'Data']);
  }
});

test('a zip that unpacks itself is opened, whatever stands before it', async () => {
  using _ = aPage();
  const program = Buffer.concat([Buffer.from('\x7fELF'), Buffer.alloc(100_000)]);
  const { rows, lookAt } = await shownIn('a.zip', Buffer.concat([program, zip(FILES)]));
  expect(rows()).toContain('README.md 7B');
  expect((await lookAt('README.md')).textContent).toBe('# Shop\n');
  // Without a zip at its end it is what it is.
  expect((await shownIn('a.zip', program)).el.textContent).toStartWith('Program, ELF');
});

test('a tar in a gzip of several parts is all there', async () => {
  const file = tarOf(
    Array.from({ length: 40 }, (_, at) => ({ name: `${at}.txt`, content: `${at}`.repeat(400) })),
  );
  const parts = [0, 1, 2].map((nth) =>
    gzipSync(file.subarray(nth * 9000, nth < 2 ? (nth + 1) * 9000 : undefined)),
  );
  using _ = aPage();
  using __ = asBrowser(...parts);
  const { rows, told, lookAt } = await shownIn('a.tar.gz', Buffer.concat(parts));
  expect([rows().length, told.facts]).toEqual([40, '40 files, 27kB unpacked']);
  expect((await lookAt('39.txt')).textContent).toBe('39'.repeat(400));
});

test('50,000 files: few are drawn, the next ones by a press, and only the list is read', async () => {
  using page = aPage();
  let nodes = 0;
  page.onMade = () => {
    nodes += 1;
  };
  const names = Array.from({ length: 50_000 }, (_, at) => `many/file-${at}.txt`);
  const file = zip({
    'large.iso': Uint8Array.from({ length: 8_000_000 }, () => Math.random() * 256),
    ...Object.fromEntries(names.map((name) => [name, ''])),
  });
  const spent = stopwatch();
  const { rows, button, told, reached } = await shownIn('a.zip', file);
  expect(told.facts).toBe('50,001 files, 8MB unpacked');
  expect(nodes).toBeLessThan(50);
  expect(reached()).toBeLessThan(5_000_000);
  button('many').fire('click');
  expect(nodes).toBeLessThan(13 * STEP);
  expect(rows()).toHaveLength(1 + STEP + 1 + 1);
  expect(rows().slice(-3)).toEqual([
    '  file-499.txt 0B',
    '  Show 500 more of 49,500',
    'large.iso 8MB',
  ]);
  button('Show 500 more').fire('click');
  expect(rows()).toHaveLength(1 + 2 * STEP + 1 + 1);
  expect(rows().slice(-3)[0]).toBe('  file-999.txt 0B');
  expect((document.activeElement as unknown as El).textContent).toContain('file-500.txt');
  expect(nodes).toBeLessThan(25 * STEP);
  expect(spent()).toBeLessThan(4000);
});

test('the last step of a large folder has what is left of it, and no other', async () => {
  using _ = aPage();
  const { rows, button } = await shownIn(
    'a.tar',
    tarOf(Array.from({ length: STEP + 3 }, (_, at) => ({ name: `${at}` }))),
  );
  expect(rows().at(-1)).toBe('Show 3 more of 3');
  button('Show 3').fire('click');
  expect(rows()).toHaveLength(STEP + 3);
  expect(rows().at(-1)).toBe('502 0B');
});

const [packer, python] = [Bun.which('zip'), Bun.which('python3')];
test('what the zip of this machine packs is listed as python lists it, and read', async () => {
  if (packer === null || python === null) return;
  using _ = aPage();
  const dir = mkdtempSync(join(tmpdir(), 'lol-zip-'));
  try {
    const run = (program: string, ...args: readonly string[]): string => {
      const { stdout, stderr, exitCode } = Bun.spawnSync([program, ...args], { cwd: dir });
      if (exitCode !== 0) expect.unreachable(stderr.toString());
      return stdout.toString();
    };
    for (const [name, text] of Object.entries({
      'a.txt': 'hello\n'.repeat(100),
      'größe/b.txt': 'b',
      'größe/tief/c.txt': 'c',
    })) {
      await Bun.write(join(dir, 'in', name), text);
    }
    run(packer, '-r', '-q', 'out.zip', 'in');
    run(packer, '-q', '-P', 'secret', 'out.zip', 'in/a.txt');
    run(packer, '-q', '-0', 'out.zip', 'in/größe/b.txt');
    const file = new Uint8Array(await Bun.file(join(dir, 'out.zip')).arrayBuffer());
    const code = 'import sys,zipfile;[print(n) for n in zipfile.ZipFile(sys.argv[1]).namelist()]';
    const names = run(python, '-I', '-X', 'utf8', '-c', code, 'out.zip').trimEnd().split('\n');
    const { told, button, lookAt } = await shownIn('out.zip', file);
    const files = names.filter((name) => !name.endsWith('/'));
    expect(told.facts).toStartWith(`${files.length} files`);
    button('größe').fire('click');
    expect((await lookAt('b.txt')).textContent).toBe('b');
    button('Back').fire('click');
    expect((await lookAt('a.txt')).textContent).toContain('It is locked with a password');
    button('Back').fire('click');
    button('tief').fire('click');
    expect((await lookAt('c.txt')).textContent).toBe('c');
  } finally {
    rmSync(dir, { recursive: true });
  }
});
