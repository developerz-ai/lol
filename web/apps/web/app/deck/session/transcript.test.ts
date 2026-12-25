import { describe, expect, test } from 'bun:test';
import type { LinkEvent } from '@web/protocol';
import type { Block, Mark } from './blocks';
import { equal } from './equal';
import { agent, at, call, longRun, reply, result, say, seeded, words } from './sample';
import { createTranscript, type Transcript } from './transcript';

const read = (events: readonly LinkEvent[]): Transcript => {
  const transcript = createTranscript();
  transcript.append(events);
  return transcript;
};
const shown = (transcript: Transcript): readonly Block[] =>
  transcript.order().map((key) => transcript.block(key) as Block);
const kinds = (transcript: Transcript): readonly string[] =>
  shown(transcript).map((block) => (block.kind === 'mark' ? block.mark.is : block.kind));
const marks = (transcript: Transcript): readonly Mark[] =>
  shown(transcript).flatMap((block) => (block.kind === 'mark' ? [block.mark] : []));

/** What is drawn, without keys: two ways to the same events have to give the same. */
const drawing = (transcript: Transcript): unknown => {
  const draw = (key: string): unknown => {
    const block = transcript.block(key);
    if (block === undefined) return `no block ${key}`;
    if (block.kind === 'agents') {
      return block.lanes.map((lane) => {
        const { key: _, items, ...rest } = transcript.lane(lane) ?? { key: '', items: [] };
        return { ...rest, items: items.map(draw) };
      });
    }
    const { key: _, ...rest } = block;
    if (rest.kind === 'tools') return rest.calls.map(({ key: __, ...one }) => one);
    return rest;
  };
  const { agents, doing, ...now } = transcript.now();
  return {
    blocks: transcript.order().map(draw),
    now,
    agents: agents.length,
    doing: doing === null,
  };
};

describe('words', () => {
  test('pieces of one reply are one text, whatever other agents do meanwhile', () => {
    const t = read(
      at([
        words('The total '),
        call('x1', 'read', { path: 'a.ts' }, 'worker:cart'),
        { t: 'notice', text: 'openrouter answers again' },
        words('is wrong.'),
        reply(),
        words('Next.'),
      ]),
    );
    expect(kinds(t)).toEqual(['text', 'agents', 'notice', 'text']);
    expect(shown(t)[0]).toMatchObject({ text: 'The total is wrong.' });
    expect(shown(t)[3]).toMatchObject({ text: 'Next.' });
  });

  test('a reply that is asked again takes its words back, and only its own', () => {
    const t = read(at([words('Kept.'), reply(), words('Cut o'), { t: 'restart', agent: 'main' }]));
    expect(shown(t)).toMatchObject([{ kind: 'text', text: 'Kept.' }]);
    t.append(at([words('Whole.')]));
    expect(shown(t).map((block) => block.kind === 'text' && block.text)).toEqual([
      'Kept.',
      'Whole.',
    ]);
  });

  test('a cut reply takes back what stands before and after its calls', () => {
    const t = read(
      at([words('One'), call('a', 'read'), words('two'), { t: 'restart', agent: 'main' }]),
    );
    expect(kinds(t)).toEqual(['tools']);
  });

  test('a restart of an agent nobody heard of changes nothing', () => {
    const t = createTranscript();
    expect(t.append(at([{ t: 'restart', agent: 'main' }]))).toMatchObject({ order: false });
  });

  test('blank lines between calls neither show nor part them', () => {
    const t = read(at([call('a', 'read'), result('a'), words('\n\n'), reply(), call('b', 'read')]));
    expect(shown(t)).toMatchObject([
      { kind: 'tools', calls: [{ state: 'ok' }, { state: 'runs' }] },
    ]);
  });
});

describe('calls', () => {
  test('a result nobody asked for is passed over', () => {
    const t = createTranscript();
    expect(t.append(at([result('ghost')])).touched?.size).toBe(0);
    expect(t.order()).toEqual([]);
  });

  test('a call ends with its own result, also when its id comes back later', () => {
    const t = read(
      at([
        call('1', 'bash', { command: 'make test' }),
        result('1', false, 'exit=2 (9 ms)'),
        call('1', 'bash', { command: 'make' }),
        result('1', true, 'exit=0 (3 ms)'),
      ]),
    );
    expect(shown(t)).toMatchObject([
      { calls: [{ state: 'failed', summary: 'exit=2 (9 ms)' }, { state: 'ok' }] },
    ]);
  });

  test('a word, a line of the user and a mark each end a burst', () => {
    const t = read(
      at([
        call('a', 'read'),
        words('Now the tests.'),
        call('b', 'read'),
        say('also the docs'),
        call('c', 'read'),
        { t: 'judge', verdict: 'met', gaps: [] },
        call('d', 'read'),
      ]),
    );
    expect(kinds(t)).toEqual(['tools', 'text', 'tools', 'say', 'tools', 'judge', 'tools']);
  });

  test('a very long burst goes on in a second one', () => {
    const t = read(at(Array.from({ length: 201 }, (_, i) => call(`c${i}`, 'read'))));
    expect(shown(t).map((block) => block.kind === 'tools' && block.calls.length)).toEqual([200, 1]);
  });

  test('what main does now is its newest call that runs', () => {
    const t = read(at([call('a', 'bash'), call('b', 'read')]));
    expect(t.now().doing).toMatchObject({ name: 'read' });
    t.append(at([result('b')]));
    expect(t.now().doing).toMatchObject({ name: 'bash' });
    t.append(at([result('a'), words('Good.')]));
    expect(t.now().doing).toBe('writing');
    t.append(at([reply()]));
    expect(t.now().doing).toBeNull();
  });
});

describe('subagents', () => {
  test('their words and calls stay in lanes of their own', () => {
    const t = read(
      at([
        words('Two agents.'),
        agent('worker:cart', 'start', ['src/cart/**']),
        agent('explore:1', 'start'),
        words('In the cart.', 'worker:cart'),
        call('a', 'read', {}, 'worker:cart'),
        result('a', true, '', 'worker:cart'),
        reply('worker:cart'),
        agent('worker:cart', 'done'),
      ]),
    );
    expect(kinds(t)).toEqual(['text', 'agents']);
    const block = shown(t)[1];
    const lanes = block?.kind === 'agents' ? block.lanes.map((key) => t.lane(key)) : [];
    expect(lanes).toMatchObject([
      { id: 'worker:cart', role: 'worker', calls: 1, tokens: 10_000, files: ['src/cart/**'] },
      { id: 'explore:1', endedAt: null, items: [] },
    ]);
    expect(lanes[0]?.items.map((key) => t.block(key)?.kind)).toEqual(['text', 'tools']);
    expect(lanes[0]?.endedAt).not.toBeNull();
    expect(t.now().agents).toEqual([lanes[1]?.key ?? '']);
  });

  test('one whose start nobody saw gets a lane at its first word', () => {
    const t = read(at([words('Half a ', 'worker:ui'), words('word', 'worker:ui')]));
    const lane = t.lane(t.now().agents[0] ?? '');
    expect(lane).toMatchObject({ id: 'worker:ui', role: '' });
    expect(t.block(lane?.items[0] ?? '')).toMatchObject({ text: 'Half a word' });
  });

  test('a name that comes back is another agent', () => {
    const t = read(
      at([agent('explore:1', 'start'), agent('explore:1', 'done'), agent('explore:1', 'start')]),
    );
    const block = shown(t)[0];
    expect(block?.kind === 'agents' && new Set(block.lanes).size).toBe(2);
    expect(t.now().agents).toHaveLength(1);
  });

  test('a cut reply of one voids its own words; its open call ends with it', () => {
    const t = read(
      at([
        agent('w', 'start'),
        call('a', 'bash', {}, 'w'),
        words('cut', 'w'),
        { t: 'restart', agent: 'w' },
        agent('w', 'done'),
        agent('nobody', 'done'),
        { t: 'compact', agent: 'w', before: 2, after: 1 },
      ]),
    );
    const block = shown(t)[0];
    const lane = block?.kind === 'agents' ? t.lane(block.lanes[0] ?? '') : undefined;
    expect(lane?.items).toHaveLength(1);
    expect(t.block(lane?.items[0] ?? '')).toMatchObject({ calls: [{ state: 'cut' }] });
    expect(t.order()).toHaveLength(1);
  });

  test('judge and pulse cost tokens and are no agents', () => {
    expect(read(at([reply('judge'), reply('lol')])).order()).toEqual([]);
  });
});

describe('the end of a run', () => {
  const measured = {
    elapsed_s: 90,
    tokens: 1000,
    tokens_subs: 0,
    cost_usd: 0.2,
    verified: ['bun test'],
    failed: [],
    unknown: [],
    prs: [],
  };

  test('the report stands once, as the report', () => {
    const t = read(
      at([
        say('/goal fix the cart'),
        words('Fixed.\n\nThe total is right.'),
        reply(),
        { t: 'judge', verdict: 'met', gaps: [] },
        { t: 'done', state: 'done', report: 'Fixed.  The total is right.', measured },
      ]),
    );
    expect(kinds(t)).toEqual(['say', 'judge', 'end']);
    expect(shown(t)[2]).toMatchObject({ run: true, report: 'Fixed.  The total is right.' });
  });

  test('an answer to a message stays as it was said', () => {
    const t = read(
      at([say('why?'), words('Because.'), { t: 'done', state: 'done', report: 'Because.' }]),
    );
    expect(kinds(t)).toEqual(['say', 'text', 'end']);
    expect(shown(t)[2]).toMatchObject({ run: false, report: '', measured: null });
  });

  test('a report that was not said shows whole, beside the last words', () => {
    const t = read(at([words('Hm.'), { t: 'done', state: 'blocked', report: 'No credit left.' }]));
    expect(shown(t)).toMatchObject([
      { text: 'Hm.' },
      { state: 'blocked', report: 'No credit left.' },
    ]);
    expect(t.now().state).toBe('blocked');
  });

  test('a run whose goal lies before the page is known by what was measured', () => {
    const t = read(at([{ t: 'done', state: 'done', report: 'x', measured }]));
    expect(shown(t)[0]).toMatchObject({ run: true });
  });

  test('a line after a paused run goes on with it; after a done one it is a message', () => {
    const t = read(
      at([
        say('/goal x'),
        { t: 'done', state: 'paused', report: '' },
        say('go on'),
        { t: 'done', state: 'done', report: 'Done.' },
        say('thanks'),
        { t: 'done', state: 'done', report: 'Welcome.' },
      ]),
    );
    const ends = shown(t).flatMap((block) => (block.kind === 'end' ? [block.run] : []));
    expect(ends).toEqual([true, true, false]);
  });

  test('nothing runs after it', () => {
    const t = read(
      at([
        call('a', 'bash'),
        agent('w', 'start'),
        call('b', 'bash', {}, 'w'),
        { t: 'ask', questions: [{ q: 'Which?', options: ['a', 'b'] }], until: 5 },
        { t: 'done', state: 'stopped', report: '' },
      ]),
    );
    expect(t.now()).toMatchObject({ agents: [], doing: null, ask: null, state: 'stopped' });
    expect(shown(t)[0]).toMatchObject({ calls: [{ state: 'cut' }] });
  });
});

describe('marks', () => {
  test('a provider that is down and back is one mark', () => {
    const down = at([
      { t: 'wait', provider: 'openrouter', since: '2026-12-25T10:00:00Z', why: '503' },
    ]);
    const t = read(down);
    expect(marks(t)).toMatchObject([{ is: 'wait', answered: null, until: null }]);
    const change = t.append(at([{ t: 'wait_over', provider: 'openrouter', answered: true }], 9));
    expect(change.order).toBe(false);
    expect(marks(t)).toMatchObject([{ answered: true, until: 9 }]);
    t.append(at([{ t: 'wait_over', provider: 'openrouter', answered: false }]));
    expect(marks(t)).toMatchObject([{ answered: true }]);
  });

  test('judge, pulse, fuel, memory, notices and the end of lol', () => {
    const t = read(
      at([
        { t: 'judge', verdict: 'not_met', gaps: ['no test'], wait: true },
        {
          t: 'pulse',
          done: ['a'],
          now: ['b'],
          next: ['c'],
          eta_s: null,
          eta_range_s: null,
          prs: { merged: 0, open: 0 },
        },
        { t: 'park', until: '2026-12-25T14:05:00Z' },
        { t: 'park', until: 'soon' },
        { t: 'compact', agent: 'main', before: 200, after: 20 },
        { t: 'notice', text: 'failover: a → b' },
        { t: 'bye' },
      ]),
    );
    expect(marks(t)).toEqual([
      { is: 'judge', met: false, waits: true, gaps: ['no test'] },
      { is: 'pulse', done: ['a'], now: ['b'], next: ['c'] },
      { is: 'park', until: Date.UTC(2026, 11, 25, 14, 5) },
      { is: 'park', until: null },
      { is: 'compact', before: 200, after: 20 },
      { is: 'notice', text: 'failover: a → b' },
      { is: 'bye' },
    ]);
  });

  test('a lol that starts again ends what ran, and is no mark when it is the first', () => {
    const hello = { t: 'hello', v: 1, lol: '1.9.0', cwd: '/' } as const;
    const t = read(at([hello, call('a', 'bash'), hello]));
    expect(kinds(t)).toEqual(['tools', 'again']);
    expect(shown(t)[0]).toMatchObject({ calls: [{ state: 'cut' }] });
  });

  test('/clear begins another conversation, with a list of its own', () => {
    const models = { main: 'm', worker: [], explore: 'e', judge: 'j', plan: 'p' };
    const t = read(
      at([
        { t: 'todo', items: [{ text: 'old', state: 'pending' }] },
        say('/clear'),
        { t: 'session', id: '2', models },
        { t: 'session', id: '2', models },
      ]),
    );
    expect(kinds(t)).toEqual(['say', 'fresh']);
    expect(t.now().todo).toEqual([]);
  });

  test('a lol that came back tells its list anew: what was known of it is void', () => {
    const models = { main: 'm', worker: [], explore: 'e', judge: 'j', plan: 'p' };
    const begins = { t: 'session', id: '1', models } as const;
    const t = read(
      at([
        begins,
        { t: 'todo', items: [{ text: 'old', state: 'pending' }] },
        { t: 'prs', prs: [{ number: 7, state: 'open' }] },
        { t: 'ask', questions: [], until: null },
        begins,
      ]),
    );
    expect(kinds(t)).toEqual([]);
    expect(t.now()).toMatchObject({ todo: [], prs: [], ask: null });
  });

  test('answers stand with who gave them, and the questions are gone', () => {
    const t = read(at([{ t: 'ask', questions: [{ q: 'Which?', options: ['a'] }], until: null }]));
    expect(t.now().ask).toMatchObject({ until: null });
    t.append(at([{ t: 'answered', answers: [{ q: 'Which?', answer: 'a', by_user: false }] }]));
    expect(t.now().ask).toBeNull();
    expect(shown(t)).toMatchObject([{ answers: [{ q: 'Which?', answer: 'a', byUser: false }] }]);
  });
});

describe('what holds now', () => {
  test('state, list and pull requests are the latest', () => {
    const prs = [{ number: 7, state: 'open' }];
    const t = createTranscript([{ text: 'from before', state: 'in_progress' }]);
    expect(t.now().todo).toHaveLength(1);
    expect(t.lastAt()).toBeNull();
    t.append(
      at([
        { t: 'prs', prs },
        { t: 'state', state: 'asking', reason: 'two picks' },
        { t: 'ask', questions: [], until: null },
      ]),
    );
    expect(t.now()).toMatchObject({ prs, state: 'asking', reason: 'two picks' });
    t.append(at([{ t: 'state', state: 'working' }], 77));
    expect(t.lastAt()).toBe(77);
    expect(t.now()).toMatchObject({ state: 'working', reason: '', ask: null });
  });

  test('what was handed out stays as it was: a view compares it with the next', () => {
    const t = createTranscript([{ text: 'a', state: 'pending' }]);
    const first = t.now();
    t.append(at([{ t: 'todo', items: [{ text: 'a', state: 'done' }] }]));
    expect(first.todo).toEqual([{ text: 'a', state: 'pending' }]);
    const second = t.now();
    t.append(at([{ t: 'todo', items: [] }]));
    expect(second.todo).toHaveLength(1);
  });

  test('an event of a newer lol is passed over', () => {
    const t = createTranscript();
    const strange = [{ at: 1, t: 'hologram' } as unknown as LinkEvent];
    expect(t.append(strange)).toMatchObject({ order: false, now: false });
  });
});

describe('equal', () => {
  test('tells a value of another shape, a missing field and a null apart', () => {
    expect(equal({ a: [1] }, { a: [1] })).toBe(true);
    expect(equal({ a: [1] }, { a: [2] })).toBe(false);
    expect(equal({ a: 1 }, { a: 1, b: 2 })).toBe(false);
    expect(equal({ a: 1 }, null)).toBe(false);
    expect(equal(1, '1')).toBe(false);
  });
});

describe('batches and pages', () => {
  test('only the blocks an event touches are named', () => {
    const t = read(longRun(400));
    const before = t.order();
    const change = t.append(at([words('One ')]));
    expect(change.order).toBe(true);
    const next = t.append(at([words('more.')]));
    expect(next).toMatchObject({ order: false, now: false });
    expect([...(next.touched ?? [])]).toEqual([t.order().at(-1) ?? '']);
    expect(t.order().slice(0, before.length)).toEqual([...before]);
  });

  test('however the events are cut into pages and batches, the transcript is the same', () => {
    for (let seed = 1; seed <= 12; seed++) {
      const events = longRun(260, seed);
      const whole = drawing(read(events));
      const next = seeded(seed);
      for (let round = 0; round < 12; round++) {
        const a = Math.floor(next() * events.length);
        const b = Math.floor(next() * events.length);
        const [low, high] = a < b ? [a, b] : [b, a];
        const t = read(events.slice(high));
        t.prepend(events.slice(low, high));
        t.prepend(events.slice(0, low));
        expect(drawing(t)).toEqual(whole);
      }
    }
  });

  test('an earlier page keeps the blocks that were there, by key and as they are', () => {
    const events = longRun(300);
    const t = read(events.slice(150));
    const before = t.order().map((key) => [key, t.block(key)] as const);
    expect(t.prepend(events.slice(0, 150))).toEqual({ order: true, touched: null, now: true });
    // The first may have been the second half of a block.
    const other = before.slice(1).filter(([key, block]) => !equal(t.block(key), block));
    expect(other.length).toBeLessThan(4);
    t.append(at([say('and now?')]));
    expect(shown(t).at(-1)).toMatchObject({ kind: 'say', text: 'and now?' });
    expect(new Set(t.order()).size).toBe(t.order().length);
  });
});
