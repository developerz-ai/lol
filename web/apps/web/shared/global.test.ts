// The global layer reaches this app's module graph through exactly one edge. Cut it and every
// `var(--…)` a component emits resolves to nothing: the app renders unstyled, with every test of
// every component still green.
import { registeredStylesheets } from '@ultimat3/render/server';
import { expect, unitTest } from '@ultimat3/testing';
import './global';

unitTest('importing shared/global registers the one global stylesheet', () => {
  const sheets = registeredStylesheets().filter((sheet) => sheet.global);
  // Split on either separator: `file` is a host path, `D:\…\global.scss` on Windows.
  expect(sheets.map((sheet) => sheet.file.split(/[\\/]/).slice(-3).join('/'))).toEqual([
    'web/shared/global.scss',
  ]);
  // The custom properties themselves, declared once on the root — what `tokens.role()` refers to.
  expect(sheets[0]?.css).toContain(':root{');
  expect(sheets[0]?.css).toContain('--color-bg:');
});

unitTest(
  'in the colours a system forces, what is picked and what needs somebody is still told',
  () => {
    const css = registeredStylesheets().find((sheet) => sheet.global)?.css ?? '';
    // Grounds and shadows are gone there, and with them every row in view and tab in front.
    const forced = css.slice(css.lastIndexOf('@media(forced-colors: active){'));
    for (const is of ['[aria-selected=true]', '[aria-current]', '[aria-pressed=true]']) {
      expect(forced).toContain(is);
    }
    expect(forced).toMatch(/outline:[^;}]*Highlight/);
    // The dab is its ground: it keeps it.
    const dab = Bun.file(new URL('./tokens.scss', import.meta.url)).text();
    return expect(dab).resolves.toMatch(/@mixin marked \{[^}]*forced-color-adjust: none/);
  },
);

unitTest('the browser’s own controls are dark too, also where it has `light` stored', () => {
  const css = registeredStylesheets().find((sheet) => sheet.global)?.css ?? '';
  // It weighs as much as the framework's own word for `light`, so it has to stand after that.
  const last = [...css.matchAll(/([^{}]*)\{color-scheme:(\w+)/g)].at(-1);
  expect([last?.[1], last?.[2]]).toEqual([':root,html[data-theme]', 'dark']);
});
