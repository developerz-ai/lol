import { expect, test } from '@ultimat3/testing';
import { dataIn, isData } from './data';

const bytes = (address: string): readonly number[] => [...dataIn(address).bytes];

test('an address that is itself the file holds any byte, as letters or as base64', () => {
  expect(dataIn('data:image/png;base64,/wA%3D').type).toBe('image/png');
  expect(bytes('data:image/png;base64,/wA%3D')).toEqual([255, 0]);
  expect(bytes('data:application/octet-stream,%FF%00a%20b')).toEqual([255, 0, 97, 32, 98]);
  expect(bytes('data:,é%C3%A9')).toEqual([195, 169, 195, 169]);
  // A sign that is no byte stands for itself.
  expect(bytes('data:text/plain;charset=utf-8,5%\n')).toEqual([53, 37, 10]);
  expect(() => dataIn('data:;base64,%')).toThrow();
  expect([isData(' DATA:,x'), isData('data.bin')]).toEqual([true, false]);
});
