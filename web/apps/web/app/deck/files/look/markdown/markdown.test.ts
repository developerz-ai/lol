import { expect, test } from '@ultimat3/testing';
import { again } from '../../../../../../../packages/relay/dev/samples/hostile';
import { drawing, guide, picture } from '../../../../../../../packages/relay/dev/samples/make';
import { aStage } from '../testing/file';
import { aPage, El, type FakePage } from '../testing/page';
import { markdown } from './markdown';

const FILES = {
  '/srv/assets/guide.md': guide(),
  '/srv/assets/orders.svg': drawing(),
  '/srv/assets/hills.png': picture(),
};

const shown = async (
  text: string | Uint8Array,
  more: Readonly<Record<string, Uint8Array>> = {},
) => {
  const at = aStage('/srv/assets/guide.md', { ...FILES, ...more, '/srv/assets/guide.md': text });
  const now = await markdown(at.stage, at.hooks);
  const [scroller] = at.el.children as El[];
  const [page] = (scroller?.children ?? []) as El[];
  if (page === undefined) expect.unreachable('nothing was drawn');
  const texts = (tag: string) => page.all(tag).map(({ textContent }) => textContent);
  return { ...at, shown: now, page, texts };
};

const pageHere = (more = {}): FakePage => aPage({ HTMLElement: El, ...more });

test('a document has its headings, tables, lists and code, and nothing in it is markup', async () => {
  using _ = pageHere();
  const { page, texts } = await shown(guide());
  expect(texts('h3')).toEqual(['Refunds']);
  expect(page.all('h4').map(({ dataset }) => dataset.level)).toEqual(['2', '2', '2']);
  expect([texts('th'), texts('td').length]).toEqual([['Reason', 'Who', 'Share'], 9]);
  expect(
    page
      .all('td')
      .slice(0, 3)
      .map(({ dataset }) => dataset.align),
  ).toEqual(['start', 'center', 'end']);
  // What stands on top of the file, before its first heading.
  expect(texts('pre')[0]).toBe('title: Refunds\nowner: orders');
  expect(texts('pre')[2]).toBe('bun run refund --order 1204   # asks first');
  expect(page.all('pre')[1]?.all('span').length).toBeGreaterThan(5);
  expect(page.textContent).toContain('<script>ran = true</script>');
  expect(page.all('script')).toEqual([]);
  expect(texts('blockquote')).toEqual(['A refund is final. Ask before you send one.']);
});

test('of a very large one the beginning is drawn, and how much that is', async () => {
  using _ = pageHere();
  // Two bytes each letter: the limit falls anywhere, and no line is cut.
  const line = `- ${'ü'.repeat(40)}`;
  const large = `# Changes\n\n${`${line}\n`.repeat(6000)}`;
  const { page, texts, asked } = await shown(large);
  expect(texts('p')).toEqual(['These are the first 256kB of 486kB. “Download” has all of it.']);
  const items = texts('li');
  expect([items.length > 3000, new Set(items).size]).toEqual([true, 1]);
  expect(page.textContent).not.toContain('\ufffd');
  // No more of it was asked for.
  expect(asked.reduce((sum, { length }) => sum + length, 0)).toBeLessThan(300_000);
  // One line is all there is of it.
  expect((await shown('a'.repeat(300_000))).texts('p')[1]).toHaveLength(256 * 1024);
});

test('tasks have a box with a name, beside their words', async () => {
  using _ = pageHere();
  const { page } = await shown('- [x] one\n- [ ] two\n  - three\n- four\n\n7. seven\n\n   more\n');
  const boxes = page.all('input');
  expect(boxes.map((box) => [box.checked, box.disabled, box.attributes['aria-label']])).toEqual([
    [true, true, 'one'],
    [false, true, 'two'],
  ]);
  const [, second] = page.all('li');
  expect(second?.children.map((child) => (child instanceof El ? child.tagName : child))).toEqual([
    'input',
    'two',
    'ul',
  ]);
  expect(page.all('ol').map(({ start }) => start)).toEqual([7]);
  expect(page.all('p').map(({ textContent }) => textContent)).toEqual(['more']);
});

test('a link goes to a file here, to a heading, or asks before it leads away', async () => {
  using _ = pageHere();
  const { page, told } = await shown(
    '# One *two*\n\n[a](../src/a.ts#L2) [b](#one-two) [c](https://example.com/x) [d](javascript:x) [e](/etc)',
  );
  const links = page.all('a');
  expect(links.map(({ textContent, href }) => [textContent, href])).toEqual([
    ['a', '#'],
    ['b', '#'],
    ['c', 'https://example.com/x'],
  ]);
  for (const link of links) expect(link.fire('click', { ctrlKey: false })).toBe(true);
  expect(told.gone).toEqual([['/srv/src/a.ts', 2]]);
  expect(told.links).toEqual(['https://example.com/x']);
  expect(page.all('h3')[0]?.scrolledTo).toBe(true);
  // With Ctrl it is the browser's.
  expect(links[2]?.fire('click', { ctrlKey: true })).toBe(false);
  expect(links[2]).toMatchObject({ target: '_blank', rel: 'noreferrer' });
});

test('pictures come from beside it when they are near, and one on the net is a link', async () => {
  using now = pageHere();
  const it = await shown(
    '![a](orders.svg) ![b](./hills.png) ![c](gone.png) ![](guide.md) ![d](https://example.com/a.png) [![e](https://example.com/b.png)](https://example.com) ![f](/abs.png)',
  );
  const images = it.page.all('img');
  const before = it.asked.length;
  expect(images.map(({ alt, src }) => [alt, src])).toEqual([
    ['a', undefined],
    ['b', undefined],
    ['c', undefined],
    ['', undefined],
  ]);
  for (const image of images) {
    Object.assign(image, {
      replaceWith: (words: string) => {
        image.gone = words;
      },
    });
  }
  now.sight(images, false);
  now.sight(images, true);
  await Bun.sleep(5);
  expect(String(images[0]?.src)).toStartWith('data:image/svg+xml');
  expect(now.urls.has(String(images[1]?.src))).toBe(true);
  // One that is not there, and one that is none.
  expect(images.map(({ gone }) => gone)).toEqual([
    undefined,
    undefined,
    'c',
    '/srv/assets/guide.md',
  ]);
  expect(it.asked.length).toBeGreaterThan(before);
  expect(it.page.all('a').map(({ textContent, title }) => [textContent, title])).toEqual([
    ['d', 'Picture on the net: https://example.com/a.png'],
    ['e', ''],
  ]);
  it.shown.dispose();
  expect([now.urls.size, now.watching()]).toEqual([0, 0]);
});

test('a picture that is small packed and large drawn is its words', async () => {
  using now = pageHere();
  now.onMade = (el) => void Object.assign(el, { naturalWidth: 16_000, naturalHeight: 16_000 });
  const it = await shown('![the hills](hills.png)');
  const images = it.page.all('img');
  now.sight(images, true);
  await Bun.sleep(5);
  expect([it.page.all('img').length, images[0]?.src, now.urls.size]).toEqual([0, undefined, 0]);
  expect(it.page.textContent).toBe('the hills');
});

test('all pictures together have no more pixels than a page can hold', async () => {
  using now = pageHere();
  now.onMade = (el) => void Object.assign(el, { naturalWidth: 8_192, naturalHeight: 8_192 });
  const many = Array.from({ length: 8 }, (_, at) => `![${at}](hills.png?${at})`);
  const it = await shown(many.join(' '));
  now.sight(it.page.all('img'), true);
  for (let left = 400; left > 0 && it.page.all('img').some(({ src }) => !src); left -= 1) {
    await Bun.sleep(5);
  }
  expect([it.page.all('img').length, now.urls.size]).toEqual([4, 4]);
  expect(it.page.textContent.replaceAll(' ', '')).toBe('4567');
  it.shown.dispose();
  expect(now.urls.size).toBe(0);
});

test('the path of a picture that is not there says nothing that is copied and not seen', async () => {
  using now = pageHere();
  const it = await shown('![](x%1b[201~%e2%80%ae.png) ![y%1b](gone.png)');
  const words: unknown[] = [];
  for (const image of it.page.all('img')) {
    Object.assign(image, { replaceWith: (own: string) => words.push(own) });
  }
  now.sight(it.page.all('img'), true);
  await Bun.sleep(5);
  expect(words).toEqual(['/srv/assets/x[201~.png', 'y%1b']);
});

test('a picture that comes after the window was closed is let go of', async () => {
  using now = pageHere();
  const it = await shown('![b](hills.png)');
  now.sight(it.page.all('img'), true);
  it.close();
  it.shown.dispose();
  await Bun.sleep(5);
  expect(now.urls.size).toBe(0);
});

test('code is copied as it is written', async () => {
  const written: string[] = [];
  const clipboard = {
    writeText: async (text: string) => {
      if (written.length > 0) throw new RangeError('not allowed');
      written.push(text);
    },
  };
  using _ = pageHere({ navigator: { clipboard } });
  const { page, told } = await shown('```\na <b>\n```\n\n***\n~~old~~ a  \nb');
  const [button] = page.all('button');
  expect(button?.textContent).toBe('Copy');
  button?.fire('click');
  await Bun.sleep(1);
  expect([written, button?.textContent]).toEqual([['a <b>'], 'Copied']);
  button?.fire('click');
  await Bun.sleep(1);
  expect(told.failures).toHaveLength(1);
  expect([page.all('hr').length, page.all('del').length, page.all('br').length]).toEqual([1, 1, 1]);
});

test('of many large pictures those are shown that a browser can hold', async () => {
  using now = pageHere();
  const large = new Uint8Array(15 * 1024 * 1024);
  large.set(picture().subarray(0, 100));
  const many = Array.from({ length: 40 }, (_, at) => `![${at}](p.png?${at})`);
  // Behind the first one that has no room any more.
  many.splice(9, 0, '![small](small.png)');
  const it = await shown(`${many.join(' ')} ![too large](q.png)`, {
    '/srv/assets/p.png': large,
    '/srv/assets/q.png': new Uint8Array(17 * 1024 * 1024),
    '/srv/assets/small.png': picture(),
  });
  // One that is never shown takes nobody's place.
  now.sight(it.page.all('img').slice(-1), true);
  await Bun.sleep(5);
  now.sight(it.page.all('img'), true);
  for (let left = 400; left > 0 && it.page.all('img').some(({ src }) => !src); left -= 1) {
    await Bun.sleep(5);
  }
  expect([it.page.all('img').length, now.urls.size]).toEqual([9, 9]);
  expect(it.page.all('img').at(-1)?.alt).toBe('small');
  expect(it.page.textContent).toContain('11');
  it.shown.dispose();
  expect(now.urls.size).toBe(0);
  // After some that had no room the others are not even asked for.
  const first = it.asked.filter(({ path, length }) => path.endsWith('p.png') && length === 32_768);
  expect(first.length).toBeLessThan(20);
});

test('drawings that would stop the page are their words, one by one and all together', async () => {
  using now = pageHere();
  const heavy = new TextEncoder().encode(
    `<svg xmlns="http://www.w3.org/2000/svg">${'<rect/>'.repeat(120_000)}</svg>`,
  );
  const files = { '/srv/assets/again.svg': again(), '/srv/assets/heavy.svg': heavy };
  const { page } = await shown('![](again.svg) ![one](heavy.svg) ![two](heavy.svg)', files);
  now.sight(page.all('img'), true);
  for (let left = 200; left > 0 && !page.textContent.includes('two'); left -= 1) await Bun.sleep(5);
  expect(page.textContent).toBe('/srv/assets/again.svg  two');
  expect(page.all('img').map(({ alt }) => alt)).toEqual(['one']);
});
