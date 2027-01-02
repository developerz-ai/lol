import { expect, test } from 'bun:test';
import { stopwatch } from '../../../test/stopwatch';
import { finder, type Hit, indexOf, readAsked } from './match';

const DIR = '/home/me/workspace/acme/lol';
const NAMES = [
  'CMakeLists.txt',
  'Makefile',
  'README.md',
  'bin/check',
  'docs/guide/web.md',
  'docs/idea/19-web.md',
  'package.json',
  'src/HTTPServer.java',
  'src/lol/agent/compact.cpp',
  'src/lol/agent/run.cpp',
  'src/lol/app/link.cpp',
  'src/lol/app/link.hpp',
  'src/lol/app/link_events.cpp',
  'src/lol/app/session.cpp',
  'src/lol/app/session.hpp',
  'src/lol/app/session_record.cpp',
  'src/lol/store/sessions.cpp',
  'src/lol/ui/screen.cpp',
  'tests/app_session_test.cpp',
  'tests/ui_screen_test.cpp',
  'web/apps/web/app/deck/files/file-view.tsx',
  'web/apps/web/app/deck/files/files-window.tsx',
  'web/apps/web/app/deck/files/files.module.scss',
  'web/apps/web/app/deck/files/tree.test.ts',
  'web/apps/web/app/deck/files/tree.tsx',
  'web/apps/web/app/deck/nav/side-sheet.tsx',
  'web/apps/web/app/deck/session/session-page.tsx',
  'web/apps/web/app/deck/store/spoken-hub.ts',
  'web/apps/web/app/deck/store/types.ts',
  'web/apps/web/app/deck/term/screen.test.ts',
  'web/apps/web/app/deck/term/screen.ts',
  'web/packages/relay/README.md',
  'web/packages/relay/src/box/scripts/session.sh',
  'web/x.manifest.json',
];
const index = indexOf(NAMES);
const search = (typed: string, seen: readonly string[] = []): readonly Hit[] =>
  finder(index)(readAsked(typed, DIR), seen);
const names = (typed: string, seen?: readonly string[]): readonly string[] =>
  search(typed, seen).map(({ name }) => name);
const last = (name: string | undefined): string | undefined =>
  name?.slice(name.lastIndexOf('/') + 1);

test.each([
  // the beginnings of words, by humps, signs and folders
  ['fw', 'web/apps/web/app/deck/files/files-window.tsx'],
  ['FilW', 'web/apps/web/app/deck/files/files-window.tsx'],
  ['fiwi', 'web/apps/web/app/deck/files/files-window.tsx'],
  ['sr', 'src/lol/app/session_record.cpp'],
  ['HS', 'src/HTTPServer.java'],
  ['hserv', 'src/HTTPServer.java'],
  ['cml', 'CMakeLists.txt'],
  ['19', 'docs/idea/19-web.md'],
  ['app/ses', 'src/lol/app/session.cpp'],
  ['deck/tree', 'web/apps/web/app/deck/files/tree.tsx'],
  ['a/r', 'src/lol/agent/run.cpp'],
  ['relay/', 'web/packages/relay/README.md'],
  // an exact name before all, a shorter path before a longer one
  ['session', 'src/lol/app/session.cpp'],
  ['screen.ts', 'web/apps/web/app/deck/term/screen.ts'],
  ['screen.cpp', 'src/lol/ui/screen.cpp'],
  ['readme', 'README.md'],
  ['check', 'bin/check'],
  ['web.md', 'docs/guide/web.md'],
  // the name before its folder, and the folder when there is no such name
  ['link', 'src/lol/app/link.cpp'],
  ['guide', 'docs/guide/web.md'],
  // a space and a star are any letters
  ['tree scss', undefined],
  ['files scss', 'web/apps/web/app/deck/files/files.module.scss'],
  ['*.java', 'src/HTTPServer.java'],
  ['ses*sh', 'web/packages/relay/src/box/scripts/session.sh'],
  ['deck tree', 'web/apps/web/app/deck/files/tree.tsx'],
  // letters picked out of a name, close together, and never over folders
  ['flwndw', 'web/apps/web/app/deck/files/files-window.tsx'],
  ['ssnpg', 'web/apps/web/app/deck/session/session-page.tsx'],
  ['wbdckfl', undefined],
  ['zzz', undefined],
  ['', undefined],
  ['  * ', undefined],
  // pasted
  ['src/lol/app/link.cpp:42:17: error: expected', 'src/lol/app/link.cpp'],
  [`${DIR}/src/lol/ui/screen.cpp`, 'src/lol/ui/screen.cpp'],
  ['~/workspace/acme/lol/bin/check', 'bin/check'],
  ['lol/src/lol/app/link.hpp', 'src/lol/app/link.hpp'],
  ['./src/lol/app/link.hpp', 'src/lol/app/link.hpp'],
  ['b/src/lol/app/link.hpp', 'src/lol/app/link.hpp'],
  ['"src/lol/app/link.hpp",', 'src/lol/app/link.hpp'],
] as const)('%p finds %p', (typed, first) => {
  expect(names(typed)[0]).toBe(first as string);
});

test('a line behind the name is where to go, and a colon on its way to one changes nothing', () => {
  expect(readAsked('link:42', DIR)).toEqual({ texts: ['link'], line: 42 });
  expect(readAsked('link.cpp(12,5): error', DIR)).toEqual({ texts: ['link.cpp'], line: 12 });
  expect(readAsked('docs/a.md#L7', DIR)).toEqual({ texts: ['docs/a.md'], line: 7 });
  expect(readAsked('link:', DIR)).toEqual({ texts: ['link'] });
  // Without a name it is one of the file that is open.
  expect(readAsked(':42', DIR)).toEqual({ texts: [''], line: 42 });
  expect(readAsked(':', DIR)).toEqual({ texts: [''] });
  expect(readAsked('app/(shop)/page.tsx', DIR).texts[0]).toBe('app/(shop)/page.tsx');
});

test('whole pieces stand before letters that are picked out, and what fits poorly is not there', () => {
  expect(names('session').map(last)).toEqual([
    'session.cpp',
    'session.hpp',
    'session.sh',
    'sessions.cpp',
    'session_record.cpp',
    'session-page.tsx',
    'app_session_test.cpp',
  ]);
  // `s…c…r…e…e…n` is nowhere else.
  expect(new Set(names('screen').map(last))).toEqual(
    new Set(['screen.ts', 'screen.cpp', 'screen.test.ts', 'ui_screen_test.cpp']),
  );
  // Only where no name has it: the folder, then letters.
  expect(names('store').map(last)).toEqual(['sessions.cpp', 'types.ts', 'spoken-hub.ts']);
  expect(names('ssn').map(last)[0]).toBe('session.cpp');
});

test('a capital is the beginning of a word, small letters are either', () => {
  expect(names('SP').map(last)).toEqual(['session-page.tsx']);
  expect(names('http').map(last)).toEqual(['HTTPServer.java']);
  expect(names('README').map(last)).toEqual(['README.md', 'README.md']);
  expect(names('seSsion')).toEqual([]);
});

test('the last files go before others that fit as well, and not before what fits better', () => {
  const page = 'web/apps/web/app/deck/session/session-page.tsx';
  const record = 'src/lol/app/session_record.cpp';
  expect(names('sess', [page, record]).slice(0, 2)).toEqual([page, record]);
  expect(names('session', [page])[0]).toBe('src/lol/app/session.cpp');
});

test('the letters that were typed are marked in the name', () => {
  const marked = (typed: string): string | undefined => {
    const [hit] = search(typed);
    if (hit === undefined) return undefined;
    const name = last(hit.name) ?? '';
    return hit.marks.map(([from, to]) => name.slice(from, to)).join('|');
  };
  expect(['fiwi', 'app/ses', 'files scss', 'guide', 'flwndw'].map(marked)).toEqual([
    'fi|wi',
    'ses',
    'files|scss',
    '',
    'f|l|w|nd|w',
  ]);
});

test('a path from the root of the server is that file, also when a folder is called as this one', () => {
  const find = finder(indexOf(['repo/src/main.ts', 'src/main.ts']));
  // Also when the other one was seen lately.
  const first = (typed: string) => find(readAsked(typed, '/repo'), ['repo/src/main.ts'])[0];
  expect(first('/repo/src/main.ts:4')).toEqual({ name: 'src/main.ts', marks: [[0, 7]] });
  expect(first('repo/src/main.ts')?.name).toBe('repo/src/main.ts');
  expect(first('/repo/repo/src/main.ts')?.name).toBe('repo/src/main.ts');
  expect(find(readAsked('/repo/src/mai', '/repo'), [])[0]?.name).toBe('src/main.ts');
});

test('words fit wherever they stand in their order, not only at the beginning of one', () => {
  const find = finder(indexOf(['xfoobar-foo.ts', 'bar-foo.ts']));
  expect(find(readAsked('foo bar', DIR), [])).toEqual([
    ...[{ name: 'xfoobar-foo.ts', marks: [[1, 4] as const, [4, 7] as const] }],
  ]);
});

test('a letter more only takes rows away, and what is left stands as if nothing was typed before', () => {
  const find = finder(index);
  const steps = (word: string): readonly (readonly string[])[] =>
    Array.from({ length: word.length }, (_, at) => {
      const asked = readAsked(word.slice(0, at + 1), DIR);
      const now = find(asked, []).map(({ name }) => name);
      expect(now).toEqual(finder(index)(asked, []).map(({ name }) => name));
      return now;
    });
  for (const word of ['session.cpp', 'fileswindow', 'SessionPage', 'link_ev']) {
    let before: readonly string[] | undefined;
    for (const now of steps(word)) {
      if (before !== undefined) expect(now.filter((name) => !before?.includes(name))).toEqual([]);
      before = now;
    }
  }
  for (const word of ['app/link_e', 'deck tree.ts', 'store', 'flwndw', 'ses*sh', 'zz']) steps(word);
});

/** Paths as a large repository has them. */
const many = (count: number): readonly string[] => {
  const words =
    'session link file view tree window screen app store relay test page util core model'.split(
      ' ',
    );
  let seed = 7;
  const pick = (): string => {
    seed = (seed * 1_103_515_245 + 12_345) % 2_147_483_648;
    return words[Math.floor(seed / 65_536) % words.length] ?? '';
  };
  return Array.from({ length: count }, (_, at) => {
    const dirs = [pick(), pick(), pick(), `pkg${at % 97}`].slice(0, 1 + (at % 4));
    return `${dirs.join('/')}/${pick()}-${pick()}${at}.ts`;
  });
};

test('fifty thousand files take a moment for each letter, whatever the names are', () => {
  const find = finder(indexOf(many(50_000)));
  const times: number[] = [];
  // Twice: the first letters are for the compiler.
  for (const word of [
    'session',
    'sefi',
    'store/lin',
    'svw',
    'zz',
    'session',
    'sefi',
    'store/lin',
  ]) {
    for (let end = 1; end <= word.length; end += 1) {
      const took = stopwatch();
      find(readAsked(word.slice(0, end), DIR), []);
      times.push(took());
    }
  }
  const middle = times.toSorted((a, b) => a - b)[Math.floor(times.length / 2)] ?? 0;
  // Measured 3 ms on 2026-12-28; a machine that does ten things at once is slower.
  expect(middle).toBeLessThan(25);
  // Every letter is in it, and in no order that fits.
  const same = indexOf([`c${'a-'.repeat(200)}.ts`]);
  const took = stopwatch();
  expect(finder(same)({ texts: [`${'a'.repeat(60)}c`] }, [])).toEqual([]);
  expect(took()).toBeLessThan(50);
});
