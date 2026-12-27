// Colours of a text: they may be wrong now and then, the text never.
import { expect, test } from 'bun:test';
import { Glob } from 'bun';
import { kindOf, languageIn } from './kinds';
import { marksOf } from './marks';
import { paint } from './paint';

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

test('a file at its largest is painted before anybody notices, whatever is in it', () => {
  for (const piece of ['"', "'", '`', '/*', '<', '<!--', '#', '$(', 'r"', '[', '"""', 'a.', '- '])
    for (const name of ['a.ts', 'a.html', 'a.yml', 'a.py', 'a.rs', 'a.md', 'a.cpp', 'a.sh']) {
      const text = piece.repeat(64 * 1024);
      const from = performance.now();
      paint(text, kindOf(name).language);
      expect([name, piece, performance.now() - from < 1000]).toEqual([name, piece, true]);
    }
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
  expect(Object.fromEntries(marks)).toEqual({
    '/w/a/new/one.ts': { state: 'new' },
    '/w/a/new/two.ts': { state: 'new' },
    '/w/a/old.ts': { state: 'gone' },
    '/w/a/new': { state: 'new', inside: 2 },
    '/w/a': { state: 'changed', inside: 3 },
    '/w': { state: 'changed', inside: 3 },
  });
});
