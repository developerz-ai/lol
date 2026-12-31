// The lines that have a text, on a real server: with ripgrep, and with grep where that is not there.
import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import { type FoundLine, MOST_LINES } from '@web/protocol';
import { problemIn } from '../problem';
import { filesOf } from './files';
import { readRows, type Wanted } from './find';
import { code, startFiles } from './testing/files';
import { closeLeft } from './testing/sshd';

setDefaultTimeout(120_000);
afterAll(closeLeft);

const REPO = `
  git -c init.defaultBranch=main init -q shop && mkdir -p shop/src/deep shop/dist shop/.github && cd shop
  printf 'dist\\n' >.gitignore && printf 'Refund\\n' >dist/out.js
  printf 'one\\nüü refund, Refunds\\n' >src/b.ts && printf 'refund\\r\\n' >.github/ci.yml
  printf 'const a = (refund);\\n' >src/deep/a.ts && git add . && printf 'the refund_id\\n' >new.md
`;

type At = Awaited<ReturnType<typeof startFiles>>;
type Way = readonly [name: string, start: (setup: string) => Promise<At>];

/** Both ways have to answer the same. */
const WAYS: readonly Way[] = [
  [
    'rg',
    async (setup) => {
      const at = await startFiles(setup);
      // Without it grep would answer, and this would only be the other way once more.
      if (!(await at.sshd.shell('command -v rg || true')).trim())
        throw new TypeError('these tests need ripgrep: apt install ripgrep, brew install ripgrep');
      return at;
    },
  ],
  [
    'grep',
    async (setup) => {
      const at = await startFiles(setup);
      // As one from before 2020, which does not know what it is asked for.
      await at.sshd.write(
        'bin/rg',
        `#!/bin/sh\necho "error: Found argument '--max-columns-preview' which wasn't expected" >&2\nexit 2\n`,
        0o755,
      );
      return at;
    },
  ],
];

const said = ({ name, line, text, at }: FoundLine): string =>
  `${name}:${line} ${at.map(([from, to]) => text.slice(from, to)).join('|')}`;

test.each(WAYS)('%s: a text in the files that git has or would take, by name', async (_, start) => {
  await using at = await start(REPO);
  const search = async (wanted: Wanted, dir = 'shop') => {
    const { lines, more } = await at.files.search(`${at.home}/${dir}`, wanted);
    expect(more).toBe(false);
    return lines.map(said);
  };
  expect(await search({ text: 'refund' })).toEqual([
    '.github/ci.yml:1 refund',
    'new.md:1 refund',
    'src/b.ts:2 refund|Refund',
    'src/deep/a.ts:1 refund',
  ]);
  expect(await search({ text: 'Refund', isCase: true })).toEqual(['src/b.ts:2 Refund']);
  expect(await search({ text: 'refund', isWord: true })).toEqual([
    '.github/ci.yml:1 refund',
    'src/b.ts:2 refund',
    'src/deep/a.ts:1 refund',
  ]);
  // Nothing in it is a sign, and nothing in it is a flag.
  expect(await search({ text: '(refund)', isWord: true })).toEqual(['src/deep/a.ts:1 (refund)']);
  expect(await search({ text: 're.und' })).toEqual([]);
  expect(await search({ text: '-n' })).toEqual([]);
  expect(await search({ text: 'ÜÜ' }, 'shop/src')).toEqual(['b.ts:2 üü']);
  expect(await search({ text: 'refund' }, 'shop/src/deep')).toEqual(['a.ts:1 refund']);
  // What git ignores, where somebody has gone to look at it.
  expect(await search({ text: 'refund' }, 'shop/dist')).toEqual(['out.js:1 Refund']);
  expect(await code(at.files.search(`${at.home}/none`, { text: 'x' }))).toBe('not_found');
});

test.each(WAYS)('%s: a pattern, and one that is none is told why', async (way, start) => {
  await using at = await start(REPO);
  const search = (text: string, more: Omit<Wanted, 'text'> = {}) =>
    at.files.search(`${at.home}/shop`, { text, isPattern: true, ...more });
  const names = async (...args: Parameters<typeof search>) =>
    (await search(...args)).lines.map(({ name }) => name);
  expect(await names('^(re|x)fund')).toEqual(['.github/ci.yml']);
  // The end of a line is before a carriage return, but not for grep.
  expect(await names('^refund$')).toEqual(way === 'rg' ? ['.github/ci.yml'] : []);
  expect(await names('re?fund|on[a-e]')).toEqual([
    ...['.github/ci.yml', 'new.md', 'src/b.ts', 'src/b.ts', 'src/deep/a.ts'],
  ]);
  expect(await names('const|th\\w', { isWord: true })).toEqual(['new.md', 'src/deep/a.ts']);
  const { lines } = await search('o?ne|refund[,s]', { isCase: true });
  expect(lines.map(({ text }) => text)).toEqual(['one', 'üü refund, Refunds']);
  // grep only says that there is one.
  expect(lines.map(({ at: places }) => places)).toEqual(
    way === 'rg' ? [[[0, 3]], [[3, 10]]] : [[], []],
  );
  const problem = await search('(refund').then(() => null, problemIn);
  expect(problem?.code).toBe('invalid');
  expect(problem?.message).toMatch(
    /^This is no pattern: [\w ]*(unclosed group|parenthesis)[\w ]*\.$/,
  );
});

test.each(WAYS)(
  '%s: a long line is cut around the first find, in whole letters',
  async (_, start) => {
    await using at =
      await start(`mkdir w && cd w && long() { head -c "$2" /dev/zero | tr '\\0' "$1"; }
    { long x 200000; printf 'ü🚀é%.0s' {1..40}; printf 'needle'; printf '🚀é%.0s' {1..200}; long y 90000; echo ' needle'; } >a.min.js
    { printf 'a needle, '; long z 700; echo; } >b.css && printf 'needle needle\\n' >c`);
    const { lines } = await at.files.search(`${at.home}/w`, { text: 'needle' });
    expect(lines.map(said)).toEqual(['a.min.js:1 needle', 'b.css:1 needle', 'c:1 needle|needle']);
    const [a, b, c] = lines.map(({ text }) => text);
    expect([...(a ?? '')].length).toBeLessThan(320);
    expect(a).toMatch(/[ü🚀é]{20,}needle[🚀é]{40,}…?$/u);
    expect(a).not.toContain('\ufffd');
    expect(b?.length).toBeLessThan(420);
    expect(b).toStartWith('a needle, zzz');
    expect(c).toBe('needle needle');
  },
);

test.each(WAYS)(
  '%s: what is no text is left out, and no name moves another one',
  async (way, start) => {
    const odd = ["it's", 'new\nline', ' a ', '-n', '-', 'x:3:', '*', '$(touch ran)'];
    await using at = await start(`mkdir w && cd w
    printf 'needle\\0' >binary && printf 'needle\\n' >pic && head -c 300000 /dev/zero | tr '\\0' '\\n' >>pic && printf '\\0needle\\n' >>pic
    printf 'needle caf\\351\\n' >zlatin && mkdir -p node_modules/x && echo needle >node_modules/x/i.js && ln -s /dev/zero zero`);
    for (const name of odd) await at.sshd.write(`w/${name}`, 'needle\n');
    const { lines } = await at.files.search(`${at.home}/w`, { text: 'needle' });
    const names = lines.map(({ name }) => name);
    // grep has told of the first line when it comes to the end, where that is no text.
    const all = [...odd, 'zlatin', ...(way === 'rg' ? [] : ['pic'])];
    expect(names).toEqual(all.sort());
    expect(lines.every(({ text }) => text.startsWith('needle'))).toBe(true);
  },
);

test.each(WAYS)('%s: of too many the first are told, and that there are more', async (_, start) => {
  await using at = await start(
    `mkdir w && cd w && for n in 1 2 3; do seq -f 'needle %g' 600 >$n; done`,
  );
  const { lines, more } = await at.files.search(`${at.home}/w`, { text: 'needle' });
  expect([lines.length, more]).toEqual([MOST_LINES, true]);
  expect(lines.at(-1)).toMatchObject({ name: '2', line: 400 });
  expect((await at.files.search(`${at.home}/w`, { text: 'needle 6' })).lines).toHaveLength(36);
});

test('what was not finished is not told as all there is', async () => {
  const run = async (out: string) =>
    filesOf({ run: async () => ({ code: 0, out, err: '' }) }).search('/w', { text: 'a' });
  const found = (name: string) => `./${name}\0${1}:a\n`;
  const lines = [{ name: 'x', line: 1, text: 'a', at: [[0, 1] as const] }];
  expect(await run(`${found('x')}./y\0${1}:ha`)).toEqual({ lines, more: false });
  // Time was up in the middle of a line.
  expect(await run(`${found('x')}./y\0${1}:ha\0/`)).toEqual({ lines, more: true });
  expect(await run('')).toEqual({ lines: [], more: false });
  // As ripgrep said it before 2021.
  const old = 'Binary file ./y matches (found "\\u{0}" byte around offset 4)\n';
  const out = found('x') + old + found('y') + old;
  expect(readRows(out, { text: 'a' })).toEqual({ lines, more: false });
});
