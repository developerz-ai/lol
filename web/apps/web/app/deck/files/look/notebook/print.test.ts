// What a program printed, as a terminal shows it in the end.
import { expect, test } from '@ultimat3/testing';
import { printed } from './print';

const all = (text: string): string => printed(text, 100, 10_000).text;

test('colours, moves, titles and links of a terminal are taken out, and their words stay', () => {
  expect(all('\u001b[0;31mred\u001b[0m \u001b[38;5;12mblue\u001b[K')).toBe('red blue');
  expect(all('\u009b31mred\u001b(B')).toBe('red');
  expect(all('\u001b]0;title\u0007a \u001b]8;;https://a.example\u001b\\b\u001b]8;;\u001b\\')).toBe(
    'a b',
  );
  // Cut in the middle: nothing after it is lost.
  expect(all('a\u001b]0;title and more')).toBe('a0;title and more');
  expect(all('a\u001b')).toBe('a');
  expect(all('a\u001b[31')).toBe('a31');
  expect(all('a\u202eb\u0000c')).toBe('abc');
});

test('of a line that was written over what stood there last is kept', () => {
  expect(all('\r 0%|   |\r 50%|█  |\r100%|██ |\ndone')).toBe('100%|██ |\ndone');
  // The end of a line on Windows is none of it, and neither is a `\r` with nothing behind it.
  expect(all('a\r\nb\r\n')).toBe('a\nb');
  expect(all('10%\r20%\r\u001b[0m\r')).toBe('20%');
  expect(all('10%\r\b\b\b\r20%')).toBe('20%');
  expect(all('\r\r\r')).toBe('');
});

test('a long one is cut after so many lines or letters, and says how many there are', () => {
  const text = 'one\ntwo\nthree\n\n';
  expect(printed(text, 3, 100)).toMatchObject({ text: 'one\ntwo\nthree', isAll: true, lines: 3 });
  expect(printed(text, 2, 100)).toMatchObject({ text: 'one\ntwo', isAll: false, lines: 3 });
  expect(printed(text, 3, 13)).toMatchObject({ text: 'one\ntwo\nthree', isAll: true, lines: 3 });
  expect(printed(text, 3, 12)).toMatchObject({ text: 'one\ntwo\nthre', isAll: false, lines: 3 });
  expect(printed(text, 3, 8)).toMatchObject({ text: 'one\ntwo', isAll: false, lines: 3 });
  expect(printed('a'.repeat(50), 3, 10)).toMatchObject({
    text: 'a'.repeat(10),
    isAll: false,
    lines: 1,
  });
  expect(printed('', 3, 10)).toMatchObject({ text: '', isAll: true, lines: 1 });
});

test('of a line that was written over a million times only so much is looked at', () => {
  const looked = (text: string) => printed(text, 40, 8_000);
  // What stood last is found at once, whatever was there before.
  expect(looked(`${'50%\r'.repeat(1_000_000)}100%`)).toMatchObject({ text: '100%', isAll: true });
  expect(looked(`a${'\r'.repeat(5_000_000)}`)).toMatchObject({ text: 'a', isAll: true });
  // Nothing of it can be seen: it is not gone through to its start, and not said to be all.
  for (const unseen of ['\b\r', '\u001b[0m\r', '\u200b']) {
    const last = looked(`a\r${unseen.repeat(1_000_000)}`);
    expect([last.text, last.isAll, last.looked < 400_000]).toEqual(['', false, true]);
  }
});
