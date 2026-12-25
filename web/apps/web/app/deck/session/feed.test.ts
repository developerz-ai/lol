import { describe, expect, test } from 'bun:test';
import type { Call, LinkEvent } from '@web/protocol';
import { relayError } from '../store/error';
import type { Deck, FollowSink } from '../store/types';
import { createFeed, earlierOf } from './feed';
import { at, call, longRun, result, say, words } from './sample';
import type { Change } from './transcript';

/** A relay whose answers the test gives, one by one. */
const fake = () => {
  let sink: FollowSink | undefined;
  let left = false;
  const asked: { readonly name: Call; readonly input: unknown }[] = [];
  const answers: { ok: (out: unknown) => void; no: (error: unknown) => void }[] = [];
  const deck = {
    follow: (_: string, given: FollowSink) => {
      sink = given;
      return () => {
        left = true;
      };
    },
    call: (_: string, name: Call, input: unknown) => {
      asked.push({ name, input });
      return new Promise((ok, no) => {
        answers.push({ ok, no });
      });
    },
  } as unknown as Pick<Deck, 'follow' | 'call'>;
  const push = (events: readonly LinkEvent[]): void => sink?.events({ from: 0, to: 0, events });
  return { deck, asked, answers, push, sink: () => sink as FollowSink, left: () => left };
};

const gone = { code: 'not_found', message: 'It is closed.' };

describe('a feed', () => {
  test('is not ready before the relay answered, and says why when it will not', () => {
    const relay = fake();
    const feed = createFeed(relay.deck, 'r/1');
    expect([feed.ready(), feed.more(), feed.why()]).toEqual([false, false, undefined]);
    relay.sink().failed?.(gone);
    expect(feed.why()).toEqual(gone);
    relay.sink().start(0, [{ text: 'a', state: 'pending' }]);
    expect([feed.ready(), feed.why()]).toEqual([true, undefined]);
    expect(feed.transcript().now().todo).toHaveLength(1);
  });

  test('tells listeners first, then those who watch what changed', () => {
    const relay = fake();
    const feed = createFeed(relay.deck, 'r/1');
    relay.sink().start(0, []);
    relay.push(at([call('a', 'read'), words('Hm.')]));
    const [tools = '', text = ''] = feed.transcript().order();
    const heard: string[] = [];
    const stopList = feed.listen((change: Change) => heard.push(`list ${change.order}`));
    const stopTools = feed.watch(tools, () => heard.push('tools'));
    feed.watch(text, () => heard.push('text'));
    relay.push(at([result('a')]));
    expect(heard).toEqual(['list false', 'tools']);
    stopList();
    stopTools();
    relay.push(at([words(' Yes.')]));
    expect(heard).toEqual(['list false', 'tools', 'text']);
    // Everything anew: whoever is drawn looks again.
    relay.sink().start(0, []);
    expect(heard).toEqual(['list false', 'tools', 'text', 'text']);
  });
});

describe('older pages', () => {
  const events = longRun(200);

  test('come one at a time, before the rest, until the first byte', async () => {
    const relay = fake();
    const feed = createFeed(relay.deck, 'r/1');
    relay.sink().start(900, []);
    relay.push(events.slice(100));
    expect(feed.more()).toBe(true);
    const page = feed.earlier();
    void feed.earlier();
    expect(relay.asked).toEqual([
      { name: 'session.earlier', input: { session: 'r/1', before: 900 } },
    ]);
    relay.answers[0]?.ok({ from: 0, events: events.slice(0, 100) });
    await page;
    expect(feed.more()).toBe(false);
    expect(feed.transcript().block(feed.transcript().order()[0] ?? '')?.kind).toBe('say');
    await feed.earlier();
    expect(relay.asked).toHaveLength(1);
  });

  test('a page that brings nothing nearer is the last', async () => {
    const relay = fake();
    const feed = createFeed(relay.deck, 'r/1');
    relay.sink().start(900, []);
    const page = feed.earlier();
    relay.answers[0]?.ok({ from: 900, events: [] });
    await page;
    expect(feed.more()).toBe(false);
  });

  test('a refused page is told and can be asked for again', async () => {
    const relay = fake();
    const feed = createFeed(relay.deck, 'r/1');
    relay.sink().start(900, []);
    const page = earlierOf(feed);
    relay.answers[0]?.no(relayError(gone));
    expect(await page).toEqual(gone);
    const again = earlierOf(feed);
    relay.answers[1]?.ok({ from: 0, events: [] });
    expect(await again).toBeUndefined();
  });

  test('one asked for before a new start is not put into it', async () => {
    const relay = fake();
    const feed = createFeed(relay.deck, 'r/1');
    relay.sink().start(900, []);
    const page = feed.earlier();
    relay.sink().start(500, []);
    relay.answers[0]?.ok({ from: 0, events: events.slice(0, 100) });
    await page;
    expect([feed.transcript().order().length, feed.more()]).toEqual([0, true]);
  });
});

describe('what is said here', () => {
  test('stands as sent until lol wrote it down', async () => {
    const relay = fake();
    const feed = createFeed(relay.deck, 'r/1');
    relay.sink().start(0, []);
    const first = feed.say('one');
    void feed.say('two');
    expect(feed.sent()).toEqual(['one', 'two']);
    relay.answers[0]?.ok(null);
    await first;
    expect(feed.sent()).toHaveLength(2);
    relay.push(at([say('one')]));
    expect(feed.sent()).toEqual(['two']);
  });

  test('what did not reach lol is taken back and thrown', async () => {
    const relay = fake();
    const feed = createFeed(relay.deck, 'r/1');
    relay.sink().start(0, []);
    const line = feed.say('one');
    relay.answers[0]?.no(relayError(gone));
    expect(
      await line.then(
        () => 'sent',
        () => 'refused',
      ),
    ).toBe('refused');
    expect(feed.sent()).toEqual([]);
    const other = feed.say('two');
    relay.push(at([say('two')]));
    relay.answers[1]?.no(relayError(gone));
    expect(
      await other.then(
        () => 'sent',
        () => 'refused',
      ),
    ).toBe('refused');
  });

  test('nothing is told after the end', () => {
    const relay = fake();
    const feed = createFeed(relay.deck, 'r/1');
    let heard = 0;
    feed.listen(() => heard++);
    feed.watch('0', () => heard++);
    feed.stop();
    relay.push(at([words('late')]));
    expect([heard, relay.left()]).toEqual([0, true]);
  });
});
