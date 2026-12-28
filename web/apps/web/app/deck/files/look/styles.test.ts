// The stylesheet in the script is the one in the source, and it is on the page while it is needed.
import { expect, test } from '@ultimat3/testing';
import { putOn } from './styles';
import { generated, SHEETS } from './styles.build';
import { aPage } from './testing/page';

test('after a change of a sheet its script is written again', async () => {
  for (const { source, target } of SHEETS) {
    // Else: bun apps/web/app/deck/files/look/styles.build.ts
    expect(await Bun.file(target).text()).toBe(await generated(source));
  }
});

test('the sheet is put on once, and goes with the last one who needs it', () => {
  using _ = aPage();
  const other = {} as CSSStyleSheet;
  const page = { adoptedStyleSheets: [other] };
  const [first, second] = [putOn(page), putOn(page)];
  expect(page.adoptedStyleSheets).toHaveLength(2);
  first();
  first();
  expect(page.adoptedStyleSheets).toHaveLength(2);
  second();
  expect(page.adoptedStyleSheets).toEqual([other]);
});
