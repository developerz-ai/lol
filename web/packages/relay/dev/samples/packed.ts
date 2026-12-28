// Files that hold other files: what a shop has released, and what is added to it.
import { gzipSync } from 'node:zlib';
import { type Bytes, bytesOf, joined } from './bytes';
import { picture, png } from './pictures';

/** That its name is in UTF-8: without it a reader may take it for the letters of an old PC. */
const UTF8 = 1 << 11;

/** Packed, with what a zip says of each: the reader of the page has to unpack it. */
export const zip = (files: Readonly<Record<string, Uint8Array | string>>): Bytes => {
  const heads: Uint8Array[] = [];
  const list: Uint8Array[] = [];
  let at = 0;
  for (const [name, content] of Object.entries(files)) {
    const bytes = typeof content === 'string' ? bytesOf(content) : content;
    const packed = new Uint8Array(Bun.deflateSync(bytes as Bytes));
    const named = bytesOf(name);
    const head = new DataView(new ArrayBuffer(30));
    head.setUint32(0, 0x04034b50, true);
    head.setUint16(4, 20, true);
    head.setUint16(6, UTF8, true);
    head.setUint16(8, 8, true);
    head.setUint32(14, Bun.hash.crc32(bytes), true);
    head.setUint32(18, packed.length, true);
    head.setUint32(22, bytes.length, true);
    head.setUint16(26, named.length, true);
    heads.push(new Uint8Array(head.buffer), named, packed);
    const row = new DataView(new ArrayBuffer(46));
    row.setUint32(0, 0x02014b50, true);
    row.setUint16(6, 20, true);
    row.setUint16(8, UTF8, true);
    row.setUint16(10, 8, true);
    row.setUint32(16, head.getUint32(14, true), true);
    row.setUint32(20, packed.length, true);
    row.setUint32(24, bytes.length, true);
    row.setUint16(28, named.length, true);
    row.setUint32(42, at, true);
    list.push(new Uint8Array(row.buffer), named);
    at += 30 + named.length + packed.length;
  }
  const rows = joined(...list);
  const end = new DataView(new ArrayBuffer(22));
  const count = Object.keys(files).length;
  end.setUint32(0, 0x06054b50, true);
  end.setUint16(8, count, true);
  end.setUint16(10, count, true);
  end.setUint32(12, rows.length, true);
  end.setUint32(16, at, true);
  return joined(...heads, rows, new Uint8Array(end.buffer));
};

const BLOCK = 512;
/** 1 March 2026, in seconds. */
const MADE = 1_772_323_200;

interface Packed {
  readonly name: string;
  /** `0` a file, `2` a link, `5` a folder; `g` and `x` say more of what comes after them. */
  readonly is: '0' | '2' | '5' | 'g' | 'x';
  readonly content?: Bytes;
  readonly to?: string;
  readonly isRun?: boolean;
}

/** One after the other, each under a head of its own: https://www.gnu.org/software/tar/manual/html_node/Standard.html */
const tar = (files: readonly Packed[]): Bytes => {
  const parts = files.flatMap(({ name, is, content = new Uint8Array(), to = '', isRun }) => {
    const head = new Uint8Array(BLOCK);
    const put = (at: number, text: string): void => head.set(bytesOf(text), at);
    const octal = (value: number, length: number): string =>
      `${value.toString(8).padStart(length - 1, '0')}\0`;
    put(0, name);
    put(100, octal(isRun === true || is === '5' ? 0o755 : 0o644, 8));
    put(108, octal(0, 8));
    put(116, octal(0, 8));
    put(124, octal(content.length, 12));
    put(136, octal(MADE, 12));
    put(148, ' '.repeat(8));
    put(156, is);
    put(157, to);
    put(257, 'ustar\x0000');
    put(265, 'root');
    put(297, 'root');
    const sum = head.reduce((total, byte) => total + byte, 0);
    put(148, `${sum.toString(8).padStart(6, '0')}\0 `);
    return [head, content, new Uint8Array(-content.length & (BLOCK - 1))];
  });
  return joined(...parts, new Uint8Array(BLOCK * 2));
};

/** What a head has no room for: `30 path=…`, and the 30 counts itself. */
const said = (key: string, value: string): Bytes => {
  const rest = ` ${key}=${value}\n`;
  const length = rest.length + String(rest.length + 2).length;
  return bytesOf(`${length}${rest}`);
};

const LONG =
  'docs/guide/what-to-do-when-a-parcel-comes-back-and-nobody-knows-who-has-sent-it-or-what-was-in-it-at-first.md';

/** As GitHub packs a release: a note of its commit before all else, and one before a long name. */
export const release = (): Bytes => {
  const root = 'shop-1.4.0/';
  const file = (name: string, content: string | Bytes): Packed => ({
    name: root + name,
    is: '0',
    content: typeof content === 'string' ? bytesOf(content) : content,
  });
  const folder = (name: string): Packed => ({ name: root + name, is: '5' });
  return new Uint8Array(
    gzipSync(
      tar([
        { name: 'pax_global_header', is: 'g', content: said('comment', '4d7a2146'.repeat(5)) },
        folder(''),
        file('README.md', '# shop 1.4.0\n\nOrders, and what becomes of them.\n'),
        folder('assets/'),
        file('assets/hills.png', picture(240, 150)),
        folder('bin/'),
        { ...file('bin/deploy', '#!/usr/bin/env bash\necho "to $1"\n'), isRun: true },
        folder('docs/'),
        folder('docs/guide/'),
        file('docs/guide/refunds.md', '# Refunds\n\nA refund is final. Ask before you send one.\n'),
        { name: 'x', is: 'x', content: said('path', root + LONG) },
        file(LONG.slice(0, 80), '# Lost and found\n'),
        { name: `${root}run`, is: '2', to: 'bin/deploy' },
      ]),
    ),
  );
};

/** Without its folders: many programs write only the names of the files. */
export const plugin = (): Bytes =>
  zip({
    'manifest.json':
      '{\n  "name": "shop-labels",\n  "version": "0.3.1",\n  "main": "src/index.js"\n}\n',
    'README.md': '# Labels\n\nPrints a label for each parcel.\n',
    'src/index.js':
      "import { cents } from './lib/money.js';\n\nexport const label = (order) => cents(order);\n",
    'src/lib/money.js': 'export const cents = ({ total }) => (total / 100).toFixed(2);\n',
    'icons/label.png': png(64, 64, (x, y) =>
      Math.hypot(x - 0.25, y - 0.5) < 0.1 ? [0, 0, 0, 0] : [230, 150 + 60 * y, 60, 255],
    ),
  });
