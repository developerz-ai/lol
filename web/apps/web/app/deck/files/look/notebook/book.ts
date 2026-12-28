// A notebook of Jupyter: a page of JSON with its cells, and with what each gave when it last ran.
// https://nbformat.readthedocs.io/en/latest/format_description.html
// The fourth format is read, and the third, which kept the cells in worksheets. Nothing in it is
// believed to be of the type it should be: what is none of a text is an empty one.
import { kindOf } from '../../kinds';
import { because } from '../errors';
import { countOf } from '../scan';
import { clean } from './clean';

/** Values by name, whatever they are: a notebook, a cell, an output by its types. */
export type Loose = Readonly<Record<string, unknown>>;

export type Output =
  | { readonly is: 'printed'; readonly isError: boolean; readonly parts: string[] }
  | { readonly is: 'data'; readonly data: Loose; readonly metadata: Loose }
  | {
      readonly is: 'error';
      readonly name: string;
      readonly message: string;
      readonly trace: string;
    };

export interface Cell {
  readonly is: 'markdown' | 'code' | 'raw';
  /** As it stands in the file: who shows it cleans it. */
  readonly text: string;
  /** The how manieth it was to run. */
  readonly run?: number;
  /** To go through once, and only as far as there is room for them. */
  readonly outputs: Iterable<Output>;
  /** Pictures of a Markdown cell, by their names and then by their types. */
  readonly attachments: Loose;
}

export interface Book {
  /** Each to be read by `cellIn`, when there is still room for it. */
  readonly cells: readonly unknown[];
  /** `Python 3.12.3`; empty when the file does not say it. */
  readonly language: string;
  /** An ending of files in the language of its code. */
  readonly ending: string;
}

/**
 * Values in it, all together. A chart one can turn has a million of them; ten times as many are more
 * memory than a browser gives a page, whatever the size of the file is.
 */
const MOST_VALUES = 4_000_000;
const MOST_NAME = 40;

/** What the third format called the types. */
const SHORT = {
  png: 'image/png',
  jpeg: 'image/jpeg',
  svg: 'image/svg+xml',
  html: 'text/html',
  latex: 'text/latex',
  json: 'application/json',
  javascript: 'application/javascript',
  pdf: 'application/pdf',
  text: 'text/plain',
} as const;

export const looseIn = (value: unknown): Loose =>
  typeof value === 'object' && value !== null && !Array.isArray(value) ? (value as Loose) : {};
const listIn = (value: unknown): readonly unknown[] => (Array.isArray(value) ? value : []);

/** A text stands there as one, or as its lines, each with its end. */
export const textIn = (value: unknown): string =>
  typeof value === 'string'
    ? value
    : listIn(value)
        .filter((line) => typeof line === 'string')
        .join('');
/** For a place where there is room for one word or two. */
const nameIn = (value: unknown): string =>
  typeof value === 'string' ? clean(value.slice(0, MOST_NAME)).replace(/\s+/g, ' ').trim() : '';

const dataIn = (output: Loose): Loose =>
  output.data === undefined
    ? Object.fromEntries(
        Object.entries(SHORT).flatMap(([short, type]) =>
          output[short] === undefined ? [] : [[type, output[short]]],
        ),
      )
    : looseIn(output.data);

function* outputsIn(values: readonly unknown[]): Generator<Output> {
  /** As it was printed, piece by piece: a bar that grows is a hundred of them on one line. */
  let last: Extract<Output, { is: 'printed' }> | undefined;
  for (const value of values) {
    const output = looseIn(value);
    if (output.output_type === 'stream') {
      const isError = (output.name ?? output.stream) === 'stderr';
      if (last !== undefined && last.isError !== isError) yield last;
      if (last?.isError !== isError) last = { is: 'printed', isError, parts: [] };
      last.parts.push(textIn(output.text));
      continue;
    }
    if (last !== undefined) yield last;
    last = undefined;
    if (output.output_type === 'error' || output.output_type === 'pyerr') {
      const trace = listIn(output.traceback).filter((line) => typeof line === 'string');
      const [name, message] = [textIn(output.ename), textIn(output.evalue)];
      yield { is: 'error', name, message, trace: trace.join('\n') };
    } else yield { is: 'data', data: dataIn(output), metadata: looseIn(output.metadata) };
  }
  if (last !== undefined) yield last;
}

export const cellIn = (value: unknown): Cell => {
  const cell = looseIn(value);
  const text = textIn(cell.source ?? cell.input);
  const other = { text, outputs: [], attachments: {} };
  switch (cell.cell_type) {
    case 'code': {
      const run = cell.execution_count ?? cell.prompt_number;
      return {
        ...other,
        is: 'code',
        outputs: outputsIn(listIn(cell.outputs)),
        ...(Number.isSafeInteger(run) ? { run: run as number } : {}),
      };
    }
    case 'markdown':
      return { ...other, is: 'markdown', attachments: looseIn(cell.attachments) };
    case 'heading': {
      const level = Number.isSafeInteger(cell.level) ? (cell.level as number) : 1;
      const marks = '#'.repeat(Math.min(6, Math.max(1, level)));
      return { ...other, is: 'markdown', text: `${marks} ${text.replace(/[\r\n]+/g, ' ')}` };
    }
    default:
      return { ...other, is: 'raw' };
  }
};

export const bookIn = (text: string): Book => {
  const values = ['{', '[', ','].map((sign) => countOf(text, sign, MOST_VALUES));
  if (values.reduce((sum, count) => sum + count, 0) > MOST_VALUES) throw because('tooLong');
  let read: unknown;
  try {
    read = JSON.parse(text);
  } catch {
    throw because('broken');
  }
  const { cells: own, worksheets, metadata } = looseIn(read);
  if (!Array.isArray(own) && !Array.isArray(worksheets)) throw because('broken');
  const cells = Array.isArray(own)
    ? own
    : listIn(worksheets).flatMap((sheet) => listIn(looseIn(sheet).cells));
  const { language_info: info, kernelspec } = looseIn(metadata);
  const { name, version, file_extension: extension } = looseIn(info);
  // The third format says it in each cell.
  const code = cells.find((cell) => looseIn(cell).cell_type === 'code');
  const said = [name, looseIn(kernelspec).language, looseIn(code).language].map(nameIn);
  const language = said.find((each) => each !== '') ?? '';
  const endings = [...said, nameIn(extension).replace(/^\./, '')];
  return {
    cells,
    language: `${language.slice(0, 1).toUpperCase()}${language.slice(1)} ${nameIn(version)}`.trim(),
    ending:
      endings.find((each) => kindOf(`x.${each}`).language !== undefined) ??
      (language === '' ? 'py' : ''),
  };
};
