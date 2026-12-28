import { expect, test } from '@ultimat3/testing';
import { dataIn, dataType, isAlike, isPicture } from './data';

const BROKEN = 'broken';
/** What it holds: its type before the first `;`, and its bytes as latin1. */
const read = (address: string): readonly [string, string] | undefined => {
  const type = dataType(address);
  if (type === undefined) return undefined;
  try {
    return [type, Buffer.from(dataIn(address)).toString('latin1')];
  } catch {
    return [type, BROKEN];
  }
};

// The URL standard takes blanks and signs from both ends and every tab and line end out of an address,
// then reads its scheme and leaves out what stands behind a `#`. The Fetch standard goes on with that:
// up to the first comma, `base64` at the end of it, then the escapes, then base64.
test('an address that is itself the file is read as the standards have it, step by step', () => {
  const cases: Readonly<Record<string, readonly [string, string] | undefined>> = {
    // Its ends, and what is dropped.
    ' \u0001data:,x \u0000': ['', 'x'],
    '\u00a0data:,x': undefined,
    'da\tta\n:,x': ['', 'x'],
    'data:,%4\t1': ['', 'A'],
    'data:,%\r\n41\n': ['', 'A'],
    'data:image/s\nvg\r+xml,<svg/>': ['image/svg+xml', '<svg/>'],
    'data:;bas\te64,QU\nI=': ['', 'AB'],
    'data:text/plain,5% ': ['text/plain', '5%'],
    // Its scheme.
    'DATA:,x': ['', 'x'],
    'data :,x': undefined,
    'data.bin,x': undefined,
    'blob:x,y': undefined,
    'https://example.com/data:image/png,x': undefined,
    [`https://example.com/${'a'.repeat(5000)},x`]: undefined,
    [`${'a'.repeat(5000)},x`]: undefined,
    // Behind a `#` there is no more of it, and without a comma there is no data.
    'data:,a#b,c': ['', 'a'],
    'data:text/plain,5 #x': ['text/plain', '5 '],
    'data:text/plain#,x': undefined,
    'data:text/plain': undefined,
    'data:': undefined,
    '': undefined,
    'data:text/plain,a?b=c d': ['text/plain', 'a?b=c d'],
    'data:,a,b': ['', 'a,b'],
    // What it is.
    'data: image/PNG ;x=y,x': ['image/png', 'x'],
    'data:image/png\u0001,x': ['image/png\u0001', 'x'],
    'data:image/png\u00a0,x': ['image/png\u00a0', 'x'],
    'data:image/pn%67,x': ['image/pn%67', 'x'],
    [`data:${'a'.repeat(5000)},x`]: ['a'.repeat(5000), 'x'],
    // Only at the end is it base64.
    'data:;BASE64,QUI=': ['', 'AB'],
    'data:text/plain;x=y;  base64 ,QUI=': ['text/plain', 'AB'],
    'data:;base64;x=y,QUI=': ['', 'QUI='],
    'data:;base64;,QUI=': ['', 'QUI='],
    'data:;base 64,QUI=': ['', 'QUI='],
    'data:base64,QUI=': ['base64', 'QUI='],
    'data:text/plain;x=base64,QUI=': ['text/plain', 'QUI='],
    // Escapes, and signs that are none; a letter is as many bytes as it has.
    'data:,%FF%00a%20b': ['', '\u00ff\u0000a b'],
    'data:,%zz%4%41%': ['', '%zz%4A%'],
    'data:,é%C3%A9\ud800': ['', '\u00c3\u00a9\u00c3\u00a9\u00ef\u00bf\u00bd'],
    'data:,': ['', ''],
    // Base64 as it is forgiven: blanks in it, no `=` at its end, but nothing else.
    'data:image/png;base64,/wA%3D': ['image/png', '\u00ff\u0000'],
    'data:;base64,Q%55I=': ['', 'AB'],
    'data:;base64,QU I': ['', 'AB'],
    'data:;base64,QUI=%0a': ['', 'AB'],
    'data:;base64,': ['', ''],
    'data:;base64,Q': ['', BROKEN],
    'data:;base64,QUI==': ['', BROKEN],
    'data:;base64,Q-I=': ['', BROKEN],
    'data:;base64,é': ['', BROKEN],
    'data:;base64,%': ['', BROKEN],
  };
  for (const [address, holds] of Object.entries(cases)) {
    expect([address, read(address)]).toEqual([address, holds]);
  }
});

test('a picture is what a browser draws without a script or a shape in it', () => {
  const all = ['data:image/jpg,x', 'data:image/svg\t+xml,x', 'data:text/html,x', 'a.png'];
  expect(all.map(isPicture)).toEqual([true, false, false, false]);
});

// Chrome keeps the tabs and line ends that the standard drops, once it knows that it is a `data:`.
test('one with tabs in it is not the same to every browser, but for those in base64', () => {
  for (const address of ['data:image/svg+xml,<a>\n', ' data:;base64,QU\nI=', 'data:;base64,QUI=']) {
    expect([address, isAlike(address)]).toEqual([address, true]);
  }
  for (const address of [
    'data:image/svg+xml,<use\thref="#a"/>',
    'data:image/svg+xml,%3\nCuse/>',
    'data:image/svg+xml;bas\te64,PHN2Zz4=',
    'da\nta:;base64,QUI=',
  ]) {
    expect([address, isAlike(address)]).toEqual([address, false]);
  }
});
