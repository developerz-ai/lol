import { expect, test } from 'bun:test';
import { isRefusal, problemOf, refusalOf, relayError } from './error';

test('a refusal keeps the words of the relay, and what it says to do', () => {
  const problem = { code: 'offline', message: 'The server is off.', fix: 'Turn it on.' };
  expect(problemOf(relayError(problem))).toEqual(problem);
  expect(isRefusal(relayError(problem))).toBe(true);
  expect(relayError({ code: 'x', message: 'No.' }).message).toContain('No.');
});

test('anything else caught still has words', () => {
  expect(problemOf(new RangeError('out of range'))).toEqual({
    code: 'unknown',
    message: 'out of range',
  });
  expect(problemOf('plain').message).toBe('plain');
  expect(problemOf(null).message).toBe('null');
  expect(isRefusal(null)).toBe(false);
  expect(isRefusal(new RangeError('x'))).toBe(false);
});

test('a refused upload is the relay speaking only when the body says so', () => {
  const body = JSON.stringify({ error: { code: 'not_member', message: 'Join first.' } });
  expect(problemOf(refusalOf(body)).code).toBe('not_member');
  expect(refusalOf('<html>502</html>')).toBeUndefined();
  expect(refusalOf('{}')).toBeUndefined();
  // Its own fault may pass: asked again.
  expect(refusalOf(JSON.stringify({ error: { code: 'internal', message: 'x' } }))).toBeUndefined();
});
