// How the page's tokens become a terminal's colours. What they are, and whether they are read, is
// measured in `shared/theme.test.ts`.
import { expect, test } from 'bun:test';
import { themeOf } from './theme';

const tokens: Record<string, string> = {
  bg: '18 18 20',
  surface: '34 34 39',
  fg: '228 226 222',
  'fg-strong': '248 247 245',
  'fg-muted': '155 151 145',
  accent: '96 170 240',
  danger: '240 110 110',
  success: '74 190 130',
  warning: '226 170 66',
  info: '96 170 240',
  'chart-1': '105 201 255',
  'chart-5': '203 126 189',
};
const theme = themeOf((name) => ` ${tokens[name] ?? ''} `);

test('a token the page has not is black, not a crash', () => {
  expect(themeOf(() => '').background).toBe('rgba(0, 0, 0, 1)');
});

test('the page and its terminal share one ground, one ink and what is selected', () => {
  expect(theme.background).toBe('rgba(18, 18, 20, 1)');
  expect(theme.foreground).toBe('rgba(228, 226, 222, 1)');
  expect(theme.red).toBe('rgba(240, 110, 110, 1)');
  expect(theme.selectionBackground).toBe('rgba(105, 201, 255, 0.3)');
});

test('a bar that a program draws in black is seen on the ground', () => {
  expect(theme.black).toBe('rgba(34, 34, 39, 1)');
  expect(theme.white).toBe('rgba(228, 226, 222, 1)');
  expect(theme.brightWhite).toBe('rgba(248, 247, 245, 1)');
});

test('bright goes towards the ink, cyan between green and blue', () => {
  expect(theme.cyan).toBe('rgba(85, 180, 185, 1)');
  expect(theme.brightRed).toBe('rgba(242, 144, 144, 1)');
});
