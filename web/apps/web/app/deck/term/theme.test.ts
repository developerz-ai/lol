import { expect, test } from 'bun:test';
import { themeOf } from './theme';

const dark: Record<string, string> = {
  bg: '18 18 20',
  surface: '34 34 39',
  'surface-raised': '44 44 50',
  line: '72 72 80',
  fg: '228 226 222',
  'fg-strong': '248 247 245',
  'fg-muted': '155 151 145',
  accent: '96 170 240',
  danger: '240 110 110',
  success: '74 190 130',
  warning: '226 170 66',
  info: '96 170 240',
  'chart-5': '203 126 189',
};
const light: Record<string, string> = {
  ...dark,
  bg: '253 246 240',
  surface: '250 245 241',
  'surface-raised': '255 255 255',
  line: '208 198 188',
  fg: '38 34 31',
  'fg-strong': '17 15 13',
};
const of = (tokens: Record<string, string>) => themeOf((name) => ` ${tokens[name] ?? ''} `);

test('a token the page has not is black, not a crash', () => {
  expect(themeOf(() => '').background).toBe('rgba(0, 0, 0, 1)');
});

test('the page and its terminal share one ground and one ink', () => {
  expect(of(dark).background).toBe('rgba(18, 18, 20, 1)');
  expect(of(dark).foreground).toBe('rgba(228, 226, 222, 1)');
  expect(of(dark).red).toBe('rgba(240, 110, 110, 1)');
  expect(of(dark).selectionBackground).toBe('rgba(96, 170, 240, 0.35)');
});

test('black is dark and white is light in both', () => {
  expect(of(dark).black).toBe('rgba(34, 34, 39, 1)');
  expect(of(dark).white).toBe('rgba(228, 226, 222, 1)');
  expect(of(light).black).toBe('rgba(38, 34, 31, 1)');
  expect(of(light).white).toBe('rgba(208, 198, 188, 1)');
  expect(of(light).brightWhite).toBe('rgba(255, 255, 255, 1)');
});

test('bright goes towards the ink, cyan between green and blue', () => {
  expect(of(dark).cyan).toBe('rgba(85, 180, 185, 1)');
  expect(of(dark).brightRed).toBe('rgba(242, 144, 144, 1)');
});
