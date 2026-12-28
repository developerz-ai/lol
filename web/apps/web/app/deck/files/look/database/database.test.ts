import { expect, test } from '@ultimat3/testing';
import { FILE, made } from '../../../../../test/database-file';
import { aStage } from '../testing/file';
import { aPage } from '../testing/page';
import { database } from './database';

const shown = async (bytes: Uint8Array) => {
  using _ = aPage();
  const { stage, hooks, el } = aStage(FILE, { [FILE]: bytes });
  const viewer = await database(stage, hooks);
  const text = el.textContent;
  viewer.dispose();
  return text;
};

test('a file that is called a database and is none says what it is', async () => {
  expect(
    await shown(Uint8Array.from('SQLite 2.1 database', (sign) => sign.charCodeAt(0))),
  ).toStartWith('Text');
});

test('one without a table says so', async () => {
  expect(await shown(made('CREATE TABLE t (a)', 'DROP TABLE t'))).toBe('There is no table in it.');
  const views = await shown(made('CREATE VIEW v AS SELECT 1'));
  expect(views).toContain('Not shown here: 1 view.');
});

test('the rows of its first table are drawn', async () => {
  const text = await shown(made('CREATE TABLE t (name)', "INSERT INTO t VALUES ('here')"));
  expect(text).toContain('name');
  expect(text).toContain('here');
});
