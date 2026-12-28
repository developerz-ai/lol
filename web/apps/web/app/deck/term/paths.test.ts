import { expect, test } from 'bun:test';
import { type PathSpan, pathsIn } from './paths';

/** `path`, `path:line` or `path:line:column`. */
const short = ({ path, line, column }: PathSpan): string =>
  [path, line, column].filter((each) => each !== undefined).join(':');
const read = (text: string): readonly string[] => pathsIn(text).map(short);

// What programs print, word for word, and the paths in it.
test.each([
  // compilers
  [
    'src/lol/app/link.cpp:42:17: error: expected ‘;’ before ‘}’ token',
    ['src/lol/app/link.cpp:42:17'],
  ],
  ['In file included from src/lol/app/link.cpp:3:', ['src/lol/app/link.cpp:3']],
  ['                 from ../include/a.hpp:12,', ['../include/a.hpp:12']],
  [
    '/home/me/repo/src/main.cpp:7:10: fatal error: x.h: No such file',
    ['/home/me/repo/src/main.cpp:7:10', 'x.h'],
  ],
  ['CMake Error at cmake/deps.cmake:12 (message):', ['cmake/deps.cmake:12']],
  ['make: *** [Makefile:31: all] Error 2', ['Makefile:31']],
  [
    "app/deck/term/paths.ts(12,5): error TS2322: Type 'number' is not",
    ['app/deck/term/paths.ts:12:5'],
  ],
  ['apps/web/a.tsx:8:3 - error TS7006: Parameter', ['apps/web/a.tsx:8:3']],
  ['  --> src/main.rs:3:5', ['src/main.rs:3:5']],
  [
    '   ::: /rustc/90b35a6/library/core/src/option.rs:12:1',
    ['/rustc/90b35a6/library/core/src/option.rs:12:1'],
  ],
  ['./main.go:12:2: undefined: foo', ['./main.go:12:2']],
  ['\t/home/me/go/x_test.go:31 +0x1d', ['/home/me/go/x_test.go:31']],
  ['    x_test.go:31: got 1, want 2', ['x_test.go:31']],
  // tests and traces
  ['  File "tests/test_a.py", line 7, in test_a', ['tests/test_a.py:7']],
  ['  File "/home/me/My Project/a.py", line 7, in <module>', ['/home/me/My Project/a.py:7']],
  ['tests/test_a.py:12: AssertionError', ['tests/test_a.py:12']],
  ['FAILED tests/test_a.py::test_x - assert 1 == 2', ['tests/test_a.py']],
  ['      at refund (/home/me/shop/src/refund.ts:5:11)', ['/home/me/shop/src/refund.ts:5:11']],
  ['    at file:///home/me/shop/run.mjs:3:7', ['/home/me/shop/run.mjs:3:7']],
  [' ❯ src/refund.test.ts:12:5', ['src/refund.test.ts:12:5']],
  ['\tat com.acme.Shop.main(Shop.java:12)', ['Shop.java:12']],
  ['PHP Fatal error: x in /srv/www/index.php on line 12', ['/srv/www/index.php:12']],
  ['   at Shop.Main() in /src/Shop.cs:line 12', ['/src/Shop.cs:12']],
  // linters
  ['/home/me/shop/src/a.ts', ['/home/me/shop/src/a.ts']],
  ['src/a.ts:1:8: Unused import [Error/no-unused-vars]', ['src/a.ts:1:8']],
  ['  12:5  error  Unexpected any  @typescript-eslint/no-explicit-any', []],
  // git
  ['\tmodified:   web/apps/web/app/deck/app.tsx', ['web/apps/web/app/deck/app.tsx']],
  ['\tweb/apps/web/app/deck/find/', ['web/apps/web/app/deck/find/']],
  [' M src/main.cpp', ['src/main.cpp']],
  ['R  old.ts -> src/new.ts', ['old.ts', 'src/new.ts']],
  ['diff --git a/src/x.ts b/src/x.ts', ['a/src/x.ts', 'b/src/x.ts']],
  ['+++ b/bin/setup.sh', ['b/bin/setup.sh']],
  [' src/lol/app/link.cpp | 12 +++++++-----', ['src/lol/app/link.cpp']],
  [' .../deck/term/{paths.ts => links.ts} | 5 ++---', []],
  // search
  ["src/a.ts:12:import { b } from './b.ts'", ['src/a.ts:12', './b.ts']],
  ['src/a.ts:12:34abc', ['src/a.ts:12']],
  // lol, and other agents
  ['  ✓ edit test_calc.py +4 −1', ['test_calc.py']],
  ['● edit src/x.cpp', ['src/x.cpp']],
  ['  ✗ bash bun test ./web/x.ts (exit 1)', ['./web/x.ts']],
  ['⏺ Update(src/lol/app/link.cpp)', ['src/lol/app/link.cpp']],
  ['⎿ Read src/lol/app/link.cpp:40-60.', ['src/lol/app/link.cpp:40']],
  ['Look at @docs/plan.md, please', ['docs/plan.md']],
  // what is no text
  ['Saved report.xlsx, macro.xlsm and train.ipynb', ['report.xlsx', 'macro.xlsm', 'train.ipynb']],
  ['Error: Unable to access jarfile app.jar', ['app.jar']],
  [
    'Successfully built acme-1.2.0-py3-none-any.whl shop.war tool-0.1.0.vsix',
    ['acme-1.2.0-py3-none-any.whl', 'shop.war', 'tool-0.1.0.vsix'],
  ],
  ['Opened app.db3 (12 tables), app.sqlite3.', ['app.db3', 'app.sqlite3']],
  [
    'brand.ttf brand.otf -> brand.woff brand.woff2',
    ['brand.ttf', 'brand.otf', 'brand.woff', 'brand.woff2'],
  ],
  // around it
  ['│ src/a.ts │ ├── src/b.ts', ['src/a.ts', 'src/b.ts']],
  ['see `src/a.ts`, (src/b.ts) and "src/c.ts".', ['src/a.ts', 'src/b.ts', 'src/c.ts']],
  ['It is in src/a.ts. Or in src/b.ts?', ['src/a.ts', 'src/b.ts']],
  ['[a](docs/guide/web.md#L12) <src/a.ts>', ['docs/guide/web.md:12', 'src/a.ts']],
  ['bun build --outfile=dist/a.js', ['dist/a.js']],
  ['~/.lol/config.toml and ../x and ./configure', ['~/.lol/config.toml', '../x', './configure']],
  [
    'app/[id]/page.tsx app/(shop)/[...slug]/page.tsx',
    ['app/[id]/page.tsx', 'app/(shop)/[...slug]/page.tsx'],
  ],
  ['.github/workflows docs/idea/19-web.md', ['.github/workflows', 'docs/idea/19-web.md']],
  ['src/lol/app is a folder, src/größe/文件.ts a file', ['src/lol/app', 'src/größe/文件.ts']],
  ['node_modules/.bun/@xterm+xterm@6.0.0/a.js', ['node_modules/.bun/@xterm+xterm@6.0.0/a.js']],
] as const)('%s', (text, paths) => {
  expect(read(text)).toEqual([...paths]);
});

test.each([
  'https://example.com/a/b.ts:12 http://localhost:4300/deck?f=src/a.ts wss://x.dev/a.ts',
  'git@github.com:acme/shop.git ssh://git@github.com/acme/shop.git',
  'v1.13.0 1.2.3 bun@1.5.0 clang-tidy-22.1 @xterm/xterm@6.0.0 GLIBC_2.38',
  '2026/12/28 28/12/2026 12/28 Dec/28/2026 10:42:07 10:42',
  'and/or either/or TCP/IP n/a I/O 24/7 w/o km/h read/write 1/2',
  '@types/node @ultimat3/ui @scope/pkg',
  'main..feat a1d142a..7bb6133 origin/main...HEAD v1.0..v1.1 origin/main feat/v1-14',
  'text/html application/json image/svg+xml application/vnd.api+json text/x.foo',
  'localhost:4300 127.0.0.1:8080 example.com:443 me@example.com ghcr.io/lol',
  '/goal /planx /init / // /* */ -- -rf --files/x.ts -Isrc/a.h',
  'src/**/*.ts src/{a,b}.ts *.ts lib*.so C:\\src\\a.ts src/li… …/app/link.cpp',
  'e.g. i.e. etc. 10 a.m. U.S. ... .. . ../.. ~',
  'console.log(x) Math.max process.env foo.bar this.map x=3 50% #12 $1',
  '100/200.5 3/4.5 lol/1.9.0 Mozilla/5.0',
  'x'.repeat(3000),
])('no path in: %s', (text) => {
  expect(read(text)).toEqual([]);
});

test('a span is where it stands, with its line and without what is around it', () => {
  const text = '│ (src/a.ts:12:5), "b/c d.ts", line 3; @docs/x.md file:///w/y.ts:4';
  const at = pathsIn(text).map(({ start, end }) => text.slice(start, end));
  expect(at).toEqual(['src/a.ts:12:5', 'b/c d.ts', 'docs/x.md', 'file:///w/y.ts:4']);
});

test('what git puts before a path is told apart, as there may be such a folder', () => {
  expect(pathsIn('--- a/src/x.ts').map(({ path, or }) => [path, or])).toEqual([
    ['a/src/x.ts', 'src/x.ts'],
  ]);
  const ors = (line: string) => pathsIn(line).map(({ or }) => or);
  expect(ors('diff --git a/src/x.ts b/src/y.ts')).toEqual(['src/x.ts', 'src/y.ts']);
  expect(ors('│ +++ w/src/x.ts')).toEqual(['src/x.ts']);
  expect(ors('Binary files a/x.png and b/x.png differ')).toEqual(['x.png', 'x.png']);
  // Elsewhere it is the folder it says.
  expect(ors('read w/config.ts, a/b.ts:3')).toEqual([undefined, undefined]);
});

test('quotes are told apart one pair after the other', () => {
  expect(read(`'a' then "/w/my shop/a.ts" and '/w/b c.ts'`)).toEqual([
    '/w/my shop/a.ts',
    '/w/b c.ts',
  ]);
});

test('a line that somebody made to be slow costs no time either', () => {
  const most = 60_000;
  const lines = [
    '" ',
    ' ',
    "'a ",
    'a.',
    'a/',
    'a://',
    '[a',
    'a/[',
    '(a',
    'a.b:1 ',
    '"a b.ts" ',
    'e\u0301',
  ];
  for (const piece of lines) {
    for (const lead of ['', '"', 'a/']) {
      const line = lead + piece.repeat(most / piece.length);
      const before = performance.now();
      pathsIn(line);
      expect([piece, performance.now() - before < 250]).toEqual([piece, true]);
    }
  }
});

test('a long line costs no time', () => {
  const lines = [
    'a/'.repeat(1000),
    'a.'.repeat(1000),
    '[a'.repeat(1000),
    '(a)/'.repeat(500),
    '" '.repeat(1000),
  ];
  const before = performance.now();
  for (const line of lines) pathsIn(line);
  expect(performance.now() - before).toBeLessThan(250);
});
