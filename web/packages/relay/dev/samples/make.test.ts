import { expect, test } from 'bun:test';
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
])('%s is what its name says', async (name, begin) => {
  expect((await text(name)).trimStart().slice(0, begin.length)).toBe(begin);
});

test('each is the same every time, and small enough to be sent at once', async () => {
  for (const name of Object.keys(SAMPLES).map((each) => each.replace('assets/', ''))) {
    const one = await bytes(name);
    expect([name, one.length > 0 && one.length < 4 * 1024 * 1024]).toEqual([name, true]);
    expect([name, Buffer.from(one).equals(await bytes(name))]).toEqual([name, true]);
  }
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
