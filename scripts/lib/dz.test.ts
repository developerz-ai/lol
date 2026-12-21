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

test("the reviewer's current form: two exact sentences, non-blocking findings counted as minor", () => {
  const form = (first: string, rest = ''): string =>
    `<!-- dz-reviewed-head: ${head} -->\n\n${first}\n\n${rest}`;
  const below = '<details><summary>2 non-blocking finding(s) below major</summary>';
  expect(parseDzReview(form('No blocking problems found.', below))).toEqual({
    head,
    verdict: 'Approved.',
    critical: 0,
    major: 0,
    minor: 2,
    nit: 0,
  });
  expect(parseDzReview(form('Needs changes before merge.', 'Hold the merge: …'))?.verdict).toBe(
    'Changes requested.',
  );
  expect(parseDzReview(form('Not an approval. See the comments.'))?.verdict).toBe(
    'Changes requested.',
  );
  // Both forms in one body conflict: unreadable, never an approval.
  for (const older of ['**Verdict: Changes requested.**', 'Critical 0 · Major 1 · Minor 0 · Nit 0'])
    expect(parseDzReview(form('No blocking problems found.', older))).toBeUndefined();
  // Text in the notes is not a metadata line: an approval that quotes "Major 1" stays one.
  expect(
    parseDzReview(form('No blocking problems found.', 'Note: the Major 1 from round 8 was fixed.'))
      ?.verdict,
  ).toBe('Approved.');
  // Anything else stays unreadable, never clean.
  for (const other of ['No problems found', 'Looks good.', 'No blocking problems found, but…'])
    expect(parseDzReview(form(other))).toBeUndefined();
});
