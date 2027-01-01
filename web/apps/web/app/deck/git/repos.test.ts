import { expect, mock, test } from 'bun:test';
import type { ChangedFile, ChangedFiles, Repo } from '@web/protocol';
import { slowRelay } from '../../../test/slow-relay';
import { relayError } from '../store/error';

// The browser's Solid: under `bun test` its name answers the server's, where nothing reacts.
mock.module('solid-js', () => require('../../../../../node_modules/solid-js/dist/solid.js'));
const { flush } = await import('solid-js');
const { createRepos } = await import('./repos');

const file = (name: string, at = 1): ChangedFile => ({
  path: `/w/shop/${name}`,
  name,
  state: 'changed',
  at,
});
const repo: Repo = {
  root: '/w/shop',
  branch: 'main',
  commit: 'abc',
  upstream: null,
  ahead: 0,
  behind: 0,
};
const of = (...files: readonly ChangedFile[]): ChangedFiles => ({ files, more: false, repo });

const setup = () => {
  const relay = slowRelay();
  const repos = createRepos(relay.deck, relay.host);
  return {
    ...relay,
    repos,
    said: (dir = '/w/shop', box = 'r/1') => {
      flush();
      return repos.said(box, dir);
    },
    dirs: () => relay.asked.map(({ input }) => (input as { readonly dir: string }).dir),
  };
};

test('nobody looks: nothing is asked. Two who look at one folder ask once', async () => {
  const { repos, asked, answer, pass, said, timers } = setup();
  expect(said()).toBeUndefined();
  expect([asked.length, timers()]).toEqual([0, 0]);
  const one = repos.hold('r/1', '/w/shop');
  const other = repos.hold('r/1', '/w/shop');
  expect(asked).toHaveLength(1);
  await answer(of(file('a.ts')));
  expect(said()).toEqual(of(file('a.ts')));
  await pass(4000);
  expect(asked).toHaveLength(2);
  await answer(of(file('a.ts', 2)));
  // Written again: only `at` tells it, and it is news.
  expect(said()?.files[0]?.at).toBe(2);
  one();
  one(); // once more is nothing
  await pass(4000);
  expect(asked).toHaveLength(3);
  other();
  expect(timers()).toBe(0);
  // What it said last is there for who comes back, until the next answer.
  expect(said()?.files).toHaveLength(1);
});

test('the same said again draws nothing anew', async () => {
  const { repos, answer, pass, said } = setup();
  repos.hold('r/1', '/w/shop');
  await answer(of(file('a.ts')));
  const before = said();
  await pass(4000);
  await answer(of(file('a.ts')));
  expect(said()).toBe(before);
});

test('one question at a time, and a git that takes long is asked less often', async () => {
  const { repos, asked, answer, pass } = setup();
  repos.hold('r/1', '/w/huge');
  await pass(4000);
  await pass(4000);
  expect(asked).toHaveLength(1);
  await answer(of()); // after 8 seconds: not again for 80
  await pass(76_000);
  expect(asked).toHaveLength(1);
  await pass(4000);
  expect(asked).toHaveLength(2);
});

test('git’s own refusal stands beside what it said before, and goes with the next answer', async () => {
  const { repos, answer, refuse, pass, said } = setup();
  repos.hold('r/1', '/w/shop');
  await answer(of(file('a.ts')));
  await pass(4000);
  const why = { code: 'box_failed', message: 'fatal: bad index' } as const;
  await refuse(relayError(why));
  expect(said()).toEqual({ ...of(file('a.ts')), why });
  await pass(4000);
  await answer(of());
  expect(said()).toEqual(of());
});

test('of a server that is away the page says it: here it stays as it was', async () => {
  const { repos, refuse, pass, asked, said } = setup();
  repos.hold('r/1', '/w/shop');
  await refuse(relayError({ code: 'offline', message: 'It is off.' }));
  expect(said()).toBeUndefined();
  await pass(4000);
  expect(asked).toHaveLength(2);
});

test('git fails at once: that is said, with no files', async () => {
  const { repos, refuse, said } = setup();
  repos.hold('r/1', '/w/shop');
  const why = { code: 'box_failed', message: 'no git here' } as const;
  await refuse(relayError(why));
  expect(said()).toEqual({ files: [], more: false, why });
});

test('what was changed from here is asked for at once, wherever in the repository one looks', async () => {
  const { repos, dirs, answer, said } = setup();
  repos.hold('r/1', '/w/shop/src');
  repos.hold('r/1', '/w/docs');
  repos.hold('r/2', '/w/shop');
  await answer(of(), 0);
  await answer({ files: [], more: false }, 1);
  await answer(of(), 2);
  const before = dirs().length;
  // Not in the folder, but in its repository; a name that only begins alike is another folder.
  repos.touched('r/1', ['/w/shop/README.md', '/w/docs-old/a.md']);
  expect(dirs().slice(before)).toEqual(['/w/shop/src']);
  await answer(of(file('README.md')), before);
  expect(said('/w/shop/src')?.files).toHaveLength(1);
});

test('only the answer to the last question counts', async () => {
  const { repos, answer, said, asked } = setup();
  repos.hold('r/1', '/w/shop');
  repos.touched('r/1', ['/w/shop']);
  expect(asked).toHaveLength(2);
  await answer(of(file('new.ts')), 1);
  await answer(of(file('old.ts')), 0);
  expect(said()?.files[0]?.name).toBe('new.ts');
});

test('folders nobody looks at any more do not pile up, and those in view stay', async () => {
  const { repos, answer, said } = setup();
  repos.hold('r/1', '/w/shop');
  await answer(of(file('a.ts')));
  repos.hold('r/1', '/w/gone')();
  await answer(of(file('b.ts')));
  for (let n = 0; n < 60; n += 1) repos.hold('r/1', `/w/${n}`)();
  expect(said('/w/gone')).toBeUndefined();
  expect(said()?.files[0]?.name).toBe('a.ts');
});
