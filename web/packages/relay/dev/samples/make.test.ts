import { expect, test } from 'bun:test';
import { MAX_FILE_BYTES } from '@web/protocol';
import { HOSTILE } from './hostile';
import { SAMPLES } from './make';

const bytes = async (name: string): Promise<Uint8Array> =>
  (await SAMPLES[`assets/${name}`]?.()) ?? new Uint8Array();
const text = async (name: string): Promise<string> =>
  Buffer.from(await bytes(name)).toString('latin1');

// By what a program that opens one looks at first.
test.each([
  ['hills.png', '\x89PNG\r\n\x1a\n'],
  ['orders.svg', '<svg '],
  ['mark.svg', '<svg '],
  ['guide.md', '---\n'],
  ['clip.webm', '\x1a\x45\xdf\xa3'],
  ['notes.wav', 'RIFF'],
  ['report.pdf', '%PDF-'],
  ['refunds.docx', 'PK\x03\x04'],
  ['ring.glb', 'glTF'],
  ['ring.gltf', '{'],
  ['scan.ply', 'ply\n'],
  ['orders.csv', 'order,day,city'],
  ['server.log', '2026-01-01T00:00:00.000Z INFO'],
  ['budget.xlsx', 'PK\x03\x04'],
  ['stock.ods', 'PK\x03\x04'],
  ['sales.parquet', 'PAR1'],
  ['training.ipynb', '{\n "cells": ['],
  ['app.sqlite', 'SQLite format 3\0'],
  ['app.sqlite-wal', '\x37\x7f\x06\x83'],
  ['release.tar.gz', '\x1f\x8b'],
  ['plugin.zip', 'PK\x03\x04'],
  ['brand.ttf', '\0\x01\0\0'],
])('%s is what its name says', async (name, begin) => {
  expect((await text(name)).trimStart().slice(0, begin.length)).toBe(begin);
});

test('each is the same every time, and small enough to be sent at once', async () => {
  for (const [name, make] of Object.entries({ ...SAMPLES, ...HOSTILE })) {
    const one = await make();
    expect([name, one.length > 0 && one.length < 4 * 1024 * 1024]).toEqual([name, true]);
    expect([name, Buffer.from(one).equals(await make())]).toEqual([name, true]);
  }
});

test('those that are text as well can be read as text: a server sends no more of one', async () => {
  for (const name of ['guide.md', 'orders.csv', 'training.ipynb']) {
    expect([name, (await bytes(name)).length < MAX_FILE_BYTES]).toEqual([name, true]);
  }
  // But for one, that there is something to see of that.
  expect((await bytes('server.log')).length).toBeGreaterThan(2 * MAX_FILE_BYTES);
});

test('a file in several parts has all of them: the Word file its text, the model its bytes', async () => {
  const word = await text('refunds.docx');
  for (const part of ['[Content_Types].xml', 'word/document.xml', 'word/numbering.xml']) {
    expect(word).toContain(part);
  }
  const { buffers } = JSON.parse(await text('ring.gltf')) as {
    buffers: { uri: string; byteLength: number }[];
  };
  const [part] = buffers;
  expect((await bytes(decodeURIComponent(part?.uri ?? ''))).length).toBe(part?.byteLength ?? -1);
});
