import { expect, test } from 'bun:test';
import { asSeen, asShown, copyAsSeen, deviceCode } from './from-relay';

test('what is copied is what was seen, sign for sign', () => {
  // Ends the paste mode of a terminal, and `reboot` runs without anybody pressing Enter.
  expect(asSeen('ls\u001b[201~\nreboot\r')).toBe('ls[201~\nreboot');
  expect(asSeen('rm \u202ecba\u202c a\u200bb\u2066c\ufeffd')).toBe('rm cba abcd');
  expect(asSeen(`ls${String.fromCodePoint(0xe0041)}`)).toBe('ls');
  expect(asSeen('\u009b31mred\u0007')).toBe('31mred');
});

test('a name has a sign for each that is not seen, and every script keeps its own', () => {
  expect(asShown('invoice\u202efdp.exe')).toBe('invoice\ufffdfdp.exe');
  expect(asShown('a\u2066b\u2069\u200b\ufeff\u00adc')).toBe('a\ufffdb\ufffd\ufffd\ufffd\ufffdc');
  expect(asShown('two\nlines\t\u001b[31m')).toBe('two\ufffdlines\ufffd\ufffd[31m');
  expect(asShown(`a${String.fromCodePoint(0xe0041)}\u3164b`)).toBe('a\ufffd\ufffdb');
  // In a word of these letters a joiner does nothing but hide.
  expect(asShown('pass\u200dword')).toBe('pass\ufffdword');
  const names = [
    'žluťoučký 日本.txt',
    '👩\u200d💻.md',
    'می\u200cخواهم',
    'שלום.txt',
    'a b.ts',
    'e\u0301.md',
  ];
  expect(names.map(asShown)).toEqual(names);
});

test('lines, tabs and every script stay as they are', () => {
  const text = 'if x:\n\tprint("žluťoučký 日本 👩‍💻 می‌خواهم")\n';
  expect(asSeen(text)).toBe(text);
  expect(asSeen('a\r\nb')).toBe('a\nb');
  expect(asSeen('a\rb\r\n')).toBe('a\nb\n');
});

test('what is marked is copied without them, and is the browser’s where there are none', () => {
  const page = Object.getOwnPropertyDescriptor(globalThis, 'document');
  const copy = (marked: string | null, localName = 'pre', isTaken = false) => {
    Object.defineProperty(globalThis, 'document', {
      configurable: true,
      value: { getSelection: () => marked },
    });
    const put: string[] = [];
    let isMine = false;
    copyAsSeen({
      target: { localName },
      defaultPrevented: isTaken,
      clipboardData: { setData: (type: string, text: string) => put.push(type, text) },
      preventDefault: () => {
        isMine = true;
      },
    } as never);
    return [isMine, ...put];
  };
  try {
    expect(copy('ls\u001b[201~\nreboot')).toEqual([true, 'text/plain', 'ls[201~\nreboot']);
    expect(copy('ls\n\treboot 👩\u200d💻')).toEqual([false]);
    expect(copy(null)).toEqual([false]);
    // A file that is edited, and what a viewer has copied by itself.
    expect(copy('a\u001b', 'textarea')).toEqual([false]);
    expect(copy('a\u001b', 'table', true)).toEqual([false]);
  } finally {
    if (page === undefined) Reflect.deleteProperty(globalThis, 'document');
    else Object.defineProperty(globalThis, 'document', page);
  }
});

test('a code is short letters and figures, or there is none', () => {
  for (const sent of ['', 'A', '$(reboot)', 'AB\nCD', '`x`', '-AB-CD', 'A'.repeat(40), 7, null]) {
    expect({ sent, code: deviceCode(sent) }).toEqual({ sent, code: undefined });
  }
  for (const sent of ['AB-CD', 'WDJB-MJHT', 'LOLX-4242', '123 456']) {
    expect(deviceCode(sent)).toBe(sent);
  }
});
