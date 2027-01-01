import { expect, test } from 'bun:test';
import { passKey, STEP, wayOf } from './step-key';

const press = (key: string, more: Partial<KeyboardEvent> = {}) => {
  let isTaken = false;
  const event = {
    ...{ key, shiftKey: false, ctrlKey: false, altKey: false, metaKey: false },
    defaultPrevented: false,
    preventDefault: () => {
      isTaken = true;
    },
    ...more,
  };
  return { event, isTaken: () => isTaken };
};

test('F7 goes on and Shift+F7 goes back; no other key does, and none that somebody has had', () => {
  expect(wayOf(press('F7').event)).toBe(1);
  expect(wayOf(press('F7', { shiftKey: true }).event)).toBe(-1);
  expect(wayOf(press('F8').event)).toBeUndefined();
  for (const held of ['ctrlKey', 'altKey', 'metaKey', 'defaultPrevented']) {
    expect(wayOf(press('F7', { [held]: true }).event)).toBeUndefined();
  }
});

test('a key that was pressed beside a view is handed over to it, once', () => {
  const view = new EventTarget();
  const heard: unknown[] = [];
  view.addEventListener(STEP, (event) => heard.push((event as CustomEvent).detail));
  const back = press('F7', { shiftKey: true });
  passKey(back.event, view);
  expect([heard, back.isTaken()]).toEqual([[-1], true]);
  passKey(press('F7', { defaultPrevented: true }).event, view);
  passKey(press('a').event, view);
  expect(heard).toEqual([-1]);
  // Without a view the key is the browser's.
  const free = press('F7');
  passKey(free.event, undefined);
  expect(free.isTaken()).toBe(false);
});
