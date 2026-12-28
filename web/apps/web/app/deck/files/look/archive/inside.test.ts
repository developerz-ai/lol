// One file of an archive: text, a picture, what is neither, what is locked, and one that is closed or
// lost while it is on its way.
import { gzipSync } from 'node:zlib';
import { expect, test } from '@ultimat3/testing';
import { MAX_FILE_BYTES } from '@web/protocol';
import { picture, zip } from '../../../../../../../packages/relay/dev/samples/make';
import {
  bytesOf,
  drawing,
  joined,
  settled,
  shownIn,
  tarOf,
} from '../../../../../test/archive-file';
import { codeIn } from '../errors';
import { aStage } from '../testing/file';
import { aPage } from '../testing/page';
import { zipOf } from '../zip';
import { archive } from './archive';

test('a picture is drawn from its bytes, and let go of on the way back', async () => {
  using page = aPage();
  drawing(page, true);
  const large = joined(picture(), new Uint8Array(2 * MAX_FILE_BYTES));
  const file = tarOf([
    { name: 'hills.png', content: large },
    // By its name it is one, and by its first bytes text.
    { name: 'words.png', content: 'BMW and Audi' },
    { name: 'page.svg', content: '<svg onload="alert(1)"/>' },
  ]);
  const { lookAt, button, shown } = await shownIn('a.tar', file);
  const [image] = (await lookAt('hills.png')).all('img');
  const blob = page.urls.get(String(image?.src));
  expect([blob?.type, blob?.size, image?.alt]).toEqual(['image/png', large.length, 'hills.png']);
  button('Back').fire('click');
  expect(page.urls.size).toBe(0);
  expect((await lookAt('words.png')).textContent).toBe('BMW and Audi');
  button('Back').fire('click');
  expect((await lookAt('page.svg')).textContent).toBe('<svg onload="alert(1)"/>');
  button('Back').fire('click');
  await lookAt('hills.png');
  shown.dispose();
  expect(page.urls.size).toBe(0);
});

test('what cannot be shown is named, with its size', async () => {
  using page = aPage();
  drawing(page, false);
  const png = picture();
  const huge = joined(png, new Uint8Array(17 * 1024 * 1024));
  const file = zip({
    program: '\x7fELF\0\0',
    'odd.bin': new Uint8Array([1, 0, 2]),
    'old.txt': Buffer.from('caf\xe9 au lait', 'latin1'),
    'hills.png': png,
    'huge.png': huge,
    empty: '',
  });
  const { lookAt, button } = await shownIn('a.zip', file);
  for (const [name, words] of [
    ['program', 'Program, ELF6B. This kind of file cannot be shown here.'],
    ['odd.bin', 'Data3B. This kind of file cannot be shown here.'],
    ['old.txt', 'Data12B. This kind of file cannot be shown here.'],
    ['hills.png', /^Picture, PNG\d+kB\. This kind/],
    ['huge.png', 'huge.pngThis shows files of up to 16 MB.'],
    ['empty', 'Empty fileIt has nothing in it.'],
  ] as const) {
    const { textContent } = await lookAt(name);
    if (typeof words === 'string') expect(textContent).toBe(words);
    else expect(textContent).toMatch(words);
    button('Back').fire('click');
  }
  expect(page.urls.size).toBe(0);
});

test('a picture that is small packed and large drawn is not drawn', async () => {
  const file = zip({ 'hills.png': picture() });
  for (const [size, isShown] of [
    [[8192, 8192], true],
    [[8193, 8192], false],
    [[16_000, 16_000], false],
    [[1, 67_108_865], false],
  ] as const) {
    using page = aPage();
    const drawn = drawing(page, true, [...size]);
    const { lookAt, told, shown } = await shownIn('a.zip', file);
    const inside = await lookAt('hills.png');
    const [width, height] = size;
    const words = `hills.pngIt has ${width} × ${height} pixels, which is too much to draw here.`;
    expect([size, inside.textContent, inside.all('img').length, drawn(), page.urls.size]).toEqual(
      isShown ? [size, '', 1, 1, 1] : [size, words, 0, 0, 0],
    );
    shown.dispose();
    expect([page.urls.size, told.failures]).toEqual([0, []]);
  }
  // Alone in a gzip there is no list to stay at.
  using page = aPage();
  const drawn = drawing(page, true, [16_000, 16_000]);
  const refused = await shownIn('hills.png.gz', gzipSync(picture())).catch((thrown) => thrown);
  expect([codeIn(refused), drawn(), page.urls.size]).toEqual(['manyPixels', 0, 0]);
});

test('a picture that is damaged or cut says so, however late in it that is', async () => {
  using page = aPage();
  const drawn = drawing(page, true);
  for (const more of [1000, 2 * MAX_FILE_BYTES]) {
    const content = joined(picture(), new Uint8Array(more).fill(7));
    const whole = zip({ 'hills.png': content });
    const list = new DataView(whole.buffer).getUint32(whole.length - 6, true);
    const damaged = whole.slice();
    damaged[list + 16] = (damaged[list + 16] ?? 0) ^ 1;
    const short = whole.slice();
    const packed = new DataView(short.buffer);
    packed.setUint32(list + 20, packed.getUint32(list + 20, true) - 20, true);
    const tar = tarOf([{ name: 'hills.png', content }]).subarray(0, 512 + content.length - 9);
    for (const [name, file] of [
      ['damaged.zip', damaged],
      ['short.zip', short],
      ['cut.tar', tar],
      ['cut.tar.gz', gzipSync(tar)],
    ] as const) {
      const { lookAt } = await shownIn(name, file);
      const { textContent } = await lookAt('hills.png');
      expect([name, more, textContent]).toEqual([
        name,
        more,
        'hills.pngThis file cannot be read. It is damaged, or this browser does not know its kind.',
      ]);
    }
  }
  expect([drawn(), page.urls.size]).toEqual([0, 0]);
});

test('one that is not what was packed says so, and its text is there all the same', async () => {
  using page = aPage();
  drawing(page, true);
  const file = zipOf([
    ['a.txt', bytesOf('balance: 1000\n')],
    ['long.txt', bytesOf('1000\n'.repeat(MAX_FILE_BYTES))],
    ['hills.png', picture()],
    ['none', new Uint8Array(0)],
    ['fine.txt', bytesOf('1000')],
  ]);
  const list = new DataView(file.buffer).getUint32(file.length - 6, true);
  for (let at = list, nth = 0; nth < 4; nth += 1) {
    file[at + 16] = (file[at + 16] ?? 0) ^ 1;
    at += 46 + (file[at + 28] ?? 0);
  }
  const words = 'This file is damaged: some of it is not what was packed.';
  const { lookAt, button, told } = await shownIn('a.zip', file);
  for (const [name, start] of [
    ['a.txt', `${words}balance: 1000\n`],
    // Only a part of it is there, and nobody knows of that.
    ['long.txt', 'These are the first 256kB of it.1000\n'],
    ['hills.png', 'hills.pngThis file cannot be read. It is damaged'],
    ['none', 'noneThis file cannot be read. It is damaged'],
    ['fine.txt', '1000'],
  ] as const) {
    expect((await lookAt(name)).textContent).toStartWith(start);
    button('Back').fire('click');
  }
  expect([page.urls.size, told.failures]).toEqual([0, []]);
});

test('one with a password, or packed in another way, says so, and the list stays', async () => {
  using _ = aPage();
  const file = zip({
    // What comes with the size of the file ends in it.
    pad: Uint8Array.from({ length: 200_000 }, () => Math.random() * 256),
    locked: 'secret',
    'odd.txt': 'x',
    'new.txt': 'x',
    lost: 'x',
    fine: 'fine',
  });
  const data = new DataView(file.buffer);
  const list = data.getUint32(file.length - 6, true);
  /** The rows of its list, in the order they were packed. */
  const rows: number[] = [];
  for (let at = list; data.getUint32(at, true) === 0x02014b50; ) {
    rows.push(at);
    at += 46 + data.getUint16(at + 28, true);
  }
  const [, locked = 0, odd = 0, newer = 0, lost = 0] = rows;
  data.setUint16(locked + 8, 1, true);
  data.setUint16(odd + 10, 77, true);
  data.setUint16(newer + 10, 93, true);
  data.setUint32(lost + 42, 3, true);
  const { lookAt, button, rows: seen, told, asked } = await shownIn('a.zip', file);
  const before = asked.length;
  for (const [name, words] of [
    ['locked', 'It is locked with a password, so it cannot be shown here.'],
    ['odd.txt', 'It is packed with #77, which browsers cannot unpack.'],
    ['new.txt', 'It is packed with zstd, which browsers cannot unpack.'],
    ['lost', 'This file cannot be read.'],
    ['fine', 'fine'],
  ] as const) {
    expect((await lookAt(name)).textContent).toContain(words);
    button('Back').fire('click');
    // The list says it: nothing of the file itself is asked for.
    if (name !== 'lost' && name !== 'fine') expect(asked).toHaveLength(before);
  }
  expect(seen()).toHaveLength(6);
  expect(told.failures).toEqual([]);
});

test('a file that is packed alone is shown at once', async () => {
  using _ = aPage();
  const log = 'GET /orders 200\n'.repeat(500);
  const { el, told, shown } = await shownIn('app.log.gz', gzipSync(log));
  expect([el.textContent, told.facts]).toEqual([log, '8kB unpacked']);
  expect([el.all('ul'), el.all('button')]).toEqual([[], []]);
  const [reader] = el.all('section');
  expect([shown.scroller as unknown, reader?.getAttribute('aria-label')]).toEqual([
    reader,
    'app.log',
  ]);
  shown.dispose();

  const long = await shownIn('app.log.gz', gzipSync(`a${'é'.repeat(MAX_FILE_BYTES)}`));
  expect(long.told.facts).toBe('');
  const [note = '', text] = (long.el.all('section')[0]?.children ?? []).map((one) =>
    typeof one === 'string' ? one : one.textContent,
  );
  expect(note).toBe('These are the first 256kB of it.');
  // Its last letter is cut in half, and left out.
  expect(text).toBe(`a${'é'.repeat(MAX_FILE_BYTES / 2 - 1)}`);

  // A thousand times what it is, and it says that it is one byte.
  const bomb = gzipSync(new Uint8Array(200 * 1024 * 1024).fill(65));
  new DataView(bomb.buffer, bomb.byteOffset).setUint32(bomb.length - 4, 1, true);
  const large = await shownIn('large.gz', bomb);
  expect(large.el.textContent).toHaveLength(
    'These are the first 256kB of it.'.length + MAX_FILE_BYTES,
  );

  const damaged = gzipSync(log);
  const broken = await shownIn('b.gz', damaged.subarray(0, 12)).catch((thrown) => thrown);
  expect(codeIn(broken)).toBe('broken');
});

test('a picture and a program in a gzip are what they are', async () => {
  using page = aPage();
  drawing(page, true);
  const image = await shownIn('hills.png.gz', gzipSync(picture()));
  expect(image.el.all('img')).toHaveLength(1);
  image.shown.dispose();
  expect(page.urls.size).toBe(0);
  const program = await shownIn('tool.gz', gzipSync(joined(bytesOf('\x7fELF'), new Uint8Array(9))));
  expect(program.el.textContent).toBe('Program, ELF13B. This kind of file cannot be shown here.');
  const none = await shownIn('none.gz', gzipSync(''));
  expect(none.el.textContent).toBe('Empty fileIt has nothing in it.');
});

test('a look that nobody waits for any more leaves nothing behind', async () => {
  using page = aPage();
  const made: string[] = [];
  drawing(page, true);
  const { onMade } = page;
  page.onMade = (el) => {
    made.push(el.tagName);
    onMade?.(el);
  };
  const file = tarOf([
    { name: 'pad', content: new Uint8Array(200_000) },
    { name: 'hills.png', content: picture() },
    { name: 'a.txt', content: 'a' },
  ]);
  const { button, view, lookAt, shown, told, close } = await shownIn('a.tar', file);
  for (const name of ['a.txt', 'hills.png']) {
    button(name).fire('click');
    button('Back').fire('click');
    await Bun.sleep(20);
  }
  expect(made.filter((tag) => tag === 'pre' || tag === 'img')).toEqual([]);
  button('hills.png').fire('click');
  button('Back').fire('click');
  expect((await lookAt('a.txt')).textContent).toBe('a');
  await Bun.sleep(20);
  expect([view()?.textContent, page.urls.size]).toEqual(['a', 0]);
  button('Back').fire('click');
  button('hills.png').fire('click');
  close();
  shown.dispose();
  await Bun.sleep(20);
  expect([page.urls.size, told.failures]).toEqual([0, []]);
});

test('when the file is another one by now, that is said of all of it', async () => {
  using _ = aPage();
  const files: Record<string, Uint8Array> = {
    '/a.tar': tarOf([
      { name: 'pad', content: new Uint8Array(200_000) },
      { name: 'late.txt', content: 'x' },
    ]),
  };
  const { el, stage, hooks, told } = aStage('/a.tar', files);
  await archive(stage, hooks);
  files['/a.tar'] = new Uint8Array(300_000);
  el.all('button')
    .find(({ textContent }) => textContent.includes('late'))
    ?.fire('click');
  await settled(() => told.failures.length > 0);
  expect(told.failures.map(codeIn)).toEqual(['changed']);
});

test('while a file is on its way that is said, after a moment', async () => {
  using _ = aPage();
  const { stage, hooks, el } = aStage('/a.tar', {
    '/a.tar': tarOf([
      { name: 'pad', content: new Uint8Array(200_000) },
      { name: 'late.txt', content: 'there' },
    ]),
  });
  let go = (): void => undefined;
  const shown = await archive(stage, hooks);
  const read = stage.source.read.bind(stage.source);
  stage.source.read = async (at, length) => {
    await new Promise<void>((resolve) => {
      go = resolve;
    });
    return read(at, length);
  };
  el.all('button')
    .find(({ textContent }) => textContent.includes('late'))
    ?.fire('click');
  const words = (): string | undefined => el.all('section')[0]?.textContent;
  expect(words()).toBe('');
  await settled(() => words() === 'Loading');
  go();
  await settled(() => words() === 'there');
  shown.dispose();
});
