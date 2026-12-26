import { expect, test } from 'bun:test';
import { find, type Target } from './find';

const target = (name: string, more = '', on = '', kind: Target['kind'] = 'session'): Target => ({
  id: name,
  kind,
  name,
  more,
  on,
  run: () => undefined,
});
const names = (targets: readonly Target[]): readonly string[] => targets.map((one) => one.name);

test('every word has to fit; what fits nothing finds nothing', () => {
  const all = [target('acme/shop', 'refunds'), target('acme/api', 'rate limits')];
  expect(find(all, 'zebra')).toEqual([]);
  expect(find(all, 'acme zebra')).toEqual([]);
  expect(names(find(all, '  RATE acme '))).toEqual(['acme/api']);
});

test('a name counts more than a goal, its start and the start of a word most', () => {
  const all = [
    target('other', 'about the shop'),
    target('workshop'),
    target('acme/shop'),
    target('shop-admin'),
    target('on box', '', 'shop'),
  ];
  expect(names(find(all, 'shop'))).toEqual([
    'shop-admin',
    'acme/shop',
    'workshop',
    'other',
    'on box',
  ]);
});

test('accents do not matter, and equals keep the order they came in', () => {
  expect(names(find([target('Café'), target('cafe')], 'cafe'))).toEqual(['Café', 'cafe']);
});

test('before anything is typed what could be started is left out, and it is never endless', () => {
  const folders = [target('acme/docs', '', '', 'start')];
  expect(find(folders, '')).toEqual([]);
  expect(find(folders, 'docs')).toHaveLength(1);
  const many = Array.from({ length: 90 }, (_, at) => target(`task ${at}`));
  expect(find(many, '')).toHaveLength(40);
  expect(find(many, 'task')).toHaveLength(40);
});
