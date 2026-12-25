import { expect, test } from 'bun:test';
import { answerTo, type KeyPress } from './desk-keys';

const press = (keys: string): KeyPress => {
  const parts = keys.split(' ');
  return {
    key: parts.at(-1) ?? '',
    ctrlKey: parts.includes('ctrl'),
    shiftKey: parts.includes('shift'),
    altKey: parts.includes('alt'),
    metaKey: parts.includes('meta'),
  };
};
const linux = (keys: string) => answerTo(press(keys), false);
const mac = (keys: string) => answerTo(press(keys), true);

test('the shell keeps its own: history, words, the end of a program', () => {
  for (const keys of [
    'ctrl r',
    'ctrl w',
    'ctrl c',
    'ctrl a',
    'alt b',
    'alt .',
    'a',
    'Escape',
    'F5',
  ]) {
    expect(linux(keys)).toBe('shell');
    expect(mac(keys)).toBe('shell');
  }
  expect(mac('ctrl k')).toBe('shell');
  expect(mac('ctrl v')).toBe('shell');
  expect(linux('ctrl shift _')).toBe('shell');
  expect(linux('ctrl alt v')).toBe('shell');
});

test('the page keeps its switcher, the browser its pasting and its zoom', () => {
  for (const keys of ['ctrl k', 'ctrl v', 'ctrl shift V', 'ctrl -', 'ctrl =', 'ctrl 0', 'meta l']) {
    expect(linux(keys)).toBe('page');
  }
  for (const keys of ['meta k', 'meta v', 'meta -', 'meta r']) expect(mac(keys)).toBe('page');
});

test('copying', () => {
  expect(linux('ctrl shift C')).toBe('copy');
  expect(mac('meta c')).toBe('copy');
});

test('a line more, and what a Mac does with its command key', () => {
  expect(linux('shift Enter')).toEqual({ send: '\n' });
  expect(linux('Enter')).toBe('shell');
  expect(mac('meta ArrowLeft')).toEqual({ send: '\x01' });
  expect(mac('meta ArrowRight')).toEqual({ send: '\x05' });
  expect(mac('meta Backspace')).toEqual({ send: '\x15' });
});
