// The brand the boot inlines: `defineTheme` has already refused a pair below WCAG AA at import.
import { expect, unitTest } from '@ultimat3/testing';
import { brand } from './theme';

unitTest('the brand states both themes and has no accent hue: what can be pressed is ink', () => {
  expect(brand.css).toContain("html[data-theme='dark']");
  expect(brand.css).toContain("html[data-theme='light']");
  const accents = [...brand.css.matchAll(/--color-accent: (\d+) (\d+) (\d+);/g)];
  expect(accents.length).toBeGreaterThan(1);
  for (const [, red, green, blue] of accents) {
    const channels = [Number(red), Number(green), Number(blue)];
    expect(Math.max(...channels) - Math.min(...channels)).toBeLessThan(12);
  }
});
