// The frame around the viewers, as its script is loaded and mounted by the files window: the buttons
// in its head, the keys, a link, a download, and what it says when something is wrong.
import { Database } from 'bun:sqlite';
import { afterEach, beforeEach } from 'bun:test';
import { join } from 'node:path';
import { buildIslands } from '@ultimat3/cli';
import { expect, type MountedIsland, mountIsland, test } from '@ultimat3/testing';
import { picture } from '../../../../../../packages/relay/dev/samples/make';
import { furnish } from '../../../../test/stage';
import type { LookProps } from './contract';
import { answering } from './testing/file';

/** The first test builds the island, and on a busy machine that takes its time. */
const BUILD_MS = 240_000;

const root = join(import.meta.dir, '../../../../../..');
const file = 'apps/web/app/deck/files/look/look.island.tsx';

type Fake = NonNullable<ReturnType<MountedIsland['find']>>;
type Loose = Record<string, unknown>;

/** What the viewers call on elements and the micro-DOM has not. */
const enrich = (more: Loose): void => {
  const proto = globalThis.Element.prototype as unknown as Loose;
  Object.assign(proto, more);
  proto.append = function (this: Element, ...children: (Element | string)[]) {
    for (const child of children) {
      this.appendChild(typeof child === 'string' ? document.createTextNode(child) : child);
    }
  };
  proto.replaceChildren = function (this: Element, ...children: Element[]) {
    this.textContent = '';
    this.append(...children);
  };
  proto.after = function (this: Element, next: Element) {
    this.parentNode?.insertBefore(next, this.nextSibling);
  };
  // A picture has loaded a moment after it has an address.
  Object.defineProperty(proto, 'src', {
    configurable: true,
    get(this: Element) {
      return this.getAttribute('src');
    },
    set(this: Element, address: string) {
      this.setAttribute('src', address);
      queueMicrotask(() => (this as unknown as Fake).listenerFor('load')?.(new Event('load')));
    },
  });
  furnish();
  (document as unknown as Loose).adoptedStyleSheets ??= [];
};

const downloads: { name: string; href: string }[] = [];
const saving = {
  click(this: { readonly download: string; readonly href: string }) {
    downloads.push({ name: this.download, href: this.href });
  },
};
const urls = new Map<string, Blob>();
const { createObjectURL, revokeObjectURL } = URL;

beforeEach(() => {
  URL.createObjectURL = (blob) => {
    urls.set(`blob:${urls.size}`, blob as Blob);
    return `blob:${urls.size - 1}`;
  };
  URL.revokeObjectURL = (url) => void urls.delete(url);
});
afterEach(() => {
  Object.assign(URL, { createObjectURL, revokeObjectURL });
  urls.clear();
  downloads.length = 0;
});

class Watch {
  observe(): void {}
  disconnect(): void {}
}

interface Given {
  readonly read?: LookProps['read'];
  readonly files?: Readonly<Record<string, Uint8Array | string>>;
  /** What every element has besides. */
  readonly elements?: Loose;
}

const mounted = async (path: string, given: Given, isWaited = true) => {
  const { files = {}, elements = {}, read = answering(files).read } = given;
  let tools: Fake | undefined;
  const gone: unknown[] = [];
  const texts: string[] = [];
  const props = {
    path,
    read,
    go: (...to: unknown[]) => void gone.push(to),
    onText: () => void texts.push(path),
    focus: true,
    // Its head is made by the deck; here with the page the mount has just made.
    get tools() {
      tools ??= document.createElement('div') as unknown as Fake;
      return tools;
    },
  };
  const it = await mountIsland({
    build: buildIslands,
    root,
    file,
    props,
    globals: {
      HTMLElement: Object,
      HTMLMediaElement: class {},
      // The first thing it makes, before it touches the page.
      CSSStyleSheet: class {
        constructor() {
          enrich(elements);
        }
        replaceSync(): void {}
      },
      IntersectionObserver: Watch,
      ResizeObserver: Watch,
    },
  });
  const head = (): Fake => tools ?? expect.unreachable('no tools');
  const look = (): Fake => it.find('section') ?? expect.unreachable('no frame');
  const until = async (seen: () => boolean): Promise<void> => {
    const end = performance.now() + 4000;
    while (!seen() && performance.now() < end) {
      await Bun.sleep(1);
      it.flush();
    }
    expect(seen()).toBe(true);
  };
  const button = (words: string): Fake => {
    const all = [...it.all('button'), ...it.all('a'), ...head().querySelectorAll('button')];
    const found = all.find(
      (each) => each.textContent.trim() === words || each.getAttribute('aria-label') === words,
    );
    return found ?? expect.unreachable(`nothing says "${words}"`);
  };
  const press = (words: string): boolean =>
    it.fire(button(words), 'click', { preventDefault: () => undefined });
  /** Whether it took the key for itself. */
  const key = (name: string, more: Loose = {}): boolean => {
    let isTaken = false;
    it.fire(look(), 'keydown', {
      key: name,
      target: look(),
      preventDefault: () => {
        isTaken = true;
      },
      ...more,
    });
    return isTaken;
  };
  if (isWaited) await until(() => !look().hasAttribute('aria-busy'));
  return { it, head, look, until, button, press, key, gone, texts };
};

test(
  'a file nothing draws says what it is, how large, and is downloaded as it is',
  async () => {
    const at = await mounted('/srv/a.bin', {
      files: { '/srv/a.bin': '\0\x01\x02' },
      elements: saving,
    });
    using _ = at.it;
    expect(at.look().textContent).toContain('Data');
    expect(at.look().getAttribute('aria-label')).toBe('File a.bin, 3B');
    expect(at.head().textContent).toContain('3B');
    at.press('Download');
    await at.until(() => downloads.length === 1);
    const [saved] = downloads;
    const blob = urls.get(saved?.href ?? '');
    // Opened by mistake it must not be a page of ours.
    expect([saved?.name, blob?.type, blob?.size]).toEqual(['a.bin', 'application/octet-stream', 3]);
    await at.until(() => at.button('Download') !== undefined);
    // No zoom, nothing to scroll: the keys are the browser's.
    for (const name of ['+', '-', '0', 'ArrowDown', ' ', 'Enter', 'a'])
      expect(at.key(name)).toBe(false);
  },
  { timeoutMs: BUILD_MS },
);

/** As a browser that has read it: 960 × 600 in a window of 480 × 300. */
const readable = {
  ...{ decode: async () => undefined, naturalWidth: 960, naturalHeight: 600 },
};

test(
  'a picture is made larger and moved by buttons and keys',
  async () => {
    const at = await mounted('/a.png', { files: { '/a.png': picture() }, elements: readable });
    using _ = at.it;
    const surface = at.it.find('img')?.parentNode ?? expect.unreachable('no surface');
    Object.assign(surface, { clientWidth: 480, clientHeight: 300 });
    expect(at.key('0')).toBe(true);
    const zoom = () => at.it.find('button[title="Show all of it"]')?.textContent;
    await at.until(() => zoom() === '50%');
    at.press('Larger');
    await at.until(() => zoom() === '75%');
    expect(at.key('+')).toBe(true);
    expect(at.key('-')).toBe(true);
    at.press('Smaller');
    await at.until(() => zoom() === '50%');
    at.key('=');
    expect(at.key('ArrowLeft')).toBe(true);
    expect(at.it.find('img')?.getAttribute('style') ?? '').not.toContain('translate(0px, 0px)');
    at.it.fire('button[title="Show all of it"]', 'click');
    await at.until(() => zoom() === '50%');
    // A shortcut of the browser or of the deck is not for it.
    expect([at.key('+', { ctrlKey: true }), at.key('-', { altKey: true })]).toEqual([false, false]);
    // What is typed in a field of a viewer, or moves its slider, is not for it either.
    for (const localName of ['input', 'textarea', 'select']) {
      expect([localName, at.key('ArrowLeft', { target: { localName } })]).toEqual([
        localName,
        false,
      ]);
    }
    expect(at.head().textContent).toContain('960 × 600');
  },
  { timeoutMs: BUILD_MS },
);

test(
  'a document scrolls by the keys, and says where a link leads before it opens',
  async () => {
    const files = { '/srv/a.md': '[out](https://example.com/x) [in](b.ts#L3)' };
    const at = await mounted('/srv/a.md', { files });
    using _ = at.it;
    const scrolled: unknown[] = [];
    const scroller = at.it.find('p')?.parentNode?.parentNode as unknown as Loose;
    Object.assign(scroller, {
      ...{ clientHeight: 100, scrollHeight: 5000, scrollTop: 250 },
      scrollBy: (by: unknown) => scrolled.push(by),
    });
    for (const name of ['ArrowDown', 'PageDown', ' ', 'PageUp', 'Home', 'End'])
      expect(at.key(name)).toBe(true);
    expect(scrolled).toEqual([
      { left: 0, top: 60 },
      ...[90, 90, -90, -250, 4750].map((top) => ({ top })),
    ]);
    // On a button inside, the space bar presses that.
    expect(at.key(' ', { target: {} })).toBe(false);
    expect(at.it.find('[role="alert"]')).toBeNull();
    at.press('out');
    await at.until(() => at.it.text('[role="alert"]').includes('https://example.com/x'));
    at.press('Stay here');
    await at.until(() => at.it.find('[role="alert"]') === null);
    at.press('out');
    await at.until(() => at.it.find('[role="alert"]') !== null);
    expect(at.button('Open in a new tab').getAttribute('href')).toBe('https://example.com/x');
    at.press('in');
    expect(at.gone).toEqual([['/srv/b.ts', 3]]);
  },
  { timeoutMs: BUILD_MS },
);

test(
  'what goes wrong is said, and tried again',
  async () => {
    const { read } = answering({ '/a.bin': '\0' });
    let isUp = false;
    const at = await mounted('/a.bin', {
      read: async (...given) =>
        isUp ? read(...given) : { why: { code: 'forbidden', message: 'You may not read it.' } },
    });
    using _ = at.it;
    expect(at.it.text('[role="alert"]')).toContain('You may not read it.');
    isUp = true;
    at.press('Try again');
    await at.until(() => at.look().textContent.includes('Data'));
    expect(at.it.find('[role="alert"]')).toBeNull();
  },
  { timeoutMs: BUILD_MS },
);

test(
  'a name out of the file that stands in what went wrong is only what is seen',
  async () => {
    const buffers = [{ uri: 'x%1b[201~.bin', byteLength: 4 }];
    const model = JSON.stringify({ asset: { version: '2.0' }, buffers });
    const at = await mounted('/a.gltf', { files: { '/a.gltf': model } });
    using _ = at.it;
    expect(at.it.text('[role="alert"]')).toContain('x[201~.bin, which it is made of');
    expect(at.it.text('[role="alert"]')).not.toContain('\u001b');
  },
  { timeoutMs: BUILD_MS },
);

const focus = (element: Fake): void => (element as unknown as HTMLElement).focus();

/** Two tables: more of it than comes with its first bytes. */
const database = (rows: number, second: string): Uint8Array => {
  using made = new Database(':memory:');
  for (const [name, value] of [
    ['one', 'x'],
    [second, 'y'],
  ] as const) {
    made.run(`CREATE TABLE ${name} (${value})`);
    made.run(
      `WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < ${rows}) INSERT INTO ${name} SELECT '${value.repeat(40)}' || i FROM n`,
    );
  }
  return made.serialize();
};

test(
  'a database that was written to meanwhile is read anew, and the same table of it is open',
  async () => {
    const files: Record<string, Uint8Array> = { '/a.db': database(2000, 'two') };
    const at = await mounted('/a.db', { files });
    using _ = at.it;
    const open = () => at.it.find('[aria-selected="true"]')?.textContent;
    const facts = () => at.look().getAttribute('aria-label');
    await at.until(() => facts()?.includes('2,000 rows') === true);
    files['/a.db'] = database(3000, 'two');
    at.press('two');
    await at.until(() => at.it.find('[role="alert"]') !== null);
    expect(at.it.text('[role="alert"]')).toContain('has changed on the server');
    // By itself nothing begins again.
    await Bun.sleep(20);
    expect([open(), facts()?.includes('rows')]).toEqual(['two', false]);
    focus(at.button('Try again'));
    at.press('Try again');
    // The button is gone, and the keys are not the page's.
    expect(document.activeElement).toBe(at.look() as never);
    await at.until(() => facts()?.includes('3,000 rows') === true);
    expect([open(), at.it.find('[role="alert"]')]).toEqual(['two', null]);
    expect(at.it.text('td[aria-colindex="2"]')).toBe(`${'y'.repeat(40)}1`);
    // A table that is no longer there cannot be open.
    files['/a.db'] = database(4000, 'three');
    at.press('one');
    await at.until(() => at.it.find('[role="alert"]') !== null);
    at.press('two');
    at.press('Try again');
    await at.until(() => facts()?.includes('4,000 rows') === true);
    expect(open()).toBe('one');
    // When all of it cannot be read, that is said by the frame, and the table is not forgotten.
    files['/a.db'] = database(2000, 'three');
    at.press('three');
    await at.until(() => at.it.find('[role="alert"]') !== null);
    delete files['/a.db'];
    at.press('Try again');
    await at.until(() => at.it.text('[role="alert"]').includes('It is not there.'));
    files['/a.db'] = database(5000, 'three');
    focus(at.button('Try again'));
    at.press('Try again');
    expect(document.activeElement).toBe(at.look() as never);
    await at.until(() => facts()?.includes('5,000 rows') === true);
    expect(open()).toBe('three');
  },
  { timeoutMs: BUILD_MS },
);

test(
  'when what has the keys can no longer be shown, the window has them',
  async () => {
    const at = await mounted('/a.md', { files: { '/a.md': '```\nls\n```' } });
    using _ = at.it;
    const writeText = () => Promise.reject(new RangeError('not allowed'));
    Object.defineProperty(navigator, 'clipboard', { value: { writeText }, configurable: true });
    focus(at.button('Copy'));
    at.press('Copy');
    await at.until(() => at.it.find('[role="alert"]') !== null);
    Reflect.deleteProperty(navigator, 'clipboard');
    expect(document.activeElement).toBe(at.look() as never);
  },
  { timeoutMs: BUILD_MS },
);

test(
  'a relay from before the viewers is told apart from a file that is broken',
  async () => {
    const invalid = async () => ({ why: { code: 'invalid', message: 'What?' } });
    const old = await mounted('/a.png', { read: invalid });
    using _ = old.it;
    expect(old.it.text('[role="alert"]')).toContain('too old for this');
  },
  { timeoutMs: BUILD_MS },
);

test(
  'one that takes long says how far it is, and closed it asks for nothing more',
  async () => {
    const waits: (() => void)[] = [];
    const { asked, read } = answering({ '/a.bin': '\0' });
    const at = await mounted(
      '/a.bin',
      {
        read: async (...given) => {
          await new Promise<void>((go) => waits.push(go));
          return read(...given);
        },
      },
      false,
    );
    expect(at.it.text('p')).toBe('');
    await Bun.sleep(420);
    await at.until(() => at.it.text('p') === 'Loading');
    at.it[Symbol.dispose]();
    for (const go of waits) go();
    await Bun.sleep(1);
    expect(asked).toHaveLength(1);
  },
  { timeoutMs: BUILD_MS },
);

test(
  'a download can be stopped, and one that fails says why',
  async () => {
    const { read } = answering({ '/a.bin': new Uint8Array(100_000) });
    let mode: 'up' | 'slow' | 'down' = 'up';
    const at = await mounted('/a.bin', {
      read: async (path, part) => {
        if (mode === 'slow' && part.at > 0) await new Promise(() => undefined);
        if (mode === 'down') return { why: { code: 'gone', message: 'It is gone.' } };
        return read(path, part);
      },
    });
    using _ = at.it;
    mode = 'slow';
    at.press('Download');
    await at.until(() => at.head().textContent.includes('0%'));
    at.press('Stop the download');
    await at.until(() => !at.head().textContent.includes('0%'));
    mode = 'down';
    at.press('Download');
    await at.until(() => at.it.text('[role="alert"]').includes('It is gone.'));
    expect(urls.size).toBe(0);
    // What is looked at is still there, and the words go when they are read or tried again.
    expect(at.look().textContent).toContain('Data');
    at.press('Close');
    await at.until(() => at.it.find('[role="alert"]') === null);
    at.press('Download');
    await at.until(() => at.it.find('[role="alert"]') !== null);
    mode = 'slow';
    focus(at.button('Try again'));
    at.press('Try again');
    expect(document.activeElement).toBe(at.look() as never);
    await at.until(() => at.it.find('[role="alert"]') === null);
    expect(at.look().textContent).toContain('Data');
  },
  { timeoutMs: BUILD_MS },
);

test(
  'one that is text under the name of another kind is told to the window',
  async () => {
    const files = { '/a.png': 'version https://git-lfs.github.com/spec/v1\n', '/a.doc': 'NAME\n' };
    for (const path of ['/a.png', '/a.doc']) {
      const at = await mounted(path, { files }, false);
      using _ = at.it;
      await at.until(() => at.texts.length > 0);
      expect([at.texts, at.it.find('[role="alert"]')]).toEqual([[path], null]);
    }
    // One that says what it lacks is not, nor one that is broken.
    const lacking = JSON.stringify({ asset: { version: '2.0' }, buffers: [{ uri: 'ring.bin' }] });
    const model = await mounted('/a.glb', { files: { '/a.glb': lacking } });
    using __ = model.it;
    expect(model.it.text('[role="alert"]')).toContain('ring.bin');
    expect(model.texts).toEqual([]);
    const broken = await mounted('/b.png', { files: { '/b.png': '\0\x01' } });
    using _ = broken.it;
    expect(broken.it.text('[role="alert"]')).toContain('damaged');
    expect(broken.texts).toEqual([]);
  },
  { timeoutMs: BUILD_MS },
);

test(
  'on the page it belongs to it has no file, and leaves it as it is',
  async () => {
    using it = await mountIsland({
      build: buildIslands,
      root,
      file,
      props: {},
      shell: '<p>Here.</p>',
    });
    expect(it.text('p')).toBe('Here.');
  },
  { timeoutMs: BUILD_MS },
);
