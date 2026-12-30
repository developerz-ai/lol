import { expect, test } from '@ultimat3/testing';
import {
  drawing,
  glb,
  pdf,
  picture,
  wav,
  zip,
} from '../../../../../../packages/relay/dev/samples/make';
import { other } from './other';
import { sniff } from './sniff';
import { aStage } from './testing/file';
import { aPage } from './testing/page';

const text = (signs: string) => new TextEncoder().encode(signs);
const bytes = (signs: string) => Uint8Array.from(signs, (sign) => sign.charCodeAt(0));

test('a file is what its first bytes say', () => {
  expect(sniff(picture())).toEqual({ is: 'image', called: 'PNG', mime: 'image/png' });
  expect(sniff(pdf())).toEqual({ is: 'document', called: 'PDF' });
  expect(sniff(wav())).toMatchObject({ is: 'sound', called: 'WAV' });
  expect(sniff(zip({ a: 'b' }))).toEqual({ is: 'archive', called: 'ZIP' });
  expect(sniff(bytes('RIFF\x01\x02\x03\x04WEBPVP8 '))).toMatchObject({ called: 'WebP' });
  expect(sniff(bytes('\0\0\0\x20ftypavif'))).toMatchObject({ mime: 'image/avif' });
  expect(sniff(bytes('\0\0\0\x20ftypisom'))).toMatchObject({ is: 'video', called: 'MP4' });
  expect(sniff(bytes('\x7fELF\x02\x01'))).toMatchObject({ is: 'program' });
  expect(sniff(bytes('true\0\x0b\0\x80'))).toEqual({ is: 'font', called: 'TrueType' });
  expect(sniff(bytes('ttcf\0\x01\0\0'))).toMatchObject({ called: 'TrueType Collection' });
});

test('what has no sign is text or data, also when it was cut in the middle of a letter', () => {
  expect(sniff(new Uint8Array())).toEqual({ is: 'empty' });
  expect(sniff(drawing())).toEqual({ is: 'text' });
  expect(sniff(text('größe').subarray(0, 3))).toEqual({ is: 'text' });
  expect(sniff(bytes('a\xffb'))).toEqual({ is: 'data' });
  expect(sniff(bytes('a\0b'))).toEqual({ is: 'data' });
  expect(sniff(bytes('PN'))).toEqual({ is: 'text' });
  expect(sniff(text('true story'))).toEqual({ is: 'text' });
  // Parquet, with and without a password: as with every file that is no text there is a zero in it soon.
  for (const word of ['PARENT,quantity\n', 'PAR1,PAR2\n']) {
    expect(sniff(text(word))).toEqual({ is: 'text' });
    expect(sniff(text(`${word}\0`))).toEqual({ is: 'data', called: 'Parquet' });
  }
  expect(sniff(glb())).toEqual({ is: 'data' });
});

test('what nothing here draws is named, and an empty file is no riddle', async () => {
  using _ = aPage();
  const said = async (file: string | Uint8Array) => {
    const { stage, hooks, el } = aStage('/a', { '/a': file });
    (await other(stage, hooks)).dispose();
    return el.textContent;
  };
  expect(await said(zip({ a: 'b' }))).toStartWith('Archive, ZIP');
  expect(await said('')).toStartWith('Empty');
});
