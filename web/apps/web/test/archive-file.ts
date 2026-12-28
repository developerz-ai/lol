// For the tests: tars put together head by head, with every kind of entry, also those no program writes;
// a browser that unpacks as browsers do; and an archive on a page that is none, as somebody sees it.
import { gunzipSync } from 'node:zlib';
import { expect } from '@ultimat3/testing';
import { archive } from '../app/deck/files/look/archive/archive';
import type { Bytes } from '../app/deck/files/look/source';
import { aStage } from '../app/deck/files/look/testing/file';
import { El, type FakePage } from '../app/deck/files/look/testing/page';

const BLOCK = 512;
const encoder = new TextEncoder();
export const bytesOf = (text: string): Bytes => encoder.encode(text);
export const joined = (...parts: readonly Uint8Array[]): Bytes =>
  new Uint8Array(Buffer.concat(parts));

export interface Packed {
  readonly name: string;
  readonly type?: string;
  readonly content?: string | Uint8Array;
  readonly to?: string;
  /** What its head says instead of what is true. */
  readonly size?: number | string | Uint8Array;
  readonly prefix?: string;
  /** `ustar` and `00` as POSIX has it; GNU has two blanks, and one from before both has nothing. */
  readonly magic?: string;
  /** Written over all else. */
  readonly more?: (head: Bytes) => void;
}

/** With the sum it has to have. */
export const headOf = (one: Packed): Bytes => {
  const { name, type = '0', content = '', to = '', prefix = '', magic = 'ustar\x0000' } = one;
  const size = one.size ?? Buffer.from(content as string).length;
  const head = new Uint8Array(BLOCK);
  const put = (at: number, value: string | Uint8Array, most: number): void =>
    head.set(Buffer.from(value as string).subarray(0, most), at);
  put(0, name, 100);
  put(100, '0000644\0', 8);
  put(124, typeof size === 'number' ? `${size.toString(8).padStart(11, '0')}\0` : size, 12);
  put(136, '15151515151\0', 12);
  put(148, ' '.repeat(8), 8);
  put(156, type, 1);
  put(157, to, 100);
  put(257, magic, 8);
  put(345, prefix, 155);
  one.more?.(head);
  const sum = head.reduce((all, byte) => all + byte, 0);
  put(148, `${sum.toString(8).padStart(6, '0')}\0 `, 8);
  return head;
};

/** Without the two empty blocks at its end. */
export const entries = (files: readonly Packed[]): Bytes =>
  joined(
    ...files.flatMap((one) => {
      const content = Buffer.from((one.content ?? '') as string);
      return [headOf(one), content, new Uint8Array(-content.length & (BLOCK - 1))];
    }),
  );

export const tarOf = (files: readonly Packed[]): Bytes =>
  joined(entries(files), new Uint8Array(2 * BLOCK));

/** `30 path=a/b.txt`: what a tar says of the file after it. */
export const record = (key: string, value: string): string => {
  const rest = Buffer.byteLength(` ${key}=${value}\n`);
  let length = rest + 1;
  while (String(length).length + rest !== length) length = String(length).length + rest;
  return `${length} ${key}=${value}\n`;
};

/**
 * Bun unpacks every member of a gzip in one go. A browser stops at the first byte behind the one it began
 * with, and what it had unpacked of that same part is lost. This does so, for these members.
 */
export const asBrowser = (...members: readonly Uint8Array[]): Disposable & { began: number } => {
  const own = globalThis.DecompressionStream;
  const made = {
    began: 0,
    [Symbol.dispose]: () => {
      globalThis.DecompressionStream = own;
    },
  };
  const unpacker = () => {
    made.began += 1;
    /** Those that begin with what came until now. */
    let left = members.map((each) => Buffer.from(each));
    let fed = 0;
    return new TransformStream<Uint8Array, Uint8Array>({
      // What it refuses, it refuses as a browser does: the write fails, and with it the stream.
      transform: async (chunk, into) => {
        left = left.filter((each) => each.subarray(fed, fed + chunk.length).equals(chunk));
        fed += chunk.length;
        if (left.length === 0) {
          return Promise.reject(new TypeError('Junk found after end of data.'));
        }
        const member = left.find(({ length }) => length === fed);
        if (member !== undefined) into.enqueue(new Uint8Array(gunzipSync(member)));
      },
      flush: async () => {
        const isWhole = left.some(({ length }) => length === fed);
        if (!isWhole) return Promise.reject(new TypeError('Compressed input was truncated.'));
      },
    });
  };
  // What a function gives back is what `new` gives.
  globalThis.DecompressionStream = function unpacks() {
    return unpacker();
  } as never;
  return made;
};

/** Rows of what is in sight: folders with their sign, and everything under those that are open. */
const rowsOf = (list: El): readonly string[] =>
  list.children.flatMap((li) => {
    if (!(li instanceof El)) return [];
    const [row, inside] = li.children;
    if (!(row instanceof El)) return [li.textContent];
    const words = row.children.slice(-2).map((part) => (part as El).textContent);
    const expanded = row.getAttribute('aria-expanded');
    if (expanded === null) return [words.filter(Boolean).join(' ').trim()];
    const isOpen = expanded === 'true';
    const under = isOpen && inside instanceof El ? rowsOf(inside) : [];
    return [`${isOpen ? '-' : '+'} ${words.at(-1)}`, ...under.map((each) => `  ${each}`)];
  });

export const settled = async (isDone: () => boolean): Promise<void> => {
  for (let tried = 0; tried < 400; tried += 1) {
    if (isDone()) return;
    await Bun.sleep(5);
  }
  expect.unreachable('it did not come');
};

export const shownIn = async (name: string, file: Uint8Array | string) => {
  const made = aStage(`/srv/${name}`, { [`/srv/${name}`]: file });
  const { el, stage, hooks } = made;
  const shown = await archive(stage, hooks);
  const list = (): El => {
    const [first] = el.all('ul');
    return first ?? expect.unreachable('there is no list');
  };
  const button = (words: string): El =>
    el.all('button').find(({ textContent }) => textContent.startsWith(words)) ??
    el.all('button').find(({ textContent }) => textContent.includes(words)) ??
    expect.unreachable(`no button says ${words}`);
  /** What is looked at in place of the list. */
  const view = (): El | undefined => el.all('section')[0];
  const lookAt = async (words: string): Promise<El> => {
    button(words).fire('click');
    await settled(() => (view()?.children.length ?? 0) > 0);
    return view() ?? expect.unreachable('it is not open');
  };
  const reached = (): number => made.asked.reduce((sum, { length }) => sum + length, 0);
  return { ...made, shown, rows: () => rowsOf(list()), button, view, lookAt, reached };
};

/**
 * A browser that can draw a picture, or cannot. It says how large one is when it has loaded it, before
 * anything is drawn. Answers how many were drawn.
 */
export const drawing = (
  page: FakePage,
  isDrawn: boolean,
  [naturalWidth, naturalHeight] = [960, 600],
): (() => number) => {
  let drawn = 0;
  page.onMade = (el) => {
    let src = '';
    Object.defineProperty(el, 'src', {
      get: () => src,
      set: (address: string) => {
        src = address;
        queueMicrotask(() => {
          if (isDrawn) Object.assign(el, { naturalWidth, naturalHeight });
          el.fire(isDrawn ? 'load' : 'error');
        });
      },
    });
    el.decode = async () => {
      drawn += 1;
    };
  };
  return () => drawn;
};
