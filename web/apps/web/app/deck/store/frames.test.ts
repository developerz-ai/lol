import { describe, expect, test } from 'bun:test';
import type { Vitals } from '@web/protocol';
import { aBox, aSession, aSnapshot } from '../../../test/relay';
import { answerTo, readFrame, refusedIn, uploaded } from './frames';

const push = (said: object) => {
  const frame = readFrame(JSON.stringify(said));
  return frame?.is === 'push' ? frame.push : undefined;
};
const eventsOf = (...events: readonly unknown[]) => {
  const heard = push({ t: 'events', session: 's', from: 0, to: 9, events });
  return heard?.t === 'events' ? heard.events : undefined;
};
const VITALS: Vitals = {
  at: 1,
  cpu: 5,
  load: [1, 2, 3],
  mem: { used: 1, total: 2 },
  swap: { used: 0, total: 0 },
  disk: { used: 1, total: 2 },
  net: { rx: 1, tx: 2 },
  top: [{ pid: 1, name: 'bun', cpu: 3, mem: 4 }],
};

describe('one bad field', () => {
  test('that a row cannot do without costs the row', () => {
    const session = aSession('s', 'b');
    for (const wrong of [
      { goal: 5 },
      { id: '' },
      { state: 'dancing' },
      { todo: null },
      { startedAt: 1e99 },
      { tokens: -1 },
      { ask: { questions: 'why', until: null } },
      { eta: { seconds: '5', range: null } },
    ]) {
      expect(push({ t: 'session', session: { ...session, ...wrong } })).toBeUndefined();
    }
    expect(push({ t: 'session', session })).toEqual({ t: 'session', session });
  });

  test('that may be missing is missing, and a list goes on without the row', () => {
    const why = { code: 'offline', message: 'gone' };
    const box = aBox('b', { why, vitals: VITALS, country: 'DE' });
    const said = push({
      t: 'box',
      box: {
        ...box,
        why: 'gone',
        facts: { cores: 'many' },
        country: 'de<b>',
        vitals: { ...VITALS, load: [1, 2] },
        setup: [{ id: 'lol', state: 'done', detail: 7 }, { id: 'coffee', state: 'done' }, null],
        care: { alerts: [{ kind: 'disk', level: 'bad', value: {}, at: 1 }], lastClean: 1 },
      },
    });
    expect(said).toEqual({
      t: 'box',
      box: { ...aBox('b'), setup: [{ id: 'lol', state: 'done' }] },
    });
    expect(push({ t: 'box', box })).toEqual({ t: 'box', box });
  });

  test('what a server shows that is new here comes through, and its kind of key is a known one', () => {
    const why = { code: 'host_key_changed', message: 'New.', seen: 'SHA256:a', isFirst: true };
    const box = aBox('b', { state: 'refused', why: { ...why, keyType: 'RSA' } });
    expect(push({ t: 'box', box })).toEqual({ t: 'box', box });
    // It is part of a line for a shell.
    const wrong = { ...box, why: { ...why, keyType: 'RSA; reboot' } };
    expect(push({ t: 'box', box: wrong })).toMatchObject({ box: { why } });
    expect(JSON.stringify(push({ t: 'box', box: wrong }))).not.toContain('reboot');
  });

  test('a number JSON can write and nobody can use is none', () => {
    const far = JSON.stringify({ t: 'vitals', box: 'b', vitals: VITALS }).replace(
      '"rx":1',
      '"rx":1e999',
    );
    expect(readFrame(far)).toBeUndefined();
    expect(push({ t: 'vitals', box: 'b', vitals: { ...VITALS, cpu: 101 } })).toMatchObject({
      vitals: { cpu: 100 },
    });
  });
});

describe('a newer relay', () => {
  test('sends fields and kinds of pushes this page does not know: they are passed over', () => {
    const snapshot = aSnapshot({ boxes: [aBox('b')], sessions: [aSession('s', 'b')] });
    const newer = {
      ...snapshot,
      weather: 'fine',
      relay: { ...snapshot.relay, region: 'moon' },
      boxes: snapshot.boxes.map((box) => ({ ...box, gpu: 4 })),
    };
    expect(answerTo('hello', newer)).toEqual(snapshot);
    expect(push({ t: 'weather', sky: 'blue' })).toBeUndefined();
    expect(push({ t: 'constructor' })).toBeUndefined();
  });

  test('an event of a kind nobody knows keeps its place, a known one that is wrong does not', () => {
    const said = eventsOf(
      { at: 1, t: 'text', agent: 'main', delta: 'hi' },
      { at: 2, t: 'dream', of: 'sheep' },
      { at: 3, t: 'text', agent: 'main', delta: 5 },
      { at: 'now', t: 'bye' },
      { at: 4, t: 'tool', agent: 'main', id: '1', name: 'bash', args: 'ls' },
      'bye',
    );
    expect(said as unknown).toEqual([
      { at: 1, t: 'text', agent: 'main', delta: 'hi' },
      { at: 2, t: 'dream' },
      { at: 4, t: 'tool', agent: 'main', id: '1', name: 'bash', args: {} },
    ]);
  });

  test('a run ends also when its numbers cannot be read', () => {
    const done = { at: 1, t: 'done', state: 'done', report: 'It is in.' };
    expect(eventsOf({ ...done, measured: { tokens: 'lots' } }) as unknown).toEqual([done]);
  });
});

test('answers and refusals', () => {
  expect(answerTo('box.dirs', [{ path: 5 }])).toEqual([]);
  expect(answerTo('box.dirs', 'none')).toBeUndefined();
  expect(answerTo('session.say', 'thanks')).toBeNull();
  // An older relay does not say where a file is that a link leads to, and one that is odd is not heard.
  const part = { bytes: 'aGk=', size: 2, stamp: '1' };
  expect(answerTo('files.bytes', part)).toEqual(part);
  expect(answerTo('files.bytes', { ...part, path: '/b' })).toEqual({ ...part, path: '/b' });
  expect(answerTo('files.bytes', { ...part, path: 5 })).toEqual(part);
  // Nor does it send a part of a text.
  const read = { text: 'a', stamp: '1' };
  const which = { line: 3, from: 10, to: 20, size: 400 };
  expect(answerTo('files.read', read)).toEqual(read);
  expect(answerTo('files.read', { ...read, part: which })).toEqual({ ...read, part: which });
  expect(answerTo('files.read', { ...read, part: { line: 3 } })).toEqual(read);
  expect(answerTo('session.open', { from: 3, todo: [{ text: 'x', state: 'done' }] })).toEqual({
    from: 3,
    todo: [{ text: 'x', state: 'done' }],
  });
  expect(readFrame('{"re":1,"ok":false,"error":{"code":1}}')).toEqual({
    is: 'answer',
    re: 1,
    ok: false,
    why: undefined,
  });
  expect(refusedIn({ error: { code: 'x', message: 'no', fix: {} } })).toEqual({
    code: 'x',
    message: 'no',
  });
  expect(refusedIn('no')).toBeUndefined();
  expect(uploaded({ id: 'u', at: '5', path: null })).toBeUndefined();
});
