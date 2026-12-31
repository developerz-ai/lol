// The repositories of a fake deck: what git says of a folder in one of them, and its pull request.
import type { ChangedFile, ChangedFiles, Dir, Pr } from '@web/protocol';
import { DIR } from './story';

/** What the story's agents have changed since its last commit. */
const CHANGED = [
  { name: 'src/cart/total.ts', state: 'changed', added: 12, removed: 3 },
  { name: 'src/orders/invoice.ts', state: 'changed', added: 41, removed: 18 },
  { name: 'src/orders/job.ts', state: 'changed', added: 14, removed: 6 },
  { name: 'src/orders/legacy-total.ts', state: 'gone', added: 0, removed: 64 },
  { name: 'src/ui/checkout.tsx', state: 'changed', added: 22, removed: 4 },
  {
    name: 'src/ui/basket-line.tsx',
    state: 'changed',
    was: 'src/ui/line.tsx',
    added: 2,
    removed: 2,
  },
  { name: 'tests/fixtures/cart.ts', state: 'changed', added: 2, removed: 1 },
  { name: 'tests/voucher.test.ts', state: 'new', added: 48, removed: 0 },
] as const satisfies readonly Omit<ChangedFile, 'path'>[];

/** `dirs`: the folders its server has; each is a repository, and only the story's has changes. */
export const changedIn = (dirs: readonly Dir[], dir: string, now: number): ChangedFiles => {
  const here = dirs.find(({ path }) => dir === path || dir.startsWith(`${path}/`));
  if (here === undefined) return { files: [], more: false };
  const root = here.path;
  const files = CHANGED.map(
    (file, at): ChangedFile => ({
      ...file,
      path: `${root}/${file.name}`,
      ...(file.state === 'gone' ? {} : { at: now - (at + 1) * 40_000 }),
    }),
  );
  const repo = {
    root,
    branch: here.branch,
    commit: '4c1d9e2',
    upstream: here.branch === null ? null : `origin/${here.branch}`,
    ahead: root === DIR ? 2 : 0,
    behind: root === DIR ? 1 : 0,
  };
  return { files: root === DIR ? files : [], more: false, repo };
};

export const pullIn = (dir: string): Pr | null =>
  dir === DIR
    ? {
        number: 15,
        title: 'invoices keep the price of their day',
        url: 'https://github.com/acme/shop/pull/15',
        state: 'open',
        checks: 'running',
      }
    : null;
