import { expect, test } from '@ultimat3/testing';
import { budget } from '../../../../../../../packages/relay/dev/samples/office';
import { stock } from '../../../../../../../packages/relay/dev/samples/open';
import { zip } from '../../../../../../../packages/relay/dev/samples/packed';
import { sales } from '../../../../../../../packages/relay/dev/samples/parquet';
import { toldIn } from '../errors';
import { aStage } from '../testing/file';
import { aPage } from '../testing/page';
import { table } from './table';

const SECTOR = 512;
/** A file of Office from before 2007 with these in it; its list stands in the sector after `before`. */
const old = (names: readonly string[], before = 1) => {
  const file = new Uint8Array(SECTOR * (before + 1 + Math.ceil(names.length / 4)));
  const data = new DataView(file.buffer);
  file.set([0xd0, 0xcf, 0x11, 0xe0, 0xa1, 0xb1, 0x1a, 0xe1]);
  data.setUint32(48, before, true);
  for (const [nth, name] of names.entries()) {
    const at = SECTOR * (before + 1) + nth * 128;
    for (let sign = 0; sign < name.length; sign += 1) {
      data.setUint16(at + sign * 2, name.charCodeAt(sign), true);
    }
  }
  return file;
};

const why = async (file: Uint8Array): Promise<string | undefined> => {
  using _ = aPage();
  const { stage, hooks } = aStage('/a.xlsx', { '/a.xlsx': file });
  return table(stage, hooks).then(
    () => undefined,
    (error) => toldIn(error).reason,
  );
};
const drawn = async (name: string, file: string | Uint8Array): Promise<string> => {
  using _ = aPage();
  const { stage, hooks, el } = aStage(name, { [name]: file });
  const shown = await table(stage, hooks);
  const words = el.textContent;
  shown.dispose();
  return words;
};

test('an Excel file from before 2007 is said to be one, whatever its name is', async () => {
  expect(await why(old(['Root Entry', 'Workbook']))).toBe('oldExcel');
  // Cut in its head, and one whose list is said to stand behind its end.
  expect(await why(old(['Root Entry']).subarray(0, 40))).toBe('oldExcel');
  const file = old(['Root Entry', 'EncryptedPackage']);
  new DataView(file.buffer).setUint32(48, 0xffffffff - 1, true);
  expect(await why(file)).toBe('oldExcel');
});

test('one with a password is a new one that is locked into an old one', async () => {
  const names = ['Root Entry', '\x06DataSpaces', 'Version', 'DataSpaceMap', 'EncryptionInfo'];
  expect(await why(old([...names, 'EncryptedPackage']))).toBe('locked');
  // Behind the first bytes of the file, which are read before anybody knows what it is.
  expect(await why(old([...names, 'EncryptedPackage'], 200))).toBe('locked');
  // As the last of the 32 names that are looked at.
  const many = Array.from({ length: 31 }, () => 'Version');
  expect(await why(old([...many, 'EncryptedPackage']))).toBe('locked');
});

test('what is neither text nor Excel is no table', async () => {
  expect(await why(Uint8Array.from([0x89, 0x50, 0x4e, 0x47, 0, 0, 0, 13]))).toBe('broken');
});

test('a table as text is one under any name, also when it begins like a picture', async () => {
  for (const name of ['/a.csv', '/a.xlsx']) {
    const words = await drawn(name, 'BMI;age\n21,5;33\n24,5;44\n');
    for (const word of ['BMI', 'age', '21,5', '44']) expect(words).toContain(word);
  }
  for (const word of ['PARENT', 'PARENT\xc9', 'PAR1']) {
    const file = Uint8Array.from(`${word},quantity\nBolt,3\n`, (sign) => sign.charCodeAt(0));
    expect(await drawn('/a.csv', file)).toContain('Bolt');
  }
  const utf16 = Buffer.from('\ufeffwho\tsize\nAnna\t33\nBerta\t44\n', 'utf16le');
  expect(await drawn('/a.csv', utf16)).toContain('Berta');
  expect(await drawn('/a.csv', Uint8Array.from([0x47, 0x72, 0xf6, 0xdf, 0x65]))).toContain('Größe');
});

test('and so is one of LibreOffice, also when it is locked and none of its sheets has a name', async () => {
  for (const name of ['/a.ods', '/a.xlsx']) expect(await drawn(name, stock())).toContain('Shelves');
  const locked = {
    'META-INF/manifest.xml': '<manifest><file-entry><encryption-data/></file-entry></manifest>',
    'encrypted-package': 'x',
  };
  expect(await why(zip(locked))).toBe('locked');
});

test('a workbook is one of Excel by what stands in every one, whatever its parts are called', async () => {
  const kinds = 'http://schemas.openxmlformats.org/officeDocument/2006/relationships';
  const to = (kind: string, target: string) =>
    `<Relationships><Relationship Id="a" Type="${kinds}/${kind}" Target="${target}"/></Relationships>`;
  const parts = {
    'xl/workbook.xml': '<workbook><sheets><sheet name="Wares" r:id="a"/></sheets></workbook>',
    'xl/_rels/workbook.xml.rels': to('worksheet', '/content.xml'),
    'content.xml': '<worksheet><sheetData><row><c><v>42</v></c></row></sheetData></worksheet>',
  };
  for (const name of ['_rels/.rels', '_rels\\.rels']) {
    const file = zip({ [name]: to('officeDocument', 'xl/workbook.xml'), ...parts });
    expect([name, (await drawn('/a.xlsx', file)).includes('42')]).toEqual([name, true]);
  }
});

test('a Parquet file is one under any name, and one with a password is said to be one', async () => {
  for (const name of ['/a.parquet', '/a.csv'])
    expect(await drawn(name, sales())).toContain('Columns');
  const locked = sales();
  for (const at of [0, locked.length - 4]) locked.set(new TextEncoder().encode('PARE'), at);
  expect(await why(locked)).toBe('locked');
});

test('an Excel file is one under any name, and shows the names of its sheets', async () => {
  for (const name of ['/a.xlsx', '/a.csv']) {
    expect(await drawn(name, budget())).toContain('Budget 2026');
  }
});
