// Paths in a terminal that are pressed: which press opens one, and which means something else.
import { expect, test } from 'bun:test';
import type { FakeTerminal } from '../../../test/fake-xterm';
import { setup, withEvents } from '../../../test/screen';

withEvents();

/** A terminal whose text can be read cell by cell, as the paths in it are looked for. */
const withText = (terminal: FakeTerminal, text: string): void => {
  let letter = '';
  const cell = { getChars: () => letter, getWidth: () => 1 };
  const line = {
    isWrapped: false,
    getCell: (x: number) => {
      letter = text[x] ?? '';
      return cell;
    },
  };
  Object.assign(terminal.buffer.active, {
    getNullCell: () => cell,
    getLine: (row: number) => (row === 100 ? line : undefined),
  });
  // What stands under a mouse is `path-links.test.ts`.
  Object.assign(terminal, { registerLinkProvider: () => ({ dispose: () => undefined }) });
};

/** In the first row, whose cells are 6 wide. */
const mouse = (el: EventTarget, type: string, col: number, more: object = {}): void => {
  const at = { clientX: col * 6 + 3, clientY: 4, button: 0, shiftKey: false };
  el.dispatchEvent(Object.assign(new Event(type), { ...at, ...more }));
};
/** A moment later, with the script of the paths, which is loaded with the first press. */
const later = async (did: { readonly held: (() => void)[] }): Promise<void> => {
  for (const run of did.held.splice(0)) run();
  await import('./path-links');
  await Bun.sleep(0);
};
const press = (el: EventTarget, col: number): void => {
  mouse(el, 'mousedown', col);
  mouse(el, 'mouseup', col);
};

for (const hand of [false, true]) {
  test(`a path that is pressed opens at its line, ${hand ? 'by a finger' : 'by a mouse'}`, async () => {
    const { el, did, terminal } = setup({ hand });
    withText(terminal, 'at src/a.ts:12:3');
    press(el, 5);
    await later(did);
    expect(did.opened).toEqual([['/w/src/a.ts', 12]]);
    press(el, 1);
    await later(did);
    expect(did.opened).toHaveLength(1);
  });
}

test('marking text, another button and a web link open no path', async () => {
  const { fake, el, did, terminal } = setup();
  withText(terminal, 'at src/a.ts:12:3');
  mouse(el, 'mousedown', 5);
  mouse(el, 'mouseup', 8);
  mouse(el, 'mousedown', 5, { button: 2 });
  mouse(el, 'mouseup', 5, { button: 2 });
  // Let go where the press began, with something marked on the way.
  mouse(el, 'mousedown', 5);
  terminal.selected = 'src';
  fake.follow('https://a.example/');
  mouse(el, 'mouseup', 5);
  expect(did.visits).toEqual([]);
  terminal.selected = '';
  // xterm hears it first: it is the link of the two that somebody made.
  mouse(el, 'mousedown', 5);
  fake.follow('https://a.example/src/a.ts');
  mouse(el, 'mouseup', 5);
  await later(did);
  expect([did.visits, did.opened]).toEqual([['https://a.example/src/a.ts'], []]);
});

test('a terminal that is gone before its paths are loaded opens none', async () => {
  const { el, did, screen, terminal } = setup();
  withText(terminal, 'src/a.ts');
  press(el, 5);
  screen.dispose();
  expect(did.held).toEqual([]);
  await later(did);
  expect(did.opened).toEqual([]);
});

test('what was pressed is opened, also when something else is drawn there a moment later', async () => {
  const { el, did, terminal } = setup();
  withText(terminal, 'src/a.ts');
  press(el, 5);
  await import('./path-links');
  await Bun.sleep(0);
  withText(terminal, 'src/b.ts');
  await later(did);
  expect(did.opened).toEqual([['/w/src/a.ts', undefined]]);
});

test('pressed twice it is marked to be copied, and not opened', async () => {
  const { el, did, terminal } = setup();
  withText(terminal, 'src/a.ts');
  press(el, 5);
  expect(did.opened).toEqual([]);
  mouse(el, 'mousedown', 5);
  terminal.selected = 'src/a.ts';
  mouse(el, 'mouseup', 5);
  await later(did);
  expect(did.opened).toEqual([]);
});

test('a program that has the mouse is not covered by a window, unless Shift is held', async () => {
  const { el, did, terminal } = setup();
  withText(terminal, 'src/a.ts');
  for (const mode of ['x10', 'vt200', 'drag', 'any']) {
    terminal.modes.mouseTrackingMode = mode;
    press(el, 5);
    await later(did);
    expect([mode, did.opened]).toEqual([mode, []]);
  }
  mouse(el, 'mousedown', 5, { shiftKey: true });
  mouse(el, 'mouseup', 5, { shiftKey: true });
  await later(did);
  expect(did.opened).toEqual([['/w/src/a.ts', undefined]]);
});
