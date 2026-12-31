// Colours of a text: they may be wrong now and then, the text never.
import { expect, test } from 'bun:test';
import { MAX_FILE_BYTES } from '@web/protocol';
import { Glob } from 'bun';
import { stopwatch } from '../../../test/stopwatch';
import { kindOf, languageIn } from './kinds';
import { marksOf, rowsOf } from './marks';
import { paint, repaint } from './paint';

const textOf = (lines: ReturnType<typeof paint>): string =>
  lines.map((line) => line.map(([, words]) => words).join('')).join('\n');

/** `keyword:const` and so on; what has no colour is left out. */
const painted = (name: string, text: string): readonly string[] =>
  paint(text, languageIn(name, text)).flatMap((line) =>
    line.flatMap(([colour, words]) => (colour === undefined ? [] : [`${colour}:${words}`])),
  );

test('no letter is lost or moved, in any language, also where a text or comment has no end', async () => {
  const nasty = [
    '',
    '\n',
    '\n\n a\r\n',
    '"',
    "'a\n`b\n/* c\n'''d\n<!-- e",
    '```ts\nconst a = 1;\n```\n~~~\nno end',
    '#include <a\n#[b\n${c\n$(d\n[e\nr#"f',
    '🚀 ü = "\\',
    '\\'.repeat(50),
    '\u0000\u2028',
  ];
  const names = 'a.ts a.html a.css a.yml a.sh a.json a.py a.rb a.go a.rs a.cpp a.java a.php a.sql'
    .concat(' a.lua a.ex Dockerfile Makefile a.cmake a.tf a.diff a.md a.unknown')
    .split(' ');
  for (const name of names) {
    for (const text of nasty) expect(textOf(paint(text, languageIn(name, text)))).toBe(text);
  }
  const dir = `${import.meta.dir}/..`;
  for await (const file of new Glob('*/*.{ts,tsx,scss}').scan(dir)) {
    const text = await Bun.file(`${dir}/${file}`).text();
    expect(textOf(paint(text, kindOf(file).language))).toBe(text);
  }
});

test('no text makes a pattern start over again and again', () => {
  const names = ['a.ts', 'a.html', 'a.yml', 'a.py', 'a.rs', 'a.md', 'a.cpp', 'a.sh'];
  const pieces = ['"', "'", '`', '~', '/*', '<', '<!--', '#', '$(', 'r"', '[', '"""', 'a.', '- '];
  for (const piece of [...pieces, ' ', '\t', '\\', '```\n', '\n', '``` \n   ']) {
    // On one line, and on as many as are painted: a line over 2000 letters is not.
    const long = piece.repeat(Math.ceil(MAX_FILE_BYTES / 4 / piece.length));
    const lines = (long.match(/[\s\S]{1,1900}/g) ?? []).join('\n');
    for (const name of names) {
      const took = stopwatch();
      for (const text of [long, lines]) paint(text, kindOf(name).language);
      expect([name, piece, took() < 1000]).toEqual([name, piece, true]);
    }
  }
  // Each of the 160 has its second. Together they take 4 to 5 s, which is the runner's own limit.
}, 60_000);

test('a file at its largest is painted before anybody notices, and in colours', async () => {
  const one = await Bun.file(`${import.meta.dir}/files-window.tsx`).text();
  const text = one.repeat(Math.ceil(MAX_FILE_BYTES / one.length)).slice(0, MAX_FILE_BYTES);
  const took = stopwatch();
  const lines = paint(text, 'script');
  expect(took()).toBeLessThan(1000);
  const coloured = lines.filter((line) => line.some(([colour]) => colour !== undefined));
  expect(coloured.length).toBeGreaterThan(lines.length / 2);
  expect(textOf(lines)).toBe(text);
});

test('comments, texts, numbers and words, and none of them inside another', () => {
  expect(painted('a.ts', `const a = "// no"; // 'yes' 1\nfoo(A_B, 0x1f, Money)`)).toEqual([
    'keyword:const',
    'string:"// no"',
    "comment:// 'yes' 1",
    'call:foo',
    'number:A_B',
    'number:0x1f',
    'type:Money',
  ]);
  expect(painted('a.ts', 'x = a / b / c; y = /[/]"/g; props.type; { type: 1 }')).toEqual([
    'string:/[/]"/g',
    'number:1',
  ]);
  expect(painted('a.tsx', '<Show when={a}>b</Show>')).toEqual(['tag:Show', 'key:when', 'tag:Show']);
  expect(painted('a.py', "def f():\n  '''a\n  b'''\n  return # c")).toEqual([
    'keyword:def',
    'call:f',
    "string:'''a",
    "string:  b'''",
    'keyword:return',
    'comment:# c',
  ]);
  expect(painted('a.yml', 'on: [push] # when\nurl: http://a/#b')).toEqual([
    'key:on',
    'comment:# when',
    'key:url',
  ]);
  expect(painted('a.sql', 'SELECT 1 -- one')).toEqual([
    'keyword:SELECT',
    'number:1',
    'comment:-- one',
  ]);
  expect(painted('a.rs', "fn a<'b>(c: &'b str) -> char { 'd' }")).toContain("string:'d'");
  expect(painted('a.diff', '@@ -1 +1 @@\n-a\n+b\n c')).toEqual([
    'heading:@@ -1 +1 @@',
    'removed:-a',
    'added:+b',
  ]);
});

test('a sentence among the code does not turn what follows inside out', () => {
  expect(painted('a.tsx', "<p>Don't</p>;\nconst a = 'b';")).toEqual([
    'tag:p',
    'type:Don',
    'tag:p',
    'keyword:const',
    "string:'b'",
  ]);
  expect(painted('a.sh', "cat <<end\nit doesn't.\nend\nexit 0 # 'a'")).toEqual([
    'keyword:exit',
    'number:0',
    "comment:# 'a'",
  ]);
  expect(painted('a.sh', "echo 'a\nb' $'c'")).toEqual([
    'keyword:echo',
    "string:'a",
    "string:b'",
    "string:$'c'",
  ]);
  expect(painted('a.yml', "about: It isn't on, no\nhow: 'on'")).toEqual([
    'key:about',
    'key:how',
    "string:'on'",
  ]);
});

test('a value of settings is a word of theirs only as a whole', () => {
  expect(painted('a.yml', 'a: true\nb: [no, Off] # c\n- yes\nd: turn it on')).toEqual([
    'key:a',
    'keyword:true',
    'key:b',
    'keyword:no',
    'keyword:Off',
    'comment:# c',
    'keyword:yes',
    'key:d',
  ]);
  expect(painted('a.toml', 'a = false\n[b]')).toEqual(['key:a', 'keyword:false', 'type:[b]']);
});

test('an address in a stylesheet is no comment', () => {
  expect(painted('a.css', 'a { b: url(https://c/d); } // e\n/* f */')).toEqual([
    'key:b',
    'call:url',
    'comment:// e',
    'comment:/* f */',
  ]);
});

test('a raw text of C++ goes on over its lines, and what is in it is no code', () => {
  expect(painted('a.cpp', 'auto a = R"sql(select "b"\n// c)sql"; int d;')).toEqual([
    'keyword:auto',
    'string:R"sql(select "b"',
    'string:// c)sql"',
    'keyword:int',
  ]);
  expect(painted('a.cc', 'f(R"(")", 1)')).toEqual(['call:f', 'string:R"(")"', 'number:1']);
});

test('each of the languages people write here has its words', () => {
  const words = (name: string, text: string): readonly string[] =>
    painted(name, text).flatMap((each) => /^keyword:(.*)/.exec(each)?.[1] ?? []);
  expect(words('a.go', 'func f(a uint8) error { return nil }')).toEqual([
    'func',
    'uint8',
    'error',
    'return',
    'nil',
  ]);
  expect(words('a.rs', 'pub fn f(a: u16) -> f64')).toEqual(['pub', 'fn', 'u16', 'f64']);
  expect(words('a.rb', 'def f; end # end')).toEqual(['def', 'end']);
  expect(words('a.sql', 'BEGIN; select 1; Commit;')).toEqual(['BEGIN', 'select', 'Commit']);
  expect(words('Dockerfile', 'FROM a AS b\nRUN from')).toEqual(['FROM', 'AS', 'RUN']);
  expect(words('a.json', '{ "true": null }')).toEqual(['null']);
  expect(languageIn('.prettierrc', '{}')).toBe('json');
  expect(languageIn('.clang-tidy', '')).toBe('settings');
});

test('code in Markdown has the colours of its language', () => {
  expect(painted('README.md', '# Shop\n\n```ts\nconst a = 1;\n```\n\nand `this`')).toEqual([
    'heading:# Shop',
    'comment:```ts',
    'keyword:const',
    'number:1',
    'comment:```',
    'string:`this`',
  ]);
});

test('a fence ends with its own mark, or never; what looks like one is text', () => {
  expect(painted('a.md', '~~~~sh\n# a\n~~~\n~~~~\n# b')).toEqual([
    'comment:~~~~sh',
    'comment:# a',
    'comment:~~~~',
    'heading:# b',
  ]);
  expect(painted('a.md', `\`\`\`ts\n${' '.repeat(300)}\nconst`)).toEqual([
    'comment:```ts',
    'keyword:const',
  ]);
});

test('typed into, a text is painted as if all of it were new, whatever was opened or closed', () => {
  const pieces = [
    '/*',
    '*/',
    '`',
    '"',
    "'",
    '\n',
    '\n\n',
    '```ts\n',
    '~~~\n',
    '#',
    '//',
    '<!--',
    '-->',
  ];
  const more = [...pieces, "'''", '"""', 'a', ' ', '\\', '{', ': ', `\n${'x'.repeat(2100)}`, '🚀'];
  let seed = 1;
  /** Always the same ones, in no order anybody would think of. */
  const some = (most: number): number => {
    seed = (seed * 48_271) % 2_147_483_647;
    return seed % most;
  };
  for (const name of ['a.ts', 'a.md', 'a.py', 'a.html', 'a.yml', 'a.sh', 'a.cpp', 'a.unknown']) {
    const language = languageIn(name, '');
    let text = Array.from({ length: 30 }, () => more[some(more.length)]).join('');
    let now = repaint(text, language);
    for (let n = 0; n < 150; n += 1) {
      const at = some(text.length + 1);
      const put = some(4) === 0 ? '' : more[some(more.length)];
      text = text.slice(0, at) + put + text.slice(at + some(some(3) === 0 ? 30 : 2));
      now = repaint(text, language, now);
      expect(now).toEqual(repaint(text, language));
    }
  }
});

test('a key press looks at no more than it has to', () => {
  const text = 'const a = 1;\n'.repeat(3000);
  const before = repaint(text, 'script');
  const now = repaint(`${text.slice(0, 13_000)}x${text.slice(13_000)}`, 'script', before);
  const others = now.lines.filter((line, n) => line !== before.lines[n]);
  expect(others).toEqual([
    [
      [undefined, 'xconst a = '],
      ['number', '1'],
      [undefined, ';'],
    ],
  ]);
  expect(repaint(text, 'script', before)).toBe(before);
  // In another language nothing of it is of use.
  expect(repaint(text, 'python', before).name).toBe('python');
});

test('a line made for a machine is left as it is', () => {
  expect(paint(`a = "${'b'.repeat(3000)}";`, 'script')[0]).toHaveLength(1);
});

test('a file is known by its name, else by what runs it, and a strange name is no trouble', () => {
  expect(kindOf('main.CPP').sign).toBe('C++');
  expect(kindOf('Dockerfile.dev').language).toBe('docker');
  expect(kindOf('compose.test.yml')).toEqual(kindOf('docker-compose.yaml'));
  expect(kindOf('.env.local').language).toBe('settings');
  expect(['constructor', '', '.', 'a.b.', '__proto__'].map((name) => kindOf(name))).toEqual(
    Array(5).fill(kindOf('unknown')),
  );
  expect(languageIn('deploy', '#!/usr/bin/env bash\n')).toBe('shell');
  expect(languageIn('run', '#!/usr/bin/python3.12 -u\n')).toBe('python');
  expect(languageIn('run', '#!/usr/bin/env -S A=1 bun run\n')).toBe('script');
  expect(languageIn('notes', 'plain')).toBeUndefined();
});

test('a folder tells what is somewhere in it: new only while all of it is', () => {
  const marks = marksOf([
    { path: '/w/a/new/one.ts', name: 'a/new/one.ts', state: 'new' },
    { path: '/w/a/new/two.ts', name: 'a/new/two.ts', state: 'new' },
    { path: '/w/a/old.ts', name: 'a/old.ts', state: 'gone' },
  ]);
  const of = (path: string) => marks.get(path);
  expect(of('/w/a/new/one.ts')).toEqual({ state: 'new' });
  expect(of('/w/a/old.ts')).toEqual({ state: 'gone' });
  expect(of('/w/a/new')).toMatchObject({ state: 'new', inside: 2 });
  expect(of('/w/a')).toMatchObject({ state: 'changed', inside: 3 });
  expect(of('/w')).toMatchObject({ state: 'changed', inside: 3 });
  // Told twice, by the folder and by the repository it is in.
  const twice = { path: '/w/a.ts', name: 'a.ts', state: 'new' } as const;
  expect(marksOf([twice, twice]).get('/w')?.inside).toBe(1);
});

test('what is gone has a row, and so has a changed file that a long list left out', () => {
  const marks = marksOf([
    { path: '/w/old/deep/a.ts', name: 'old/deep/a.ts', state: 'gone' },
    { path: '/w/b.ts', name: 'b.ts', state: 'gone' },
    { path: '/w/z.ts', name: 'z.ts', state: 'changed' },
    { path: '/wide/no.ts', name: '../wide/no.ts', state: 'new' },
  ]);
  const entries = ['.git', 'src', 'c.ts'].map(
    (name) => ({ name, kind: name === 'c.ts' ? 'file' : 'dir', size: 1 }) as const,
  );
  const rows = (dir: string, more = false) =>
    rowsOf(dir, { entries, more }, marks).map(
      ({ name, kind, isGone }) => `${kind} ${name}${isGone ? ' gone' : ''}`,
    );
  expect(rows('/w')).toEqual([
    'dir old gone',
    'dir src',
    'file b.ts gone',
    'file c.ts',
    'file z.ts',
  ]);
  // Of a list that is cut nobody knows whether the folder is only left out.
  expect(rows('/w', true)[0]).toBe('dir old');
  expect(rows('/')).toEqual(['dir src', 'dir w', 'dir wide', 'file c.ts']);
});
