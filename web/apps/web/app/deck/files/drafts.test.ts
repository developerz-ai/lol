import { expect, test } from 'bun:test';
import '../../../test/stage';
import type { Draft } from './drafts';

const { flush } = await import('solid-js');
const { draftOf, hasDrafts, keepDraft, saved, saving, unsavedOn } = await import('./drafts');

const draft: Draft = { text: 'port = 81', stamp: '1', ends: '\n' };

test('a server lists its own unsaved files, until they are saved', () => {
  keepDraft('box-1', '/etc/app.conf', draft);
  keepDraft('box-10', '/etc/other.conf', draft);
  flush();
  // `box-10` begins like `box-1`, and is another server.
  expect(unsavedOn('box-1')).toEqual(['/etc/app.conf']);
  keepDraft('box-1', '/etc/app.conf', { ...draft, text: 'port = 82' });
  flush();
  expect(unsavedOn('box-1')).toEqual(['/etc/app.conf']);
  expect(draftOf('box-1', '/etc/app.conf')?.text).toBe('port = 82');
  keepDraft('box-1', '/etc/app.conf', undefined);
  flush();
  expect([unsavedOn('box-1'), hasDrafts()]).toEqual([[], true]);
  keepDraft('box-10', '/etc/other.conf', undefined);
  flush();
  expect([unsavedOn('box-10'), hasDrafts()]).toEqual([[], false]);
});

test('whoever opens a file waits for the save that is on its way, the last one of two', async () => {
  const order: string[] = [];
  const first = Promise.withResolvers<void>();
  const second = Promise.withResolvers<void>();
  void saving('box-1', '/a', first.promise);
  void saving('box-1', '/a', second.promise);
  await saved('box-1', '/b'); // nothing is on its way there
  first.resolve();
  await Bun.sleep(0);
  const opened = saved('box-1', '/a').then(() => order.push('opened'));
  await Bun.sleep(0);
  order.push('saved');
  second.resolve();
  await opened;
  expect(order).toEqual(['saved', 'opened']);
});

test('a save that failed says so to who waits, and does not hold up the next', async () => {
  const work = Promise.reject(new TypeError('no room on the disk'));
  const done = saving('box-1', '/a', work);
  expect(saved('box-1', '/a')).rejects.toThrow('no room');
  await expect(done).rejects.toThrow('no room');
  expect(await saved('box-1', '/a')).toBeUndefined();
});
