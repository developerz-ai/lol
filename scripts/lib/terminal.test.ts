import { expect, test } from 'bun:test';
import { printable } from './terminal';

test('OSC, CSI and lone escapes are dropped; other controls are shown escaped', () => {
  expect(printable('\x1b]0;owned\x07a\x1b]8;;https://example.invalid\x1b\\b\x1b[31mc\x1b[0m')).toBe(
    'abc',
  );
  expect(printable('x\x1bcy\x9b2Jz')).toBe('xyz');
  expect(printable('tab\tkept, nul\x00 bs\x08 nl\n del\x7f nel\x85')).toBe(
    'tab\tkept, nul\\x00 bs\\x08 nl\\x0a del\\x7f nel\\x85',
  );
});
