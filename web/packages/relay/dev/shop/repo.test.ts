// The scripted repository answers as a real one would, so that whatever the page has can be tried.
import { expect, test } from 'bun:test';
import { problemIn } from '../../src/problem';
import { type ScriptedFiles, scriptedFiles } from '../files';

const ROOT = '/home/me/workspace/acme/shop';
const scripted = (): ScriptedFiles => scriptedFiles(() => {}, '/home/me');
const code = (work: Promise<unknown>): Promise<string | undefined> =>
  work.then(
    () => 'it worked',
    (thrown: unknown) => problemIn(thrown)?.code,
  );
const saysOf = async (files: ScriptedFiles): Promise<readonly string[]> =>
  (await files.changed(`${ROOT}/src`)).files.map(
    ({ name, state, was, added, removed }) =>
      `${state} ${was === undefined ? '' : `${was} > `}${name} +${added} -${removed}`,
  );

test('what an agent has left: nine files in several folders, on a branch with a pull request', async () => {
  const files = scripted();
  expect(await saysOf(files)).toEqual([
    'gone src/legacy/credit.ts +0 -5',
    'changed src/orders/edit.ts +3 -4',
    'changed src/orders/policy.ts +11 -12',
    'changed src/orders/return-window.ts > src/orders/window.ts +4 -1',
    'changed src/refund.ts +3 -5',
    'changed tests/refund.test.ts +7 -0',
    'new db/migrations/0004_reasons.sql +3 -0',
    'new src/change.ts +4 -0',
    'new src/orders/reasons.ts +8 -0',
  ]);
  const { repo, files: changed } = await files.changed(ROOT);
  expect(repo).toMatchObject({ root: ROOT, branch: 'feat/refund-reasons', ahead: 2, behind: 0 });
  expect(changed.every(({ at, state }) => (at === undefined) === (state === 'gone'))).toBe(true);
  const { text } = await files.read(`${ROOT}/src/orders/policy.ts`);
  expect(text.split('\n').length).toBeGreaterThan(150);
  expect(await code(files.pr(`${ROOT}/src`, 'main'))).toBe('changed');
  expect(await files.pr(`${ROOT}/src`, 'feat/refund-reasons')).toMatchObject({
    ...{ number: 45, state: 'open', checks: 'running' },
    url: 'https://github.com/acme/shop/pull/45',
  });
});

test('all that can be done to a file changes what git says of it', async () => {
  const files = scripted();
  const start = await saysOf(files);
  await files.make(`${ROOT}/src/new/deep.ts`, 'file');
  await files.make(`${ROOT}/plans`, 'dir');
  expect((await files.list(ROOT)).entries.map(({ name }) => name)).toContain('plans');
  expect((await saysOf(files)).at(-1)).toBe('new src/orders/reasons.ts +8 -0');
  expect(await saysOf(files)).toContain('new src/new/deep.ts +0 -0');
  await files.move(`${ROOT}/src/new`, `${ROOT}/plans/new`);
  expect((await files.names(`${ROOT}/plans`)).names).toEqual(['new/deep.ts']);
  await files.delete(`${ROOT}/plans`, 'dir');
  expect(await saysOf(files)).toEqual(start);
  await files.delete(`${ROOT}/README.md`, 'file');
  expect(await saysOf(files)).toContain('gone README.md +0 -3');
  await files.restore(`${ROOT}/README.md`, null);
  await files.restore(`${ROOT}/src/legacy/credit.ts`, null);
  expect(await saysOf(files)).toEqual(start.filter((one) => !one.includes('credit')));
  expect((await files.before(`${ROOT}/src/refund.ts`)).text).toContain('let sum = 0');
  expect((await files.before(`${ROOT}/src/change.ts`)).text).toBeNull();
  // Of a renamed one it is asked by the name it had, as the page does: by the other a server has none,
  // and a page that asks so has to find out here.
  const was = await files.before(`${ROOT}/src/orders/return-window.ts`);
  expect(was.text).not.toBe((await files.read(`${ROOT}/src/orders/window.ts`)).text);
  expect(was.text?.split('\n').length).toBeGreaterThan(5);
  expect((await files.before(`${ROOT}/src/orders/window.ts`)).text).toBeNull();
  // Moved by hand it is gone and new, as for a git that nobody has told.
  await files.move(`${ROOT}/src/orders/window.ts`, `${ROOT}/src/window.ts`);
  expect(await saysOf(files)).toContain('gone src/orders/return-window.ts +0 -9');
});

test('a folder that holds an empty one alone is one, and a file that is brought has its own bytes', async () => {
  const files = scripted();
  await files.make(`${ROOT}/tmp/inner`, 'dir');
  expect((await files.list(`${ROOT}/tmp`)).entries.map(({ name }) => name)).toEqual(['inner']);
  const put = (text: string, seen?: string) =>
    files.put(`${ROOT}/tmp/inner/a.txt`, new Blob([text]).stream(), text.length, seen);
  const seen = async () =>
    (await files.bytes(`${ROOT}/tmp/inner/a.txt`, { at: 0, length: 0 })).stamp;
  await put('one');
  expect(await code(put('two'))).toBe('exists');
  const was = await seen();
  await put('three', was);
  expect((await files.read(`${ROOT}/tmp/inner/a.txt`)).text).toBe('three');
  expect(await code(put('four', was))).toBe('changed');
  expect(await code(files.put(`${ROOT}/src`, new Blob(['x']).stream(), 1, was))).toBe('exists');
});

test('it refuses what a server would, and nothing goes', async () => {
  const files = scripted();
  const [src, readme] = [`${ROOT}/src`, `${ROOT}/README.md`];
  expect(await code(files.make(readme, 'dir'))).toBe('exists');
  expect(await code(files.make(`${readme}/a`, 'file'))).toBe('exists');
  expect(await code(files.make(src, 'file'))).toBe('exists');
  expect(await code(files.move(readme, `${src}/refund.ts`))).toBe('exists');
  expect(await code(files.move(src, `${src}/in/it`))).toBe('not_allowed');
  expect(await code(files.move(`${ROOT}/none`, `${ROOT}/some`))).toBe('not_found');
  for (const path of [ROOT, '/', '/home', '/home/me', '/home/me/workspace'])
    expect(await code(files.delete(path, 'dir'))).toBe('not_allowed');
  expect(await code(files.delete(`${ROOT}/none`, 'file'))).toBe('not_found');
  expect(await code(files.restore(`${src}/change.ts`, null))).toBe('not_found');
  expect(await code(files.before(`${ROOT}/assets/hills.png`))).toBe('not_text');
  expect(await code(files.list(`${ROOT}/none`))).toBe('not_found');
  expect((await files.names(ROOT)).names).toContain('src/refund.ts');
});

test('only what somebody has seen goes', async () => {
  const files = scripted();
  const path = `${ROOT}/src/refund.ts`;
  const start = await saysOf(files);
  const { stamp } = await files.read(path);
  const at = (await files.changed(ROOT)).files.find((file) => file.path === path)?.at ?? 0;
  for (const wrong of [null, at + 1, '0'.repeat(64)]) {
    expect(await code(files.restore(path, wrong))).toBe('changed');
  }
  expect(await code(files.restore(`${ROOT}/src/legacy/credit.ts`, at))).toBe('changed');
  expect(await code(files.delete(path, 'dir'))).toBe('changed');
  expect(await code(files.delete(path, 'file', at + 1))).toBe('changed');
  expect(await code(files.delete(`${ROOT}/src`, 'file'))).toBe('changed');
  expect(await saysOf(files)).toEqual(start);
  await files.restore(path, stamp);
  const policy = (await files.changed(ROOT)).files.find(({ name }) => name.endsWith('policy.ts'));
  await files.restore(policy?.path ?? '', policy?.at ?? null);
  expect((await saysOf(files)).length).toBe(start.length - 2);
  const made = (await files.changed(ROOT)).files.find(({ name }) => name === 'src/change.ts');
  await files.delete(made?.path ?? '', 'file', made?.at);
  expect((await saysOf(files)).length).toBe(start.length - 3);
});

test('its texts can be searched', async () => {
  const files = scripted();
  const { lines, more } = await files.search(ROOT, { text: 'customer' });
  expect(more).toBe(false);
  expect(new Set(lines.map(({ name }) => name))).toContain('src/orders/policy.ts');
  for (const { text, at } of lines)
    expect(at.map(([from, to]) => text.slice(from, to).toLowerCase())).toContain('customer');
  const tax = { name: 'receipt.tsx', line: 3, text: 'const TAX = 0.19;', at: [[6, 9]] };
  expect((await files.search(`${ROOT}/src`, { text: 'TAX =', isCase: true })).lines).toEqual([
    { ...tax, at: [[6, 11]] },
  ]);
  const word = { text: '\\bT[A-Z]X\\b = ', isPattern: true, isCase: true };
  expect((await files.search(`${ROOT}/src`, word)).lines).toMatchObject([{ line: 3 }]);
  expect(await code(files.search(ROOT, { text: '(', isPattern: true }))).toBe('invalid');
});

test('an agent goes on with it, and what somebody typed stays', async () => {
  const waiting: (() => void)[] = [];
  const files = scriptedFiles(
    () => {},
    '/home/me',
    (_, act) => waiting.push(act),
  );
  const start = await saysOf(files);
  const path = `${ROOT}/src/orders/reasons.ts`;
  const { text, stamp } = await files.read(path);
  await files.write(path, `${text}// mine\n`, stamp);
  expect(waiting).toHaveLength(1);
  const seen = new Set<string>();
  for (let turn = 0; turn < 24; turn += 1) {
    waiting.shift()?.();
    for (const { path: one, at } of (await files.changed(ROOT)).files)
      if (at) seen.add((await files.read(one)).text);
  }
  expect(waiting).toHaveLength(1);
  expect(seen.size).toBeGreaterThan(20);
  expect((await files.read(path)).text).toEndWith('// mine\n');
  expect(await saysOf(files)).toHaveLength(start.length);
  // One that is gone is not written again.
  await files.delete(path, 'file');
  for (let turn = 0; turn < 3; turn += 1) waiting.shift()?.();
  expect(await code(files.read(path))).toBe('not_found');
});
