import { expect, test } from 'bun:test';
import { asSeen, deviceCode } from './from-relay';

test('what is copied is what was seen, sign for sign', () => {
  // Ends the paste mode of a terminal, and `reboot` runs without anybody pressing Enter.
  expect(asSeen('ls\u001b[201~\nreboot\r')).toBe('ls[201~\nreboot');
  expect(asSeen('rm \u202ecba\u202c a\u200bb\u2066c\ufeffd')).toBe('rm cba abcd');
  expect(asSeen(`ls${String.fromCodePoint(0xe0041)}`)).toBe('ls');
  expect(asSeen('\u009b31mred\u0007')).toBe('31mred');
});

test('lines, tabs and every script stay as they are', () => {
  const text = 'if x:\n\tprint("žluťoučký 日本 👩‍💻 می‌خواهم")\n';
  expect(asSeen(text)).toBe(text);
  expect(asSeen('a\r\nb')).toBe('a\nb');
  expect(asSeen('a\rb\r\n')).toBe('a\nb\n');
});

test('a code is short letters and figures, or there is none', () => {
  for (const sent of ['', 'A', '$(reboot)', 'AB\nCD', '`x`', '-AB-CD', 'A'.repeat(40), 7, null]) {
    expect({ sent, code: deviceCode(sent) }).toEqual({ sent, code: undefined });
  }
  for (const sent of ['AB-CD', 'WDJB-MJHT', 'LOLX-4242', '123 456']) {
    expect(deviceCode(sent)).toBe(sent);
  }
});
