// What a tar says of its files beside them: for one of them or for all that come, and what takes it back.
import { expect, test } from '@ultimat3/testing';
import { bytesOf, type Packed, record, tarOf } from '../../../../../test/archive-file';
import { here } from '../zip';
import { FileTape, turns } from './tape';
import { readTar, recordsIn } from './tar';

/** For all that come. */
const all = (...said: readonly string[]): Packed => ({
  name: 'g',
  type: 'g',
  content: said.join(''),
});
/** For the next one. */
const one = (...said: readonly string[]): Packed => ({ ...all(...said), type: 'x' });
const none = (key: string): string => record(key, '');

/** Of each its name, where it leads or how large it is, and whether it can be opened; then the end. */
const seen = async (...files: readonly Packed[]): Promise<readonly unknown[]> => {
  const file = tarOf([...files, { name: 'last', content: 'end' }]);
  const { entries, end } = await readTar(new FileTape(here(file), file.length));
  return [...entries.map(({ name, to, size, at }) => [name, to ?? size, at !== undefined]), end];
};
const LAST = [['last', 3, true], 'all'];

for (const [key, file, said, own] of [
  ['linkpath', { name: 'a', type: '2', to: 'own' }, ['a', 'said', false], ['a', 'own', false]],
  ['path', { name: 'own' }, ['said', 0, true], ['own', 0, true]],
  ['GNU.sparse.name', { name: 'own' }, ['said', 0, false], ['own', 0, true]],
] as const) {
  test(`a ${key} without a value takes back the one before, and the head counts again`, async () => {
    const [says, takes] = [record(key, 'said'), none(key)];
    expect(await seen(all(says), file, all(takes), file)).toEqual([said, own, ...LAST]);
    // For one file: after it the one for all is there again.
    expect(await seen(all(says), one(takes), file, file, all(takes))).toEqual([own, said, ...LAST]);
    // In one breath the last one counts.
    expect(await seen(one(says, takes), file)).toEqual([own, ...LAST]);
    expect(await seen(one(takes, says), file)).toEqual([said, ...LAST]);
    expect(await seen(one(says), one(takes), file)).toEqual([own, ...LAST]);
  });
}

test('so does a size: with a wrong one the next head is passed over', async () => {
  const says = all(record('size', '512'));
  // Their heads say that there is nothing in them.
  const [large, empty] = [{ name: 'a', size: 0, content: 'z'.repeat(512) }, { name: 'b' }];
  const [a, b] = [
    ['a', 512, true],
    ['b', 0, true],
  ];
  expect(await seen(says, large, all(none('size')), empty)).toEqual([a, b, ...LAST]);
  // What is no number takes nothing back.
  expect(await seen(says, one(record('size', 'large')), large, all(none('size')))).toEqual([
    a,
    ...LAST,
  ]);
  expect(await seen(says, one(none('size')), empty, large, all(none('size')))).toEqual([
    b,
    a,
    ...LAST,
  ]);
});

test('and what is said of holes: there are some as long as anything is said of them', async () => {
  const keys = ['major', 'minor', 'realsize'].map((key) => `GNU.sparse.${key}`);
  const says = all(...keys.map((key) => record(key, '1000')));
  const [holes, whole] = [
    ['a', 1000, false],
    ['a', 0, true],
  ];
  const takes = all(...keys.map(none));
  expect(await seen(says, { name: 'a' }, takes, { name: 'a' })).toEqual([holes, whole, ...LAST]);
  const some = all(none('GNU.sparse.major'));
  expect(await seen(says, some, { name: 'a' }, takes, { name: 'a' })).toEqual([
    holes,
    whole,
    ...LAST,
  ]);
});

test("a long name in GNU's own way stands for that of the head, so it stays", async () => {
  const long = { name: '././@LongLink', type: 'L', content: 'a long one\0' };
  const takes = one(none('path'));
  for (const both of [
    [long, takes],
    [takes, long],
  ]) {
    expect(await seen(...both, { name: 'a' })).toEqual([['a long one', 0, true], ...LAST]);
  }
});

test('what is said of a file is read as far as it makes sense', async () => {
  const read = async (text: string) => [...(await recordsIn(bytesOf(text), turns()))];
  const some = record('path', 'größe\n= x') + record('comment', 'path=no') + record('size', '7');
  expect(await read(some)).toEqual([
    ['path', 'größe\n= x'],
    ['size', '7'],
  ]);
  for (const bad of [
    '',
    '0 path=b\n',
    '3 path=b\n',
    '-9 path=b\n',
    'x path=b\n',
    '123456789 path=b\n',
    '9999',
    '99 path=b\n',
    '10 paths=b\n',
    ' ',
  ]) {
    expect([bad, await read(bad)]).toEqual([bad, []]);
  }
  expect(await read(`${record('path', 'b')}1 size=1\n`)).toEqual([['path', 'b']]);
  // Of one head there can be megabytes, so the page has its turn between them.
  let asked = 0;
  await recordsIn(bytesOf('6 a=b\n'.repeat(50_000)), async () => {
    asked += 1;
  });
  expect(asked).toBeGreaterThan(9);
});
