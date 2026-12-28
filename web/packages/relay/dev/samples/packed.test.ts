import { expect, test } from 'bun:test';
import { release } from './packed';

test('a release has its folders, a name that is too long for its head, and a link', async () => {
  const files = await new Bun.Archive(release()).files();
  const names = [...files.keys()];
  expect(names).toContain('shop-1.4.0/docs/guide/refunds.md');
  expect(names.some((name) => name.length > 100 && name.endsWith('at-first.md'))).toBe(true);
  const picture = await files.get('shop-1.4.0/assets/hills.png')?.bytes();
  expect(Buffer.from(picture ?? []).toString('latin1', 1, 4)).toBe('PNG');
  expect(await files.get('shop-1.4.0/bin/deploy')?.text()).toStartWith('#!/usr/bin/env bash');

  const bytes = Bun.gunzipSync(release());
  const heads: string[] = [];
  for (let at = 0; bytes[at] !== 0; ) {
    const head = bytes.subarray(at, at + 512);
    const field = (from: number, length: number): string =>
      Buffer.from(head.subarray(from, from + length))
        .toString('latin1')
        .split('\0')[0] ?? '';
    // Its sum counts itself as eight blanks.
    const sum = head.reduce((all, byte, nth) => all + (nth >= 148 && nth < 156 ? 32 : byte), 0);
    expect([field(0, 100), Number.parseInt(field(148, 8), 8)]).toEqual([field(0, 100), sum]);
    heads.push(field(156, 1) + field(157, 100));
    at += 512 + Math.ceil(Number.parseInt(field(124, 12), 8) / 512) * 512;
  }
  expect(heads).toEqual([
    'g',
    '5',
    '0',
    '5',
    '0',
    '5',
    '0',
    '5',
    '5',
    '0',
    'x',
    '0',
    '2bin/deploy',
  ]);
});
