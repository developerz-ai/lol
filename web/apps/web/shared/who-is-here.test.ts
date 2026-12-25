import { expect, unitTest } from '@ultimat3/testing';
import { nobodyCookie, whoCookie } from '../app/auth/cookie';
import { WHO_COOKIE, whoIn } from './who-is-here';

unitTest('no cookie, an emptied one and one nobody of ours wrote name nobody', () => {
  for (const cookies of [
    '',
    'other=1',
    `${WHO_COOKIE}=`,
    `x${WHO_COOKIE}=gh%3A1`,
    `${WHO_COOKIE}=%`,
  ]) {
    expect({ cookies, who: whoIn(cookies) }).toEqual({ cookies, who: undefined });
  }
  expect(whoIn(nobodyCookie().split(';')[0] ?? '')).toBeUndefined();
});

unitTest('what the hub writes is what the page reads, beside other cookies', () => {
  const line = whoCookie('gh:1815');
  expect(whoIn(`theme=dark; ${line.split(';')[0]}; other=1`)).toBe('gh:1815');
  // The page has to read it, and it ends with the session, not a day later.
  expect(line).not.toContain('HttpOnly');
  expect(line).toContain(`Max-Age=${90 * 24 * 60 * 60}`);
});
