import { expect, test } from 'bun:test';
import { afterMark, BOOT, MARK, ptyCommand, quote, scriptBytes } from './command';

const run = async (command: string[], input = ''): Promise<string> => {
  const child = Bun.spawn(command, { stdin: Buffer.from(input), stderr: 'inherit' });
  return new Response(child.stdout).text();
};

const nasty = [
  `'; touch /tmp/owned; '`,
  '$(id) `id` $HOME \\ \\\\ "x"',
  'two\nlines\tand a tab',
  '--flag',
  '',
  'ünï 🚀',
  '!! *?[a-z] ~ # & | ;',
];

test('a NUL cannot be quoted, so it is refused', () => {
  expect(() => quote('a\0b')).toThrow('NUL');
});

test('arguments arrive as they are, whatever they contain', async () => {
  const script = `printf '%s\\0' "$@"`;
  const out = await run(['sh', '-c', BOOT], scriptBytes(script, nasty));
  expect(out).toBe(`${MARK}${nasty.map((word) => `${word}\0`).join('')}`);
});

test('what follows the script is its input', async () => {
  const out = await run(['bash', '-c', BOOT], `${scriptBytes('cat')}some\0bytes`);
  expect(out).toBe(`${MARK}some\0bytes`);
});

test('a terminal command carries its script and arguments in one line', async () => {
  const out = await run(['sh', '-c', ptyCommand(`printf '%s|' "$@"`, nasty)]);
  expect(out).toBe(nasty.map((word) => `${word}|`).join(''));
});

test('nothing before the mark gets through, wherever the chunks end', () => {
  const whole = Buffer.from(`Welcome!\n\u0002lo${MARK}the answer`);
  for (let cut = 0; cut <= whole.length; cut += 1) {
    const got: Buffer[] = [];
    const feed = afterMark((bytes) => got.push(bytes));
    feed(whole.subarray(0, cut));
    feed(whole.subarray(cut));
    expect(Buffer.concat(got).toString()).toBe('the answer');
  }
});
