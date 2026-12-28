// A notebook from its JSON: both formats, and one in which nothing is of the type it should be.
import { expect, test } from '@ultimat3/testing';
import { codeIn } from '../errors';
import { bookIn, cellIn, textIn } from './book';

const codeOf = (text: string): string | undefined => {
  try {
    bookIn(text);
    return undefined;
  } catch (error) {
    return codeIn(error);
  }
};
const read = (notebook: unknown) => bookIn(JSON.stringify(notebook));

test('what is no notebook is broken, and one with too much in it is not read at all', () => {
  for (const text of ['{', 'null', '1', '"cells"', '[]', '{}', '{"cells":{}}', '{"cells":null}']) {
    expect([text, codeOf(text)]).toEqual([text, 'broken']);
  }
  // It would be read: only how much there is in it is wrong.
  expect(codeOf(`{"cells":[],"more":[${'[],'.repeat(2_100_000)}0]}`)).toBe('tooLong');
  expect(codeOf(`{"cells":[],"more":[${'[],'.repeat(100_000)}0]}`)).toBeUndefined();
});

test('a text stands there as one or as its lines, and what is none of a text is left out', () => {
  expect(textIn('a\nb')).toBe('a\nb');
  expect(textIn(['a\n', 'b'])).toBe('a\nb');
  expect(textIn(['a', 1, null, ['c'], 'b'])).toBe('ab');
  for (const wrong of [undefined, null, 1, true, {}]) expect(textIn(wrong)).toBe('');
});

test('a cell of the fourth format', () => {
  const cell = cellIn({
    cell_type: 'code',
    execution_count: 3,
    source: ['a = 1\r\n', 'a\u200b'],
    outputs: [
      { output_type: 'stream', name: 'stdout', text: ['1\n'] },
      { output_type: 'stream', name: 'stdout', text: '2\n' },
      { output_type: 'stream', name: 'stderr', text: '3\n' },
      { output_type: 'execute_result', data: { 'text/plain': ['4'] }, metadata: { a: 1 } },
      { output_type: 'error', ename: 'E', evalue: 'why', traceback: ['x', 5, 'y'] },
    ],
  });
  // As it is written: whoever shows it cleans it, after all that is done to it.
  expect([cell.is, cell.run, cell.text]).toEqual(['code', 3, 'a = 1\r\na\u200b']);
  expect([...cell.outputs]).toEqual([
    { is: 'printed', isError: false, parts: ['1\n', '2\n'] },
    { is: 'printed', isError: true, parts: ['3\n'] },
    { is: 'data', data: { 'text/plain': ['4'] }, metadata: { a: 1 } },
    { is: 'error', name: 'E', message: 'why', trace: 'x\ny' },
  ]);
  const attachments = { 'a.png': { 'image/png': 'AA' } };
  expect(cellIn({ cell_type: 'markdown', source: '# a', attachments })).toMatchObject({
    is: 'markdown',
    text: '# a',
    attachments,
  });
  expect(cellIn({ cell_type: 'raw', source: 'a' })).toMatchObject({ is: 'raw', text: 'a' });
});

test('the third format has its cells in worksheets, and its own words for the rest', () => {
  const { cells, language, ending } = read({
    nbformat: 3,
    metadata: { name: '' },
    worksheets: [
      { cells: [{ cell_type: 'heading', level: 2, source: ['One\n', 'line'] }] },
      {
        cells: [
          {
            cell_type: 'code',
            input: ['1 + 1'],
            language: 'python',
            prompt_number: 7,
            outputs: [
              { output_type: 'pyout', prompt_number: 7, text: ['2'], png: 'AA' },
              { output_type: 'stream', stream: 'stderr', text: 'oh' },
              { output_type: 'pyerr', ename: 'E', evalue: '', traceback: [] },
            ],
          },
        ],
      },
    ],
  });
  expect([language, ending, cells.length]).toEqual(['Python', 'python', 2]);
  expect(cellIn(cells[0])).toMatchObject({ is: 'markdown', text: '## One line' });
  const code = cellIn(cells[1]);
  expect(code).toMatchObject({ is: 'code', text: '1 + 1', run: 7 });
  expect([...code.outputs]).toMatchObject([
    { is: 'data', data: { 'text/plain': ['2'], 'image/png': 'AA' } },
    { is: 'printed', isError: true, parts: ['oh'] },
    { is: 'error', name: 'E', message: '', trace: '' },
  ]);
  const levels = [0, -3, 9, 1e9, 'x', undefined].map(
    (level) => cellIn({ cell_type: 'heading', level, source: 'a' }).text,
  );
  expect(levels).toEqual(['# a', '# a', '###### a', '###### a', '# a', '# a']);
});

test('a cell in which nothing is as it should be is an empty one', () => {
  const nothing = { is: 'raw', text: '', outputs: [], attachments: {} };
  for (const wrong of [null, 1, 'a', [], {}, { cell_type: 5, source: {} }]) {
    expect(cellIn(wrong)).toEqual(nothing as never);
  }
  const cell = cellIn({
    cell_type: 'code',
    execution_count: '3',
    outputs: [null, 7, { output_type: 'stream', text: 1 }, { data: [] }],
  });
  expect({ ...cell, outputs: [...cell.outputs] }).toEqual({
    is: 'code',
    text: '',
    outputs: [
      { is: 'data', data: {}, metadata: {} },
      { is: 'data', data: {}, metadata: {} },
      { is: 'printed', isError: false, parts: [''] },
      { is: 'data', data: {}, metadata: {} },
    ],
    attachments: {},
  });
  expect(cellIn({ cell_type: 'code', outputs: {}, execution_count: 1.5 }).run).toBeUndefined();
});

test('the language with its version, as the file says it', () => {
  const said = (metadata: unknown) => {
    const { language, ending } = read({ cells: [], metadata });
    return [language, ending];
  };
  const info = { name: 'python', version: '3.12.3', file_extension: '.py' };
  expect(said({ language_info: info })).toEqual(['Python 3.12.3', 'python']);
  // By its ending where its name is none we know.
  expect(said({ language_info: { name: '.net-csharp', file_extension: '.cs' } })).toEqual([
    '.net-csharp',
    'cs',
  ]);
  expect(said({ kernelspec: { language: 'rust' } })).toEqual(['Rust', 'rust']);
  // One without colours, and none at all: as good as every notebook is in Python.
  expect(said({ language_info: { name: 'julia', version: 1 } })).toEqual(['Julia', '']);
  expect(said(undefined)).toEqual(['', 'py']);
  expect(said({ language_info: { name: `a\n\u202e${'b'.repeat(90)}` } })[0]).toBe(
    `A ${'b'.repeat(37)}`,
  );
});
