import { expect, test } from 'bun:test';
import { span, wayOf } from './ways';

test('a time is said in the two units that matter', () => {
  expect([0, 29_400, 119_000, 34 * 60_000, 320 * 60_000].map(span)).toEqual([
    '0 s',
    '29 s',
    '119 s',
    '34 min',
    '5 h 20 min',
  ]);
});

test('a server that is lost and comes back is two lines, whatever is tried in between', () => {
  const lines: string[] = [];
  let now = 1000;
  const hear = wayOf(
    () => 'ada',
    (line) => void lines.push(line),
    () => now,
  );
  const lost = { code: 'offline', message: 'The connection to the server was lost.' };
  const silent = { code: 'timeout', message: 'The server does not answer.' };
  hear({ name: 'box-1', state: 'connecting' });
  now += 2000;
  hear({ name: 'box-1', state: 'online' });
  hear({ name: 'box-1', state: 'online' });
  now += 57 * 60_000;
  hear({ name: 'box-1', state: 'offline', why: lost });
  now += 9000;
  hear({ name: 'box-1', state: 'offline', why: silent });
  hear({ name: 'box-1', state: 'offline', why: silent });
  now += 20_000;
  hear({ name: 'box-1', state: 'connecting' });
  hear({ name: 'box-1', state: 'online' });
  hear({ name: 'box-1', state: 'refused', why: { code: 'refused_key', message: 'No.' } });
  expect(lines).toEqual([
    'ada: box-1 is online, after 2 s',
    'ada: box-1 is offline, was online for 57 min: The connection to the server was lost.',
    'ada: box-1 is offline: The server does not answer.',
    'ada: box-1 is online, after 29 s',
    'ada: box-1 lets nobody in, was online for 0 s: No.',
  ]);
});
