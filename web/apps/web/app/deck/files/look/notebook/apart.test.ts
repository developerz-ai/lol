// Formulas and pictures in Markdown, which it must not read as its own.

import { expect, test } from '@ultimat3/testing';
import { parseMarkdown } from '@ultimat3/ui';
import { stopwatch } from '../../../../../test/stopwatch';
import { apart } from './apart';

const MOST = 60_000;
const apartOf = (text: string) => apart(text, MOST) ?? expect.unreachable('it is too long');
const read = (text: string) => {
  const { text: left, back } = apartOf(text);
  return back(parseMarkdown(left));
};
const paragraph = (...children: unknown[]) => ({ kind: 'paragraph', children });
const words = (text: string) => ({ kind: 'text', text });

test('a formula stays as it is written', () => {
  for (const formula of [
    '$a*b*c$',
    '$x_1 \\, \\{y\\} \\\\ [z](w)$',
    '$|x|$',
    '$\\text{5 \\$}$',
    '$$\nx\n=\n- y \\\\\n# 1\n$$',
    '$a$ and $b*c*$',
  ]) {
    expect(read(formula)).toEqual([paragraph(words(formula))] as never);
  }
  expect(read('| a |\n|-|\n| $|x|$ |')).toMatchObject([{ rows: [[[words('$|x|$')]]] }] as never);
  expect(read('## The $\\*x\\*$')).toMatchObject([
    { kind: 'heading', children: [words('The $\\*x\\*$')] },
  ] as never);
});

test('money, names of a shell and a sign that is written with a backslash are none', () => {
  const em = { kind: 'em', children: [words('b')] };
  expect(read('$5 *b* $10')).toEqual([paragraph(words('$5 '), em, words(' $10'))] as never);
  expect(read('\\$5*b*$')).toEqual([paragraph(words('$5'), em, words('$'))] as never);
  expect(read('$a\n\n*b*$')).toEqual([paragraph(words('$a')), paragraph(em, words('$'))] as never);
  const code = (text: string) => ({ kind: 'code', text });
  expect(read('`$A` *b* `$B`')).toEqual([
    paragraph(code('$A'), words(' '), em, words(' '), code('$B')),
  ] as never);
  expect(read('```sh\necho $A-$B\n```')).toMatchObject([code('echo $A-$B')] as never);
});

test('a picture in the text itself is one, and is no text where it is none', () => {
  const data = `data:image/png;base64,${'A'.repeat(300_000)}`;
  const { letters, text } = apartOf(`![a](${data}) $x$`);
  // Of its address no more is shown than its beginning.
  expect([letters < 230, text.length < 30]).toEqual([true, true]);
  expect(read(`![a](${data})`)).toEqual([
    paragraph({ kind: 'image', src: data, alt: 'a' }),
  ] as never);
  expect(read('![a](attachment:a%20b.png)')).toEqual([
    paragraph({ kind: 'image', src: 'attachment:a%20b.png', alt: 'a' }),
  ] as never);
  expect(read(`    ![a](${data})`)).toMatchObject([
    { kind: 'code', text: `![a](${data.slice(0, 200)}…)` },
  ] as never);
  // A formula is text, however long it is.
  expect(apartOf(`$${'a'.repeat(5_000)}$`).letters).toBeGreaterThan(5_000);
});

test('a picture goes before the formulas are looked for, and counts as what is shown of it', () => {
  const data = `data:image/png;base64,${'A'.repeat(300_000)}`;
  // `$` on both sides of it: a pattern that went over the picture would need too much stack.
  const { text, letters } = apartOf(`It costs $5. ![a](${data}) And $b$`);
  expect([text.length < 60, letters]).toEqual([
    true,
    'It costs $5. ![a]() And $b$'.length + 3 + 200,
  ]);
  expect(read(`$5 ![a](${data}) $x$`)).toEqual([
    paragraph(words('$5 '), { kind: 'image', src: data, alt: 'a' }, words(' $x$')),
  ] as never);
  // One without an end goes to the end, and a word that only looks like the beginning of one is none.
  expect(apartOf(`![a](${data}`).text.length).toBeLessThan(20);
  expect(read('[a](database.md)')).toMatchObject([
    { children: [{ href: 'database.md' }] },
  ] as never);
});

test('the address of a picture that is only text is cleaned as the rest of it', () => {
  const code = (text: string) => ({ kind: 'code', text });
  expect(read('`![a](attachment:x\u001b[201~\u202e)`')).toEqual([
    paragraph(code('![a](attachment:x[201~)')),
  ] as never);
});

test('a text that is too long without its pictures is not taken apart', () => {
  const data = `![a](data:image/png;base64,${'A'.repeat(MOST)})`;
  expect(apart(`${'a'.repeat(MOST - 100)}${data}`, MOST)).toBeDefined();
  expect(apart('a'.repeat(MOST + 1), MOST)).toBeUndefined();
  // To the letter, wherever the last one stands: what stands for a picture counts as well.
  for (const text of ['ab](attachment:x)', '](attachment:x)ab', '](x](attachment:x)', '](x](y']) {
    const long = apartOf(text).text.length;
    expect([text, apart(text, long)?.text.length]).toEqual([text, long]);
    expect([text, apart(text, long - 1)]).toEqual([text, undefined]);
  }
});

test('of millions of pictures no more are put aside than there is room for', () => {
  // As large as a file may be. Put aside one by one they take seconds and a gigabyte.
  for (const text of ['](attachment:)'.repeat(4_000_000), '](x'.repeat(20_000_000)]) {
    const spent = stopwatch();
    expect(apart(text, MOST)).toBeUndefined();
    expect(spent()).toBeLessThan(500);
  }
});

test('a sign of ours in the file brings nothing back', () => {
  expect(read('\ufdd00\ufdd0 $x$ \ufdd01\ufdd0')).toEqual([paragraph(words('0 $x$ 1'))] as never);
});
