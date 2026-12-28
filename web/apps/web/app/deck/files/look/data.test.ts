import { expect, test } from '@ultimat3/testing';
import { dataIn, dataType, isPicture } from './data';

const bytes = (address: string): readonly number[] => [...dataIn(address)];

test('an address that is itself the file holds any byte, as letters or as base64', () => {
  expect(bytes('data:image/png;base64,/wA%3D')).toEqual([255, 0]);
  expect(bytes('data:application/octet-stream,%FF%00a%20b')).toEqual([255, 0, 97, 32, 98]);
  expect(bytes('data:,é%C3%A9')).toEqual([195, 169, 195, 169]);
  // A sign that is no byte stands for itself.
  expect(bytes('data:text/plain;charset=utf-8,5% ')).toEqual([53, 37, 32]);
  expect(() => dataIn('data:;base64,%')).toThrow();
});

test('its kind is what a browser reads, which drops tabs and line ends', () => {
  const kinds: Readonly<Record<string, string | undefined>> = {
    'data:image/png;base64,AA': 'image/png',
    ' DATA:Image/PNG ;x=y,AA': 'image/png',
    'da\tta:image/s\nvg\r+xml,<svg/>': 'image/svg+xml',
    'data:,x': '',
    // Not one without data, and no other address.
    'data:image/png': undefined,
    'data.bin,x': undefined,
    'https://example.com/data:image/png,x': undefined,
  };
  for (const [address, kind] of Object.entries(kinds)) {
    expect([address, dataType(address)]).toEqual([address, kind]);
  }
  const all = ['data:image/jpg,x', 'data:image/svg\t+xml,x', 'data:text/html,x', 'a.png'];
  expect(all.map(isPicture)).toEqual([true, false, false, false]);
  // The same for what it holds, up to the mark of a place in it.
  expect(bytes('data:;bas\te64,QU\nI=')).toEqual([65, 66]);
  expect(bytes('data:,a\tb#c')).toEqual([97, 98]);
});
