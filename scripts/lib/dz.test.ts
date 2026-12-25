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

test('only an approval with no findings may leave the counts out', () => {
  const body = (verdict: string, rest: string): string =>
    `<!-- dz-reviewed-head: ${head} -->\n\n**Verdict: ${verdict}**\n\n${rest}`;
  const zero = '**Review summary**: 4 file(s), 0 finding(s).';
  for (const unreadable of [
    body('Commented.', zero),
    body('Changes requested.', zero),
    body('Not approved.', zero),
    body('Approved.', '**Review summary**: 4 file(s), 2 finding(s).'),
    body('Approved.', 'Critical 0 · Major 1'),
  ])
    expect(parseDzReview(unreadable)).toBeUndefined();
  for (const clean of [body('Approved.', zero), body('Approved.', '')])
    expect(parseDzReview(clean)).toEqual({
      head,
      verdict: 'Approved.',
      critical: 0,
      major: 0,
      minor: 0,
      nit: 0,
    });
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

test("the reviewer's current form: GitHub's review state decides, never the text", () => {
  const form = (first: string, rest = ''): string =>
    `<!-- dz-reviewed-head: ${head} -->\n\n${first}\n\n${rest}`;
  const approved = { head, verdict: 'Approved.', critical: 0, major: 0, minor: 0, nit: 0 };
  expect(parseDzReview(form('No blocking problems found.'), 'APPROVED')).toEqual(approved);
  // The notes can say anything: only the state is read.
  expect(
    parseDzReview(
      form('No blocking problems found.', 'the Major 1 from round 8 was fixed'),
      'APPROVED',
    ),
  ).toEqual(approved);
  for (const state of ['CHANGES_REQUESTED', 'COMMENTED', 'DISMISSED'])
    for (const text of [
      'No blocking problems found.',
      'No blocking problems found.\n\nCritical 0 · Major 1',
      '**Critical 0 · Major 1 · Minor 0 · Nit 0**',
      'No blocking problems found.\n\n**Verdict: Approved.**\n\nCritical 0 · Major 0 · Minor 0 · Nit 0',
    ])
      expect(parseDzReview(form(text), state)?.verdict).toBe(
        state === 'CHANGES_REQUESTED'
          ? 'Changes requested.'
          : `Not approved (${state.toLowerCase()}).`,
      );
  // Without a state the current form cannot be read: never an approval.
  // (The older text form, with no state, is still read by its own rules above.)
  expect(parseDzReview(form('No blocking problems found.'))).toBeUndefined();
  expect(parseDzReview(form('No blocking problems found.'), '')).toBeUndefined();
});
