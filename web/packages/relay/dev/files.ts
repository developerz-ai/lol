// The files of a scripted server: the same small repo in every folder, kept in memory.
import { posix } from 'node:path';
import { MAX_FILE_BYTES } from '@web/protocol';
import type { Files } from '../src/box/files';
import { refuse } from '../src/problem';
import { HOSTILE } from './samples/hostile';
import { SAMPLES } from './samples/make';

const START: Readonly<Record<string, string>> = {
  'README.md': '# shop\n\nOrders, and what becomes of them.\n',
  'package.json': '{\n  "name": "shop",\n  "type": "module"\n}\n',
  'src/index.ts': "export { refund } from './refund';\nexport { change } from './change';\n",
  'src/refund.ts':
    "import type { Order } from './order';\n\n/** What is given back, in cents. */\nexport const refund = (order: Order): number =>\n  order.lines.reduce((sum, line) => sum + line.refunded, 0);\n",
  'src/change.ts':
    "import type { Order } from './order';\n\n/** Only until it is packed. */\nexport const canChange = (order: Order): boolean => order.packedAt === null;\n",
  'src/order.ts':
    'export interface Order {\n  readonly packedAt: number | null;\n  readonly lines: readonly { readonly refunded: number }[];\n}\n',
  'src/receipt.tsx':
    'import { cents, type Money } from \'./money\';\n\nconst TAX = 0.19;\n\n// One line for each thing that was sent back.\nexport function Receipt(props: { readonly total: Money }) {\n  const due = Math.round(cents(props.total) * TAX);\n  return <p class="receipt">{due / 100} EUR</p>;\n}\n',
  'src/receipt.css': '.receipt {\n  color: #1a7f37;\n  margin: 0 auto; /* in the middle */\n}\n',
  'db/schema.sql':
    "-- What is given back, and why.\ncreate table refunds (\n  id uuid primary key,\n  cents bigint not null check (cents > 0),\n  reason text default 'damaged'\n);\n",
  'bin/deploy': '#!/usr/bin/env bash\nset -euo pipefail\n\necho "to $1" # stage or live\n',
  '.github/workflows/ci.yml':
    'name: ci\non: [push]\njobs:\n  test:\n    runs-on: ubuntu-24.04 # as the servers\n    steps:\n      - run: bun test\n',
  Dockerfile: 'FROM oven/bun:1.5\nWORKDIR /app\nCOPY . .\nCMD ["bun", "src/index.ts"]\n',
  'tests/refund.test.ts': "import { expect, test } from 'bun:test';\n",
};

const BYTES = { ...SAMPLES, ...HOSTILE };
const NAMES = [...Object.keys(START), ...Object.keys(BYTES)];

const made = new Map<string, Promise<Uint8Array<ArrayBuffer>>>();
/** What is in one of them, text or not. */
const bytesOf = (name: string): Promise<Uint8Array<ArrayBuffer>> | undefined => {
  const make = BYTES[name];
  if (make !== undefined && !made.has(name)) made.set(name, Promise.resolve(make()));
  return made.get(name);
};

const stampOf = (text: string): string => new Bun.CryptoHasher('sha256').update(text).digest('hex');

/** The repo a path is in, else the path itself. */
const rootOf = (path: string): string => /^.*?\/workspace\/[^/]+\/[^/]+/.exec(path)?.[0] ?? path;

export const scriptedFiles = (ready: () => void, home: string): Files => {
  const kept = new Map<string, string>();
  const at = (path: string): { readonly root: string; readonly name: string } => {
    ready();
    const root = rootOf(path);
    return { root, name: path === root ? '' : path.slice(root.length + 1) };
  };
  const wholeOf = async (path: string): Promise<Uint8Array<ArrayBuffer>> => {
    const { name } = at(path);
    const text = kept.get(path) ?? START[name];
    const bytes = text === undefined ? await bytesOf(name) : new TextEncoder().encode(text);
    if (bytes === undefined) throw refuse('not_found', 'It is not there any more.');
    return bytes;
  };
  const textOf = async (path: string): Promise<string> => {
    const bytes = await wholeOf(path);
    if (bytes.length > MAX_FILE_BYTES) throw refuse('too_big', 'This is too large.');
    if (bytes.includes(0)) throw refuse('not_text', 'This is no text.');
    return new TextDecoder().decode(bytes);
  };
  return {
    list: async (dir) => {
      const { name } = at(dir);
      const under = name === '' ? '' : `${name}/`;
      const names = NAMES.filter((each) => each.startsWith(under)).map((each) =>
        each.slice(under.length),
      );
      const dirs = new Set(names.flatMap((each) => each.split('/').slice(0, -1).slice(0, 1)));
      const sizeOf = async (each: string): Promise<number> =>
        START[each]?.length ?? (await bytesOf(each))?.length ?? 0;
      return {
        dir,
        entries: [
          ...[...dirs].sort().map((each) => ({ name: each, kind: 'dir', size: 4096 }) as const),
          ...(await Promise.all(
            names
              .filter((each) => !each.includes('/'))
              .sort()
              .map(
                async (each) =>
                  ({ name: each, kind: 'file', size: await sizeOf(under + each) }) as const,
              ),
          )),
        ],
        more: false,
      };
    },
    changed: async (dir) => {
      const { root } = at(dir);
      return {
        files: [
          { path: `${root}/src/change.ts`, name: 'src/change.ts', state: 'new' },
          { path: `${root}/src/refund.ts`, name: 'src/refund.ts', state: 'changed' },
        ],
        more: false,
      };
    },
    find: async (dirs, paths) =>
      paths.map((path) => {
        const from = path.startsWith('~/') ? home : '/';
        const tries = /^~?\//.test(path)
          ? [posix.join(from, path.replace(/^~?\//, ''))]
          : dirs.flatMap((dir) => [posix.join(dir, path), posix.join(rootOf(dir), path)]);
        for (const each of tries) {
          const { root, name } = at(each);
          if (NAMES.includes(name)) return { path: each, kind: 'file', root };
          const isDir = NAMES.some((file) => file.startsWith(`${name}/`));
          if (name !== '' && isDir) return { path: each, kind: 'dir', root: each };
        }
        return null;
      }),
    names: async (dir) => {
      const { name } = at(dir);
      const under = name === '' ? '' : `${name}/`;
      const names = NAMES.filter((each) => each.startsWith(under));
      return { names: names.map((each) => each.slice(under.length)).sort(), more: false };
    },
    read: async (path) => {
      const text = await textOf(path);
      return { text, stamp: stampOf(text) };
    },
    bytes: async (path, { at: from, length }) => {
      const bytes = await wholeOf(path);
      const part = Buffer.from(bytes.subarray(from, from + length)).toString('base64');
      return { bytes: part, size: bytes.length, stamp: `1-${bytes.length}` };
    },
    write: async (path, text, stamp) => {
      const was = await textOf(path);
      // Another save may have gone through while this one read it.
      if (stampOf(kept.get(path) ?? was) !== stamp) {
        throw refuse('changed', 'The file has changed on the server meanwhile.');
      }
      kept.set(path, text);
      return { stamp: stampOf(text) };
    },
  };
};
