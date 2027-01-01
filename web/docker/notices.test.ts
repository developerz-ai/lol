import { afterAll, expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, rmSync, symlinkSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { notices, packagesIn } from './notices';

const scratch = mkdtempSync(join(tmpdir(), 'lol-notices-'));
afterAll(() => rmSync(scratch, { recursive: true, force: true }));

const put = (path: string, text: string): void => {
  const file = join(scratch, path);
  mkdirSync(dirname(file), { recursive: true });
  writeFileSync(file, text);
};
const npm = (at: string, name: string, version: string): void =>
  put(`${at}/package.json`, JSON.stringify({ name, version, license: 'MIT' }));

test('every package of the store with its texts, one that only its README has, and no link twice', () => {
  const store = 'a/node_modules/.bun';
  npm(`${store}/@x+one@1.0.0/node_modules/@x/one`, '@x/one', '1.0.0');
  put(`${store}/@x+one@1.0.0/node_modules/@x/one/LICENSE`, 'MIT\r\n\r\nby Ann\r\n');
  put(`${store}/@x+one@1.0.0/node_modules/@x/one/fonts/LICENSE_FONT`, 'OFL');
  put(`${store}/@x+one@1.0.0/node_modules/@x/one/license.js`, 'code()');
  npm(`${store}/two@2.0.0/node_modules/two`, 'two', '2.0.0');
  put(`${store}/two@2.0.0/node_modules/two/license.md`, 'MIT\n\nby Ann\n');
  npm('a/node_modules/old', 'old', '0.1.0');
  put('a/node_modules/old/readme.md', '# old\n\nUse it.\n\n## License\n\nMIT, by Bob\n');
  symlinkSync(
    join(scratch, store, 'two@2.0.0/node_modules/two'),
    join(scratch, 'a/node_modules/two'),
  );
  const { text, without } = notices(packagesIn(join(scratch, 'a/node_modules')));
  expect(without).toEqual([]);
  expect(text.split(`\n${'='.repeat(80)}\n`).slice(1)).toEqual([
    '@x/one 1.0.0\n\nOFL\n',
    '@x/one 1.0.0, two 2.0.0\n\nMIT\n\nby Ann\n',
    'old 0.1.0\n\n## License\n\nMIT, by Bob\n',
  ]);
});

test("the modules of Go's cache, by the names their authors gave them", () => {
  put('go/github.com/!burnt!sushi/toml@v1.6.0/COPYING', 'MIT');
  put('go/go@1.27.3/LICENSE', 'BSD');
  const found = new Map(packagesIn(join(scratch, 'go')).map(({ name, texts }) => [name, texts]));
  expect(found).toEqual(
    new Map([
      ['github.com/BurntSushi/toml v1.6.0', ['MIT']],
      ['go 1.27.3', ['BSD']],
    ]),
  );
});

test('a package without a text is named, and ends the build', async () => {
  npm('b/node_modules/bare', 'bare', '1.0.0');
  put('b/node_modules/bare/README.md', '# bare\n\nIt is licensed.\n');
  expect(notices(packagesIn(join(scratch, 'b/node_modules'))).without).toEqual(['bare 1.0.0']);
  const script = join(import.meta.dir, 'notices.ts');
  const run = Bun.spawn(['bun', script, join(scratch, 'b/node_modules')], { stderr: 'pipe' });
  expect(await run.exited).toBe(1);
  expect(await new Response(run.stderr).text()).toContain('bare 1.0.0 has no licence text');
  expect(await new Response(run.stdout).text()).toBe('');
});
