import { describe, expect, test } from 'bun:test';
import type { Problem, TodoItem } from '@web/protocol';
import { settle } from '../../../test/relay';
import { relayError } from './error';
import { type Batch, Followers } from './follow';

const TODO: readonly TodoItem[] = [{ text: 'one', state: 'done' }];

const setup = () => {
  const opened: (number | undefined)[] = [];
  const left: string[] = [];
  const heard: string[] = [];
  let answers: (from: number | undefined) => Promise<{ from: number; todo: readonly TodoItem[] }> =
    async (from) => ({ from: from ?? 100, todo: TODO });
  let online = true;
  const followers = new Followers({
    online: () => online,
    open: (_, from) => {
      opened.push(from);
      return answers(from);
    },
    leave: (session) => left.push(session),
  });
  const sink = (name: string) => ({
    start: (from: number, todo: readonly TodoItem[]) =>
      heard.push(`${name} start ${from} ${todo.length}`),
    events: (batch: Batch) => heard.push(`${name} ${batch.from}-${batch.to}`),
    failed: (why: Problem) => heard.push(`${name} failed ${why.code}`),
  });
  return {
    followers,
    opened,
    left,
    heard,
    sink,
    set: (next: typeof answers) => {
      answers = next;
    },
    go: (is: boolean) => {
      online = is;
    },
  };
};

const batch = (from: number, to: number): Batch => ({ from, to, events: [] });

describe('following', () => {
  test('a session that is gone says so once and is not asked for again', async () => {
    const { followers, heard, sink, set } = setup();
    set(async () => {
      throw relayError({ code: 'not_found', message: 'It is gone.' });
    });
    followers.add('r/s', sink('a'));
    await settle();
    expect(heard).toEqual(['a failed not_found']);
  });

  test('a connection that is lost while it asks is not a failure', async () => {
    const { followers, heard, sink, set } = setup();
    set(async () => {
      throw relayError({ code: 'interrupted', message: '' });
    });
    followers.add('r/s', sink('a'));
    await settle();
    expect(heard).toEqual([]);
  });

  test('events that overtake the answer wait for it', async () => {
    const { followers, heard, sink } = setup();
    followers.add('r/s', sink('a'));
    followers.hear('r/s', batch(100, 120));
    followers.hear('r/other', batch(0, 5));
    await settle();
    expect(heard).toEqual(['a start 100 1', 'a 100-120']);
  });

  test('back after a lost connection it goes on at the byte it had, without a new start', async () => {
    const { followers, heard, opened, sink } = setup();
    followers.add('r/s', sink('a'));
    await settle();
    followers.hear('r/s', batch(100, 150));
    followers.reopen(() => true);
    followers.reopen(() => false);
    await settle();
    followers.hear('r/s', batch(150, 160));
    followers.hear('r/s', batch(140, 160));
    expect(opened).toEqual([undefined, 150]);
    expect(heard).toEqual(['a start 100 1', 'a 100-150', 'a 150-160']);
  });

  test('a hole is asked for, a new file starts over', async () => {
    const { followers, heard, opened, sink } = setup();
    followers.add('r/s', sink('a'));
    await settle();
    followers.hear('r/s', batch(200, 210));
    await settle();
    expect(opened).toEqual([undefined, 100]);
    followers.hear('r/s', batch(0, 30));
    expect(heard).toEqual(['a start 100 1', 'a start 0 0', 'a 0-30']);
  });

  test('two on one session: the relay is told to stop when the last one goes', async () => {
    const { followers, left, sink } = setup();
    const first = followers.add('r/s', sink('a'));
    const second = followers.add('r/s', sink('b'));
    await settle();
    first();
    first();
    expect(left).toEqual([]);
    second();
    expect(left).toEqual(['r/s']);
  });

  test('let go while the page is hidden, and taken up where it was', async () => {
    const { followers, left, opened, sink, go } = setup();
    followers.add('r/s', sink('a'));
    await settle();
    followers.leave();
    expect(left).toEqual(['r/s']);
    go(false);
    followers.leave();
    followers.add('r/t', sink('b'))();
    expect(left).toEqual(['r/s']);
    go(true);
    followers.reopen(() => true);
    await settle();
    expect(opened).toEqual([undefined, 100]);
  });
});
