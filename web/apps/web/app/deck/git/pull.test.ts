import { expect, mock, test } from 'bun:test';
import type { Pr, Repo } from '@web/protocol';
import { slowRelay } from '../../../test/slow-relay';
import { relayError } from '../store/error';

// The browser's Solid: under `bun test` its name answers the server's, where nothing reacts.
mock.module('solid-js', () => require('../../../../../node_modules/solid-js/dist/solid.js'));
const { flush } = await import('solid-js');
const { createPulls, pullOf, pullsOf } = await import('./pull');

const repo: Repo = {
  root: '/w/shop',
  branch: 'fix/voucher',
  commit: 'abc',
  upstream: 'origin/fix/voucher',
  ahead: 1,
  behind: 0,
};
const pr: Pr = { number: 15, state: 'open', checks: 'running' };

const setup = () => {
  const relay = slowRelay();
  const pulls = createPulls(relay.deck, relay.host);
  return {
    ...relay,
    pulls,
    of: (one: Repo = repo) => {
      flush();
      return pulls.of('r/1', one);
    },
  };
};

test('it is asked once for all who show it, of the root of the repository and its branch', async () => {
  const { pulls, asked, answer, of } = setup();
  pulls.hold('r/1', repo);
  pulls.hold('r/1', repo);
  expect(asked).toEqual([
    { name: 'repo.pr', input: { box: 'r/1', dir: '/w/shop', branch: 'fix/voucher' } },
  ]);
  expect(of()).toBeUndefined();
  await answer(pr);
  expect(of()).toEqual(pr);
});

test('an open one is asked for once a minute, and where there is none every other', async () => {
  const { pulls, asked, answer, pass } = setup();
  pulls.hold('r/1', repo);
  await answer(pr);
  await pass(50_000);
  expect(asked).toHaveLength(1);
  await pass(10_000);
  expect(asked).toHaveLength(2);
  await answer(null);
  await pass(110_000);
  expect(asked).toHaveLength(2);
  await pass(10_000);
  expect(asked).toHaveLength(3);
});

test('one that is merged is over: it is asked for again when something is committed', async () => {
  const { pulls, asked, answer, pass, of } = setup();
  const release = pulls.hold('r/1', repo);
  await answer({ ...pr, state: 'MERGED' });
  await pass(600_000);
  expect(asked).toHaveLength(1);
  release();
  // Coming back to it asks nothing either.
  pulls.hold('r/1', repo)();
  expect(asked).toHaveLength(1);
  pulls.hold('r/1', { ...repo, commit: 'def', ahead: 2 });
  expect(asked).toHaveLength(2);
  // Until then the last one stands there.
  expect(of()?.state).toBe('MERGED');
});

test('one that is closed may be opened again: it is asked for as seldom as where there is none', async () => {
  const { pulls, asked, answer, pass, of } = setup();
  pulls.hold('r/1', repo);
  await answer({ ...pr, state: 'closed' });
  await pass(110_000);
  expect(asked).toHaveLength(1);
  await pass(10_000);
  expect(asked).toHaveLength(2);
  await answer(pr);
  expect(of()?.state).toBe('open');
});

test('another branch was checked out by then: what is known stays, and the next look asks again', async () => {
  const { pulls, asked, answer, refuse, pass, of } = setup();
  const release = pulls.hold('r/1', repo);
  await answer(pr);
  await pass(60_000);
  await refuse(relayError({ code: 'changed', message: 'Another branch is checked out.' }));
  // It says nothing of this branch, not even that it has none.
  expect(of()).toEqual(pr);
  expect(asked).toHaveLength(2);
  await pass(10_000);
  expect(asked).toHaveLength(3);
  await refuse(relayError({ code: 'changed', message: 'Another branch is checked out.' }));
  // The page has seen the other branch by now, and goes back to this one later.
  release();
  await pass(60_000);
  expect(asked).toHaveLength(3);
  pulls.hold('r/1', repo);
  expect(asked).toHaveLength(4);
});

test('a commit without a branch has none to ask for', () => {
  const { pulls, asked, timers } = setup();
  pulls.hold('r/1', { ...repo, branch: null })();
  expect([asked, timers()]).toEqual([[], 0]);
});

test('what was pushed is asked for at once, and an answer to the question before is let go', async () => {
  const { pulls, asked, answer, of } = setup();
  const release = pulls.hold('r/1', repo);
  release();
  pulls.hold('r/1', { ...repo, ahead: 0 });
  expect(asked).toHaveLength(2);
  await answer({ ...pr, checks: 'running' }, 1);
  await answer({ ...pr, checks: 'passed' }, 0);
  expect(of()?.checks).toBe('running');
});

test('another branch begins with nothing, not with the pull request of the one before', async () => {
  const { pulls, answer, of } = setup();
  pulls.hold('r/1', repo);
  await answer(pr);
  const main = { ...repo, branch: 'main' };
  pulls.hold('r/1', main);
  expect(of(main)).toBeUndefined();
  expect(of()).toEqual(pr);
});

test('a relay that does not know the question is asked once; one that is away is asked again', async () => {
  const { pulls, asked, refuse, pass, of } = setup();
  pulls.hold('r/1', repo);
  await refuse(relayError({ code: 'invalid', message: 'No such call.' }));
  await pass(600_000);
  expect(asked).toHaveLength(1);
  expect(of()).toBeUndefined();
  pulls.hold('r/2', repo);
  await refuse(relayError({ code: 'offline', message: 'It is off.' }));
  await pass(60_000);
  expect(asked).toHaveLength(3);
});

test('nobody looks: nothing is asked any more', async () => {
  const { pulls, asked, answer, pass, timers } = setup();
  const releases = [pulls.hold('r/1', repo), pulls.hold('r/1', { ...repo, root: '/w/docs' })];
  await answer(pr, 0);
  releases[0]?.();
  releases[0]?.();
  expect(timers()).toBe(1);
  releases[1]?.();
  expect(timers()).toBe(0);
  await pass(600_000);
  expect(asked).toHaveLength(2);
});

test('until the server was asked, the one lol tells of is shown; then what the server says', async () => {
  const { deck, answer } = slowRelay();
  const known: Pr = { number: 12, state: 'open' };
  const shown = (one: Repo | undefined) => {
    flush();
    return pullOf(deck, 'r/1', one, known);
  };
  // Not of a folder that is no repository, nor of a commit without a branch.
  expect([shown(undefined), shown({ ...repo, branch: null })]).toEqual([undefined, undefined]);
  expect(shown(repo)).toEqual(known);
  const release = pullsOf(deck).hold('r/1', repo);
  await answer(null);
  expect(shown(repo)).toBeUndefined();
  release();
});
