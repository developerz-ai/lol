// The files of a scripted server: the same small repo in every folder, kept in memory.
import type { Files } from '../src/box/files';
import { refuse } from '../src/problem';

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
  'tests/refund.test.ts': "import { expect, test } from 'bun:test';\n",
};

const stampOf = (text: string): string => new Bun.CryptoHasher('sha256').update(text).digest('hex');

/** The repo a path is in, else the path itself. */
const rootOf = (path: string): string => /^.*?\/workspace\/[^/]+\/[^/]+/.exec(path)?.[0] ?? path;

export const scriptedFiles = (ready: () => void): Files => {
  const kept = new Map<string, string>();
  const at = (path: string): { readonly root: string; readonly name: string } => {
    ready();
    const root = rootOf(path);
    return { root, name: path === root ? '' : path.slice(root.length + 1) };
  };
  const textOf = (path: string): string => {
    const { name } = at(path);
    const text = kept.get(path) ?? START[name];
    if (text === undefined) throw refuse('not_found', 'It is not there any more.');
    return text;
  };
  return {
    list: async (dir) => {
      const { name } = at(dir);
      const under = name === '' ? '' : `${name}/`;
      const names = Object.keys(START)
        .filter((each) => each.startsWith(under))
        .map((each) => each.slice(under.length));
      const dirs = new Set(names.flatMap((each) => each.split('/').slice(0, -1).slice(0, 1)));
      return {
        dir,
        entries: [
          ...[...dirs].sort().map((each) => ({ name: each, kind: 'dir', size: 4096 }) as const),
          ...names
            .filter((each) => !each.includes('/'))
            .sort()
            .map(
              (each) =>
                ({ name: each, kind: 'file', size: START[under + each]?.length ?? 0 }) as const,
            ),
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
    read: async (path) => {
      const text = textOf(path);
      return { text, stamp: stampOf(text) };
    },
    write: async (path, text, stamp) => {
      if (stampOf(textOf(path)) !== stamp) {
        throw refuse('changed', 'The file has changed on the server meanwhile.');
      }
      kept.set(path, text);
      return { stamp: stampOf(text) };
    },
  };
};
