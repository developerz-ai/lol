import { afterEach, beforeEach, expect, test } from 'bun:test';
import { withSheets } from './sheets';

const own = globalThis.CSSStyleSheet;
beforeEach(() => {
  globalThis.CSSStyleSheet = class {
    text = '';
    replaceSync(text: string): void {
      this.text = text;
    }
  } as unknown as typeof CSSStyleSheet;
});
afterEach(() => {
  globalThis.CSSStyleSheet = own;
});

interface Made {
  name: string;
  textContent: string;
  remove(): void;
}

const fakePage = () => {
  const removed: string[] = [];
  const page = {
    adoptedStyleSheets: [] as { readonly text: string }[],
    createElement: (name: string): Made => ({
      name,
      textContent: '',
      remove: () => void removed.push(name),
    }),
  };
  return { page, removed, asDocument: page as unknown as Document };
};

test('when it fails the page makes its elements as before', () => {
  const { page, asDocument } = fakePage();
  const before = page.createElement;
  expect(() =>
    withSheets(asDocument, () => {
      throw new TypeError('no room');
    }),
  ).toThrow('no room');
  expect(page.createElement).toBe(before);
});

test('a style made meanwhile writes into an adopted sheet, until it is removed', () => {
  const { page, removed, asDocument } = fakePage();
  page.adoptedStyleSheets = [{ text: 'mine' }];
  const [style, other] = withSheets(asDocument, () => [
    page.createElement('style'),
    page.createElement('div'),
  ]) as [Made, Made];
  expect([style.name, other.name]).toEqual(['span', 'div']);
  style.textContent = '.a { color: red }';
  // xterm reads it back and writes more, long after.
  style.textContent += '.b {}';
  expect(page.adoptedStyleSheets.map(({ text }) => text)).toEqual([
    'mine',
    '.a { color: red }.b {}',
  ]);
  style.remove();
  expect(page.adoptedStyleSheets).toEqual([{ text: 'mine' }]);
  expect(removed).toEqual(['span']);
  expect(page.createElement('style').name).toBe('style');
});
