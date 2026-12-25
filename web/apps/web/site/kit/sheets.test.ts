// What a page before the sign-in loads, asked of the registry a document's stylesheet is made from.

import { basename, join } from 'node:path';
import { compileStylesheet, registeredStylesheets, stylesFor } from '@ultimat3/render/server';
import { expect, unitTest } from '@ultimat3/testing';
import { Glob } from 'bun';
import '../../shared/global';
import '../page';
import '../offline/page';
import '../sign-in/page';
import { KIT } from './sheets';

const here = [...new Glob('*.module.scss').scanSync(import.meta.dir)].map((name) =>
  join(import.meta.dir, name),
);

unitTest('a class of the kit has the same name in the copy these pages load', async () => {
  expect(here.length).toBeGreaterThan(4);
  for (const file of here) {
    const own = compileStylesheet(file, await Bun.file(file).text());
    const kits = join(KIT, 'components', basename(file));
    expect(own.classes).toEqual(compileStylesheet(kits, await Bun.file(kits).text()).classes);
  }
});

unitTest('they load what they use of the kit and nothing of the deck', () => {
  const css = stylesFor('site');
  const kits = registeredStylesheets().filter((sheet) => sheet.file.startsWith(KIT));
  // The barrel did register them all: were it to stop, all of this could go.
  expect(kits.length).toBeGreaterThan(80);
  expect(kits.every((sheet) => sheet.surface === 'app')).toBe(true);
  expect(css).toContain('.variant-primary_');
  // measured: 5.7 kB with gzip. All of the kit is 20, the deck 12.
  expect(Bun.gzipSync(css).length).toBeLessThan(8_000);
});
