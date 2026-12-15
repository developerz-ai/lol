import { expect, test } from 'bun:test';
import { isDzReview, parseDzReview } from './dz';

const head = 'a'.repeat(40);

test('a review without counts or verdict is unreadable, not clean', () => {
  expect(
    parseDzReview(`<!-- dz-reviewed-head: ${head} -->\n**Verdict: Changes requested.**`),
  ).toBeUndefined();
  expect(
    parseDzReview(`<!-- dz-reviewed-head: ${head} -->\nCritical 0 · Major 0 · Minor 0 · Nit 0`),
  ).toBeUndefined();
  expect(isDzReview(`<!-- dz-reviewed-head: ${head} -->`)).toBe(true);
});

test('head, verdict and counts', () => {
  const body = `<!-- dz-reviewed-head: ${head} -->\n\n**Verdict: Changes requested.**\n\nCritical 3 · Major 15 · Minor 2 · Nit 0\n`;
  expect(parseDzReview(body)).toEqual({
    head,
    verdict: 'Changes requested.',
    critical: 3,
    major: 15,
    minor: 2,
    nit: 0,
  });
});
