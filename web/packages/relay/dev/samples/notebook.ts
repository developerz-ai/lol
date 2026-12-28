// A notebook as Jupyter writes it: https://nbformat.readthedocs.io/en/latest/format_description.html
import { type Bytes, bytesOf } from './bytes';
import { png } from './pictures';

type Output = Readonly<Record<string, unknown>>;
interface Code {
  readonly run: number;
  readonly code: string;
  readonly outputs: readonly Output[];
}
type Written = string | Code;

/** Each line with its end, as every text stands in there. */
const lines = (text: string): readonly string[] => text.match(/.*\n|.+$/g) ?? [];

/** A `string` is Markdown. */
export const notebookOf = (cells: readonly Written[]): Bytes =>
  bytesOf(
    `${JSON.stringify(
      {
        cells: cells.map((cell, at) => {
          const id = `cell-${at + 1}`;
          return typeof cell === 'string'
            ? { cell_type: 'markdown', id, metadata: {}, source: lines(cell) }
            : {
                cell_type: 'code',
                execution_count: cell.run,
                id,
                metadata: {},
                outputs: cell.outputs,
                source: lines(cell.code),
              };
        }),
        metadata: {
          kernelspec: { display_name: 'Python 3', language: 'python', name: 'python3' },
          language_info: { file_extension: '.py', name: 'python', version: '3.12.3' },
        },
        nbformat: 4,
        nbformat_minor: 5,
      },
      null,
      1,
    )}\n`,
  );

export const printed = (text: string, name: 'stdout' | 'stderr' = 'stdout'): Output => ({
  name,
  output_type: 'stream',
  text: lines(text),
});
/** By its types: whoever shows it takes the one it can. */
export const shown = (data: Readonly<Record<string, string>>): Output => ({
  data: Object.fromEntries(
    // A picture is one long line, whatever is in it.
    Object.entries(data).map(([type, text]) => [type, type === 'image/png' ? text : lines(text)]),
  ),
  metadata: {},
  output_type: 'display_data',
});
const result = (run: number, data: Readonly<Record<string, string>>): Output => ({
  ...shown(data),
  execution_count: run,
  output_type: 'execute_result',
});

/** How the loss falls: two lines over a grid. */
const curve = (): Bytes =>
  png(480, 300, (x, y) => {
    const near = (value: number): boolean => Math.abs(y - value) < 0.008;
    if (near(0.85 - 0.75 * Math.exp(-5 * x))) return [31, 119, 180, 255];
    if (near(0.8 - 0.65 * Math.exp(-4 * x) - 0.12 * x * x)) return [255, 127, 14, 255];
    return (x * 8) % 1 < 0.02 || (y * 5) % 1 < 0.02 ? [225, 225, 225, 255] : [255, 255, 255, 255];
  });

const [RED, GREEN, OFF] = ['\u001b[0;31m', '\u001b[0;32m', '\u001b[0m'];

export const training = (): Bytes =>
  notebookOf([
    `# Which parcels come back

We learn from the orders of a year, and ask three things:

- what was *in* it
- how **far** it went
- who packed it

The orders are in [the table](orders.csv), and how it is done in [the guide](https://example.com/guide).
`,
    {
      run: 1,
      code: `import pandas as pd

orders = pd.read_csv("orders.csv")  # 5,000 of them
orders[["city", "amount", "price"]].head(3)
`,
      outputs: [
        result(1, {
          'text/html': `<div>
<style scoped>
    .dataframe tbody tr th { vertical-align: top; }
</style>
<table border="1" class="dataframe">
  <thead>
    <tr style="text-align: right;"><th></th><th>city</th><th>amount</th><th>price</th></tr>
  </thead>
  <tbody>
    <tr><th>0</th><td>Hamburg</td><td>1</td><td>4.50</td></tr>
    <tr><th>1</th><td>Leipzig</td><td>4</td><td>83.69</td></tr>
    <tr><th>2</th><td>Graz</td><td>3</td><td>72.88</td></tr>
  </tbody>
</table>
</div>`,
          'text/plain': `      city  amount  price
0  Hamburg       1   4.50
1  Leipzig       4  83.69
2     Graz       3  72.88`,
        }),
      ],
    },
    {
      run: 2,
      code: `for step in range(3):
    loss = train(orders)
    print(f"step {step}: loss {loss:.3f}")
`,
      outputs: [
        printed('step 0: loss 0.693\nstep 1: loss 0.412\nstep 2: loss 0.287\n'),
        printed('A warning: 37 orders have no city.\n', 'stderr'),
      ],
    },
    {
      run: 3,
      code: 'plot(history)\n',
      outputs: [
        shown({
          'image/png': `${Buffer.from(curve()).toString('base64')}\n`,
          'text/plain': '<Figure size 480x300 with 1 Axes>',
        }),
      ],
    },
    '## What is left\n\nThe orders without a city.\n',
    {
      run: 4,
      code: 'predict(orders.loc[99999])\n',
      outputs: [
        {
          ename: 'KeyError',
          evalue: '99999',
          output_type: 'error',
          traceback: [
            `${RED}---------------------------------------------------------------------------${OFF}`,
            `${RED}KeyError${OFF}                                  Traceback (most recent call last)`,
            `Cell ${GREEN}In[4], line 1${OFF}\n${GREEN}----> 1${OFF} predict(orders.loc[99999])`,
            `${RED}KeyError${OFF}: 99999`,
          ],
        },
      ],
    },
    { run: 5, code: '', outputs: [] },
  ]);
