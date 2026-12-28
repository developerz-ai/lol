import { expect, test } from 'bun:test';
import { Lol } from './lol';
import { lolTerminal, shellTerminal } from './shell';

const screen = () => {
  const shown = { text: '', ended: undefined as unknown };
  const sink = {
    data: (bytes: Uint8Array) => {
      shown.text += new TextDecoder().decode(bytes);
    },
    end: (how: unknown) => {
      shown.ended = how;
    },
  };
  return { shown, sink };
};
const bytes = (text: string): Uint8Array<ArrayBuffer> => new TextEncoder().encode(text);

test('a scripted lol draws its questions, and Ctrl+C gives its own prompt back', () => {
  const lol = new Lol('/w', () => {}, 0);
  const { shown, sink } = screen();
  const terminal = lolTerminal(lol, sink);
  const options = ['Yes', 'No'];
  lol.journal.add({ t: 'ask', id: 'a', questions: [{ q: 'Is it packed?', options }] } as never);
  expect(shown.text).toMatch(/Is it packed\?.*\r\n {2}1\) Yes\r\n {2}2\) No\r\n/);
  terminal.write(bytes('half\u0003'));
  expect(shown.text).toMatch(/half\^C\r\n.*> .*$/);
  // Neither changes what is on it.
  const before = shown.text;
  terminal.resize(100, 30);
  terminal.seen(0);
  expect(shown.text).toBe(before);
  terminal.close();
  lol.journal.add({ t: 'say', text: 'nobody looks' } as never);
  expect(shown.text).toBe(before);
});

test('a scripted shell that something else ends says so later, and not as the answer to Enter', () => {
  const { shown, sink } = screen();
  const waits: { readonly millis: number; readonly act: () => void }[] = [];
  let isOver = false;
  const terminal = shellTerminal(sink, {
    ...{ host: 'box', home: '/home/me', dir: '/home/me/shop', cols: 80, rows: 24 },
    later: (millis, act) => waits.push({ millis, act }),
    now: () => {},
    exited: () => {
      isOver = true;
    },
  });
  terminal.write(bytes('kill\r'));
  expect([shown.ended, isOver, waits.map(({ millis }) => millis)]).toEqual([
    undefined,
    false,
    [3000],
  ]);
  terminal.seen(0);
  waits[0]?.act();
  expect([shown.ended, isOver]).toEqual([{ code: 137 }, true]);
});
