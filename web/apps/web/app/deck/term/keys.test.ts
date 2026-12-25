import { expect, test } from 'bun:test';
import { barKey, nextSticky, spent, withCtrl } from './keys';

test('Ctrl leaves alone what it has no meaning for', () => {
  expect(withCtrl('é')).toBe('é');
  expect(withCtrl('ls -la')).toBe('ls -la');
  expect(withCtrl('1')).toBe('1');
  expect(withCtrl('')).toBe('');
});

test('Ctrl and a letter is the control byte, small or capital', () => {
  expect(withCtrl('c')).toBe('\x03');
  expect(withCtrl('R')).toBe('\x12');
  expect(withCtrl('[')).toBe('\x1b');
  expect(withCtrl(' ')).toBe('\0');
  expect(withCtrl('/')).toBe('\x1f');
  expect(withCtrl('?')).toBe('\x7f');
});

test('Ctrl holds for one key, or until it is tapped again', () => {
  expect(nextSticky('off')).toBe('once');
  expect(nextSticky('once')).toBe('locked');
  expect(nextSticky('locked')).toBe('off');
  expect(spent('once')).toBe('off');
  expect(spent('locked')).toBe('locked');
  expect(spent('off')).toBe('off');
});

test('arrows follow the mode the program asked for, and Ctrl moves by word', () => {
  expect(barKey('up', false, false)).toBe('\x1b[A');
  expect(barKey('up', false, true)).toBe('\x1bOA');
  expect(barKey('left', true, true)).toBe('\x1b[1;5D');
  expect(barKey('right', false, false)).toBe('\x1b[C');
  expect(barKey('down', false, false)).toBe('\x1b[B');
});

test('Esc and Tab', () => {
  expect(barKey('esc', false, false)).toBe('\x1b');
  expect(barKey('tab', false, false)).toBe('\t');
  expect(barKey('tab', true, false)).toBe('\x1b[Z');
});
