import { expect, test } from '@ultimat3/testing';
import { toldIn } from '../../errors';
import { readXml, textOf } from './xml';

const still = <T>(work: Promise<T>): Promise<T> => work;

/** What it says of a text: names with a sign for where they begin and end, words, two attributes. */
const heard = async (part: string): Promise<readonly string[]> => {
  const all: string[] = [];
  await readXml(
    part,
    still,
    (tag) => {
      const [own, others] = [tag.said('id'), tag.said(':id')];
      all.push(`<${tag.name}${own === undefined ? '' : ` ${own}`}`);
      if (others !== undefined) all.push(`:${others}`);
      const words = tag.words();
      if (words !== '') all.push(words);
    },
    ({ name }) => all.push(`${name}>`),
  );
  return all;
};
const why = (part: string, begins?: () => void) =>
  (begins === undefined ? heard(part) : readXml(part, still, begins)).then(
    () => 'it was read',
    // Whatever else is thrown would be told as broken as well.
    (error: Error & { code?: string }) =>
      error.code === 'X_LOL_NOT_SHOWN' ? toldIn(error).reason : String(error),
  );

test('what is no whole XML is refused, and so is every DOCTYPE', async () => {
  for (const part of [
    ...['', 'no letter of it', '<a>', '<a></a></a>', '</a>', '<a', '<a b', '<a b=', '<a b="'],
    ...['<a b=c/>', '<a b/>', '<a b=\'"/>', '<a/ >', '< a/>', '<a></a', '<a></>', '<a></a b>'],
    // Each ends by the name it began with, and with what stands before its colon.
    ...['<a><b/></c>', '<a><b></a></b>', '<a:b></b>', '<b></a:b>', '<a:b></c:b>', '<a></A>'],
    ...['<a></ab>', '<ab></a>', '<a><b></b></b></a>', '<a></ a>', '<a></a/>'],
    ...['<a>words', '<a><!-- </a>', '<a><![CDATA[</a>', '<?xml <a/>', '<a><!b></a>', '<'],
    ...['<!DOCTYPE a><a/>', '<!DOCTYPE a [<!ENTITY b "c">]><a>&b;</a>', '<!doctype a><a/>'],
  ]) {
    expect([part, await why(part)]).toEqual([part, 'broken']);
  }
  // Cut where nobody asks for words any more.
  expect(await why('<a><b/>', () => undefined)).toBe('broken');
});

test('elements come in their order, with their words and what is said of them', async () => {
  const part = `<?xml version="1.0" standalone='yes'?><!-- <no/> -->
    <x:list xmlns:x="a" >
      <x:one id = "1 &lt; 2 > 1"r:id='"&#x1F600;"' />
      <two idle="no" >a<!-- <b> -->b<?pi ?><![CDATA[<&lt;]]>&amp;&#65;&apos;</two
      ></x:list> `;
  expect((await heard(part)).map((one) => one.trim()).filter((one) => one !== '')).toEqual([
    ...['<list', '<one 1 < 2 > 1', ':"😀"', 'one>', '<two', "ab<&lt;&A'", 'two>', 'list>'],
  ]);
  // Words that XML does not know, and signs that are none.
  expect(await heard('<a>&nbsp; &#x110000; &#99999999; & &#; &lt</a>')).toEqual([
    ...['<a', '&nbsp; \ufffd \ufffd & &#; &lt', 'a>'],
  ]);
  // What stands before a child is of its parent; the child is read by itself.
  expect(await heard('<a>1<b>2</b>3</a>')).toEqual(['<a', '1', '<b', '2', 'b>', 'a>']);
});

test('what no program writes so often on one element or in one text is not read on', async () => {
  const many = 10_001;
  expect(await why(`<a ${'b="" '.repeat(many)}/>`)).toBe('tooLong');
  expect(await why(`<a>${'<!---->'.repeat(many)}</a>`)).toBe('tooLong');
  expect(await why(`<a>${'<![CDATA[]]>'.repeat(many)}</a>`)).toBe('tooLong');
  expect(await why(`<a>${'<b/><!---->'.repeat(many)}</a>`)).toBe('it was read');
  // Each name that is open is kept.
  const nested = (deep: number) => `${'<a>'.repeat(deep)}${'</a>'.repeat(deep)}`;
  expect([await why(nested(1000)), await why(nested(1001))]).toEqual(['it was read', 'tooLong']);
  // Of a text that is longer than any cell shows, as much is read as a cell can show.
  const [, words = ''] = await heard(`<a>${'&#x0010ffff;'.repeat(300_000)}</a>`);
  expect([words.length >= 7 * 32_768, words.length < 500_000]).toEqual([true, true]);
  expect(words).toMatch(/^\u{10ffff}+$/u);
});

test('its letters are UTF-8, or what its first bytes say', () => {
  expect(textOf(new TextEncoder().encode('\ufeff<größe/>'))).toBe('<größe/>');
  const wide = new Uint8Array(
    new Uint16Array([...'\ufeff<ö/>'].map((s) => s.charCodeAt(0))).buffer,
  );
  expect(textOf(wide)).toBe('<ö/>');
  expect(textOf(new Uint8Array(Buffer.from(wide).swap16()))).toBe('<ö/>');
});

test('the page has its turn while a long one is read, and a closed window ends it', async () => {
  let turns = 0;
  // Some tenths of a second: a remark, an element or a letter can each be all there is.
  const part = `<a>${'<!---->'.repeat(1_500_000)}${'<b/>'.repeat(1_500_000)}</a>`;
  await readXml(
    part,
    (work) => {
      turns += 1;
      return work;
    },
    () => undefined,
  );
  expect(turns).toBeGreaterThan(2);
  const closed = readXml(
    part,
    () => Promise.reject(new DOMException('closed', 'AbortError')),
    () => undefined,
  );
  expect(await closed.catch((error: Error) => error.name)).toBe('AbortError');
});
