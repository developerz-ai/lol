import { expect, test } from 'bun:test';
import { outputs } from './hostile';
import { training } from './notebook';

interface Cell {
  readonly cell_type: string;
  readonly source: readonly string[];
  readonly outputs?: readonly {
    readonly output_type: string;
    readonly data?: Readonly<Record<string, string | readonly string[]>>;
    readonly traceback?: readonly string[];
  }[];
}
const cellsOf = (bytes: Uint8Array): readonly Cell[] =>
  (JSON.parse(new TextDecoder().decode(bytes)) as { cells: Cell[] }).cells;

test('the notebook has one output of each kind, and its words come back as they were', () => {
  const cells = cellsOf(training());
  expect(cells[0]?.source.join('')).toContain('three things:\n\n- what was *in* it\n');
  const all = cells.flatMap((cell) => cell.outputs ?? []);
  expect(all.map((output) => output.output_type).join(' ')).toBe(
    'execute_result stream stream display_data error',
  );
  const picture = all[3]?.data?.['image/png'];
  expect(Buffer.from(String(picture), 'base64').toString('latin1', 1, 4)).toBe('PNG');
  expect(all[4]?.traceback?.join('')).toContain('\u001b[0;31mKeyError\u001b[0m');
});

test('the one that means no good tries it in every kind of output', () => {
  const all = cellsOf(outputs()).flatMap((cell) => cell.outputs ?? []);
  const types = new Set(all.flatMap(({ data = {} }) => Object.keys(data)));
  expect([...types].sort().join(' ')).toBe(
    'application/javascript image/png image/svg+xml text/html text/markdown text/plain',
  );
});
