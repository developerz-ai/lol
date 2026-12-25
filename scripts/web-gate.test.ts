import { afterAll, expect, test } from 'bun:test';
import { existsSync, mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { EXIT } from './lib/exit';
import { grade } from './web-gate';

const scratch = mkdtempSync(join(tmpdir(), 'lol-web-gate-'));
afterAll(() => rmSync(scratch, { recursive: true, force: true }));

const document = (ok: boolean): string =>
  JSON.stringify({ ok, command: 'verify', steps: [{ name: 'unit', ok, durationMs: 10 }] });

/** One run of a fake x verify: its exit code, what was asked, what was said, the document kept. */
async function graded(code: number, stdout: string, args: readonly string[] = []) {
  const out = join(scratch, `${crypto.randomUUID()}/part.json`);
  let asked: readonly string[] = [];
  let said = '';
  const verify = async (argv: readonly string[]) => {
    asked = argv;
    return { code, stdout };
  };
  const exit = await grade(verify, args, out, (text) => {
    said += text;
  });
  return { exit, asked, said, kept: existsSync(out) ? readFileSync(out, 'utf8') : undefined };
}

test('no document is red, whatever the exit code, and keeps none', async () => {
  const silent = await graded(0, 'x: hello\n');
  expect({ exit: silent.exit, kept: silent.kept }).toEqual({ exit: EXIT.red, kept: undefined });
  expect(silent.said).toContain('x: hello');
  expect((await graded(137, '')).exit).toBe(137);
});

test('red by the document or by the exit code is red, and its document is kept', async () => {
  const red = await graded(1, document(false));
  expect(red.exit).toBe(EXIT.red);
  expect(red.said).toContain('web: error: red: unit');
  expect(red.kept).toBe(`${document(false)}\n`);
  expect((await graded(0, document(false))).exit).toBe(EXIT.red);
  expect((await graded(3, document(true))).exit).toBe(3);
});

test('green: 0, asked for JSON', async () => {
  const green = await graded(0, document(true), ['--only', 'unit']);
  expect(green.exit).toBe(EXIT.ok);
  expect(green.asked).toEqual(['--only', 'unit', '--json']);
  expect(green.said).toBe('web: green: unit 0.0s\n');
});
