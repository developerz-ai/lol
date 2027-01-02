// What nothing here draws: it says what it is, and never that of a text of which the relay gave none.
import { expect, test } from '@ultimat3/testing';
import { other } from './other';
import { aStage } from './testing/file';
import { aPage, El } from './testing/page';

const said = async (file: string | Uint8Array, tooLarge?: string): Promise<readonly string[]> => {
  using _ = aPage({ HTMLElement: El });
  const { stage, hooks, el } = aStage('/srv/a', { '/srv/a': file });
  await other({ ...stage, tooLarge }, hooks);
  return el.all('p').map(({ textContent }) => textContent);
};

const WHY = 'This shows files of up to 256 KB.';

test('a text that is too large for the relay is said to be that, in its words', async () => {
  expect(await said('a line\n'.repeat(50_000), WHY)).toEqual(['Text', `342kB. ${WHY}`]);
  // What is no text was not refused for its size.
  const program = Buffer.concat([Buffer.from('\x7fELF', 'latin1'), new Uint8Array(3000)]);
  const words = 'This kind of file cannot be shown here.';
  expect(await said(program, WHY)).toEqual(['Program, ELF', `3kB. ${words}`]);
});

test('one that only begins as a text is not called a kind that cannot be shown', async () => {
  const late = new Uint8Array([...Buffer.from('a line\n'.repeat(6000)), 0]);
  const words = 'Not all of it is text, so it cannot be shown here.';
  expect(await said(late)).toEqual(['Text', `41kB. ${words}`]);
  expect(await said('')).toEqual(['Empty file', 'It has nothing in it.']);
});
