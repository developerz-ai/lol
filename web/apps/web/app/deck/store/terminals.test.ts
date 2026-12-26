import { describe, expect, test } from 'bun:test';
import type { Problem } from '@web/protocol';
import { settle } from '../../../test/relay';
import { relayError } from './error';
import { Terminals } from './terminals';

const setup = () => {
  const log: string[] = [];
  let online = true;
  let next = 1;
  let answers = async (): Promise<{ term: number }> => {
    const term = next;
    next += 1;
    return { term };
  };
  let refusal: Problem | null = null;
  const drawn: (() => void)[] = [];
  const terminals = new Terminals({
    online: () => online,
    open: (session, cols, rows) => {
      log.push(`open ${session} ${cols}x${rows}`);
      return answers();
    },
    size: (term, cols, rows) => log.push(`size ${term} ${cols}x${rows}`),
    seen: async (term, bytes) => {
      log.push(`seen ${term} ${bytes}`);
      if (refusal !== null) throw relayError(refusal);
    },
    close: (term) => log.push(`close ${term}`),
    send: (term, data) => log.push(`send ${term} ${new TextDecoder().decode(data)}`),
  });
  const sink = {
    open: () => log.push('opened'),
    data: (bytes: Uint8Array, done: () => void) => {
      log.push(`data ${new TextDecoder().decode(bytes)}`);
      drawn.push(done);
    },
    end: (why?: Problem) => log.push(`end ${why?.code ?? 'by itself'}`),
  };
  return {
    terminals,
    log,
    sink,
    go: (is: boolean) => {
      online = is;
    },
    drawn,
    refuse: (problem: Problem | null) => {
      refusal = problem;
    },
    set: (to: typeof answers) => {
      answers = to;
    },
  };
};

const text = (words: string): Uint8Array => new TextEncoder().encode(words);
const SIZE = { cols: 80, rows: 24 };

describe('terminals', () => {
  test('asked for while the relay greets, one is opened once', async () => {
    const { terminals, log, sink, set } = setup();
    let answer = (_: { term: number }): void => undefined;
    set(() => new Promise((done) => (answer = done)));
    // The page hears `online` first, and then the relay takes up what was open.
    terminals.add('r/s', SIZE, sink);
    terminals.reopen();
    answer({ term: 1 });
    await settle();
    terminals.reopen();
    expect(log).toEqual(['open r/s 80x24', 'opened']);
  });

  test('one whose request was lost on the way is asked for again', async () => {
    const { terminals, log, sink, set, go } = setup();
    set(async () => {
      throw relayError({ code: 'interrupted', message: 'The connection was lost.' });
    });
    terminals.add('r/s', SIZE, sink);
    go(false);
    await settle();
    go(true);
    terminals.reopen();
    expect(log).toEqual(['open r/s 80x24', 'open r/s 80x24']);
  });

  test('refused because its server is away, it is told: nobody else would ask again', async () => {
    const { terminals, log, sink, set } = setup();
    set(async () => {
      throw relayError({ code: 'offline', message: 'The server does not answer.' });
    });
    terminals.add('r/s', SIZE, sink);
    await settle();
    expect(log).toEqual(['open r/s 80x24', 'end offline']);
  });

  test('one that cannot be opened ends with the reason', async () => {
    const { terminals, log, sink, set } = setup();
    set(async () => {
      throw relayError({ code: 'not_found', message: '' });
    });
    terminals.add('r/s', SIZE, sink);
    await settle();
    expect(log).toEqual(['open r/s 80x24', 'end not_found']);
  });

  test('a connection lost while it opens is no end', async () => {
    const { terminals, log, sink, set } = setup();
    set(async () => {
      throw relayError({ code: 'interrupted', message: '' });
    });
    terminals.add('r/s', SIZE, sink);
    await settle();
    expect(log).toEqual(['open r/s 80x24']);
  });

  test('the first bytes can come before the number, and a new size too', async () => {
    const { terminals, log, sink } = setup();
    const handle = terminals.add('r/s', SIZE, sink);
    handle.write('lost');
    terminals.data(1, text('hi'));
    handle.size(80, 24);
    handle.size(100, 30);
    await settle();
    handle.write('ls');
    handle.write(text('q'));
    handle.size(90, 30);
    expect(log).toEqual([
      'open r/s 80x24',
      'opened',
      'size 1 100x30',
      'data hi',
      'send 1 ls',
      'send 1 q',
      'size 1 90x30',
    ]);
  });

  test('the same size again is said again: it takes the shell back from another page', async () => {
    const { terminals, log, sink } = setup();
    const handle = terminals.add('r/s', SIZE, sink);
    await settle();
    log.length = 0;
    handle.size(80, 24);
    handle.size(80, 24);
    expect(log).toEqual(['size 1 80x24', 'size 1 80x24']);
  });

  test('it is attached again after a lost connection, with the size it has now', async () => {
    const { terminals, log, sink, go } = setup();
    const handle = terminals.add('r/s', SIZE, sink);
    await settle();
    go(false);
    terminals.lost();
    handle.write('into nothing');
    handle.size(120, 40);
    go(true);
    terminals.reopen();
    await settle();
    terminals.data(2, text('again'));
    expect(log).toEqual(['open r/s 80x24', 'opened', 'open r/s 120x40', 'opened', 'data again']);
  });

  test('ended there or closed here, nothing more comes', async () => {
    const { terminals, log, sink } = setup();
    terminals.add('r/s', SIZE, sink);
    await settle();
    terminals.end(1);
    terminals.end(1);
    terminals.end(99, { code: 'x', message: '' });
    const handle = terminals.add('r/s', SIZE, sink);
    await settle();
    handle.close();
    terminals.data(2, text('late'));
    expect(log).toEqual([
      'open r/s 80x24',
      'opened',
      'end by itself',
      'open r/s 80x24',
      'opened',
      'close 2',
    ]);
  });

  test('one closed while it opens is closed there as well', async () => {
    const { terminals, log, sink } = setup();
    terminals.add('r/s', SIZE, sink).close();
    await settle();
    expect(log).toEqual(['open r/s 80x24', 'close 1']);
  });

  const KB = 1024;
  const flood = (kb: number): Uint8Array => new Uint8Array(kb * KB).fill(120);
  /** What the relay was told, and the drawing of all that waits. */
  const teller = async () => {
    const it = setup();
    it.terminals.add('r/s', SIZE, it.sink);
    await settle();
    return {
      ...it,
      draw: () => {
        for (const done of it.drawn.splice(0)) done();
      },
      told: () => it.log.filter((line) => line.startsWith('seen')),
    };
  };

  test('an older relay is told once what was drawn, and not again until it is another', async () => {
    const it = await teller();
    it.refuse({ code: 'invalid', message: 'The relay does not know this request.' });
    it.terminals.data(1, text('$ '));
    it.draw();
    await settle();
    it.terminals.data(1, flood(100));
    it.draw();
    expect(it.told()).toEqual(['seen 1 2']);
    expect(it.log.some((line) => line.startsWith('end'))).toBe(false);
    it.refuse(null);
    it.terminals.lost();
    it.terminals.reopen();
    await settle();
    it.terminals.data(2, text('$ '));
    it.draw();
    expect(it.told()).toEqual(['seen 1 2', 'seen 2 2']);
  });

  test('told is what is drawn: the first bytes, then every 32 KB, and no key costs a word', async () => {
    const it = await teller();
    it.terminals.data(1, text('abc'));
    expect(it.told()).toEqual([]);
    it.draw();
    for (const key of 'ls -la') it.terminals.data(1, text(key));
    it.draw();
    expect(it.told()).toEqual(['seen 1 3']);
    it.terminals.data(1, flood(20));
    it.terminals.data(1, flood(20));
    it.terminals.data(1, flood(20));
    it.draw();
    expect(it.told()).toEqual(['seen 1 3', `seen 1 ${9 + 40 * KB}`]);
    // One refusal of another kind is that one's alone.
    it.refuse({ code: 'too_many', message: '' });
    it.terminals.data(1, flood(40));
    it.draw();
    await settle();
    it.terminals.data(1, flood(40));
    it.draw();
    expect(it.told()).toHaveLength(4);
  });

  test('a new connection counts from nothing, with the same number too', async () => {
    const it = await teller();
    it.terminals.data(1, flood(40));
    it.terminals.lost();
    // A relay that started again begins with 1 again.
    it.set(async () => ({ term: 1 }));
    it.terminals.reopen();
    await settle();
    it.draw();
    expect(it.told()).toEqual([]);
    it.terminals.data(1, text('$ '));
    it.draw();
    expect(it.told()).toEqual(['seen 1 2']);
  });

  test('bytes let go before the number was known count as drawn: nobody waits for them', async () => {
    const it = setup();
    it.terminals.add('r/s', SIZE, it.sink);
    for (let i = 0; i < 70; i += 1) it.terminals.data(1, text('ab'));
    await settle();
    expect(it.drawn).toHaveLength(64);
    it.drawn[0]?.();
    expect(it.log.at(-1)).toBe('seen 1 14');
  });

  test('let go while the page is hidden', async () => {
    const { terminals, log, sink } = setup();
    terminals.add('r/s', SIZE, sink);
    await settle();
    terminals.leave();
    terminals.reopen();
    await settle();
    expect(log).toEqual(['open r/s 80x24', 'opened', 'close 1', 'open r/s 80x24', 'opened']);
  });
});
