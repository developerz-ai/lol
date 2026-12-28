// Formulas and pictures in Markdown, which it must not read as its own.

import { expect, test } from '@ultimat3/testing';
import { parseMarkdown } from '@ultimat3/ui';
import { apart } from './apart';

const read = (text: string) => {
  const { text: left, back } = apart(text);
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
  const { letters, text } = apart(`![a](${data}) $x$`);
  expect([letters < 30, text.length < 30]).toEqual([true, true]);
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
  expect(apart(`$${'a'.repeat(5_000)}$`).letters).toBeGreaterThan(5_000);
});

test('a sign of ours in the file brings nothing back', () => {
  expect(read('\ufdd00\ufdd0 $x$ \ufdd01\ufdd0')).toEqual([paragraph(words('0 $x$ 1'))] as never);
});
