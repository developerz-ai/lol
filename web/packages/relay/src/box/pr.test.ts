// The pull request of a folder, by a `gh` on a real server that says what a test makes it say.
import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import { prsOf, readPr } from './pr';
import { code, startFiles } from './testing/files';
import { closeLeft } from './testing/sshd';

setDefaultTimeout(120_000);
afterAll(closeLeft);

const said = (more: object): string =>
  JSON.stringify({
    ...{ number: 45, title: 'Let it be', url: 'https://github.com/acme/shop/pull/45' },
    ...{ state: 'OPEN', isDraft: false, statusCheckRollup: [] },
    ...more,
  });
const run = (status: string, conclusion = '') => ({ __typename: 'CheckRun', status, conclusion });
const other = (state: string) => ({ __typename: 'StatusContext', context: 'ci', state });
const checks = (...statusCheckRollup: readonly object[]) =>
  readPr(said({ statusCheckRollup }))?.checks;

/** Notes where it was asked and for what, waits for `go` where that is wanted, and says `~/pr`. */
const GH = `#!/bin/bash
echo "$PWD $*" >>~/asked
[[ ! -e ~/slow ]] || until [[ -e ~/go ]]; do sleep 0.02; done
[[ ! -e ~/other-branch ]] || git symbolic-ref HEAD refs/heads/other
echo 'some news of gh' >&2
cat ~/pr`;

const start = async () => {
  const at = await startFiles(`for each in shop "a b" other; do
    git -c init.defaultBranch=main init -q "$each"; done`);
  await at.sshd.write('bin/gh', GH, 0o755);
  const asked = async () => ((await at.sshd.read('asked')) ?? '').split('\n').slice(0, -1);
  return { ...at, pr: prsOf(at.line), asked };
};

test('what goes wrong is no pull request, but a server that is away is told', async () => {
  await using at = await start();
  const dir = `${at.home}/shop`;
  expect(await at.pr(dir, 'main')).toBeNull(); // gh ends with 1: there is none
  for (const none of ['', '{}', '[1]', 'null', '{"number":1', said({ state: 'NEW' })]) {
    await at.sshd.write('pr', none);
    expect(await at.pr(dir, 'main')).toBeNull();
  }
  expect(await at.pr(`${at.home}/none`, 'main')).toBeNull();
  expect(await code(at.pr('shop', 'main'))).toBe('invalid');
  at.line.close();
  expect(await code(at.pr(dir, 'main'))).toBe('offline');
});

test('of another branch than the one that was asked about nothing is said', async () => {
  await using at = await start();
  await at.sshd.write('pr', said({}));
  const dir = `${at.home}/shop`;
  expect(await code(at.pr(dir, 'other'))).toBe('changed');
  expect(await code(at.pr(dir, 'main\0x'))).toBe('invalid');
  expect(await at.asked()).toEqual([]);
  // Checked out while gh is at it: whose pull request it told, nobody knows; nor whose there is none.
  await at.sshd.shell('touch other-branch');
  expect(await code(at.pr(dir, 'main'))).toBe('changed');
  await at.sshd.shell('git -C shop symbolic-ref HEAD refs/heads/main && rm pr');
  expect(await code(at.pr(dir, 'main'))).toBe('changed');
  await at.sshd.write('pr', said({}));
  expect((await at.pr(dir, 'other'))?.number).toBe(45);
  // Two who ask of two branches at a time do not hear one answer.
  const both = [at.pr(dir, 'other'), code(at.pr(dir, 'main'))] as const;
  expect(await Promise.all(both)).toMatchObject([{ number: 45 }, 'changed']);
});

test('it is asked in the folder, one at a time, and once for all who ask the same', async () => {
  await using at = await start();
  await at.sshd.write('pr', said({}));
  await at.sshd.shell('touch slow');
  const dir = `${at.home}/a b`;
  const ask = (where = dir) => at.pr(where, 'main');
  const all = Promise.all([ask(), ask(), ask(`${at.home}/other`), ask()]);
  await at.sshd.ends('asked', '\n');
  await Bun.sleep(100);
  const line = 'pr view --json number,title,url,state,isDraft,statusCheckRollup';
  expect(await at.asked()).toEqual([`${dir} ${line}`]);
  await at.sshd.shell('touch go');
  const pr = {
    ...{ number: 45, title: 'Let it be', state: 'open' },
    url: 'https://github.com/acme/shop/pull/45',
  };
  expect(await all).toEqual([pr, pr, pr, pr]);
  expect(await at.asked()).toEqual([`${dir} ${line}`, `${at.home}/other ${line}`]);
  // The next one who asks hears what is so then.
  await at.sshd.write('pr', said({ state: 'MERGED' }));
  expect((await ask())?.state).toBe('merged');
});

test('a draft is one while it is open, and an address is one of the web', () => {
  expect(readPr(said({ isDraft: true }))?.state).toBe('draft');
  expect(readPr(said({ isDraft: true, state: 'CLOSED' }))?.state).toBe('closed');
  expect(readPr(said({ url: 'javascript:alert(1)' }))).not.toHaveProperty('url');
});

test('all checks together: one that failed counts most, then one that runs', () => {
  const good = run('COMPLETED', 'SUCCESS');
  expect(checks()).toBeUndefined();
  expect(
    checks(good, run('COMPLETED', 'SKIPPED'), run('COMPLETED', 'NEUTRAL'), other('SUCCESS')),
  ).toBe('passed');
  for (const open of [run('IN_PROGRESS'), run('QUEUED'), other('PENDING'), other('EXPECTED')]) {
    expect(checks(good, open)).toBe('running');
    expect(checks(open, run('COMPLETED', 'FAILURE'), good)).toBe('failed');
  }
  for (const end of ['CANCELLED', 'TIMED_OUT', 'ACTION_REQUIRED', 'STARTUP_FAILURE'])
    expect(checks(good, run('COMPLETED', end))).toBe('failed');
  expect(checks(good, other('ERROR'))).toBe('failed');
});
