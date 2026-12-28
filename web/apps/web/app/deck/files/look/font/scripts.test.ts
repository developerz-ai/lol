// Which writing systems a font is said to have, and that what is shown of each is really of it.
import { expect, test } from '@ultimat3/testing';
import { coveredBy, SCRIPTS } from './scripts';

const among =
  (letters: string) =>
  (sign: string): boolean =>
    letters.includes(sign);

test('some letters of a system are not the system: fonts of icons have theirs on A to Z', () => {
  expect(coveredBy(() => false)).toEqual([]);
  expect(coveredBy(among('ABCDEFGHIJKLMNOPQRSTUVWXYZ'))).toEqual([]);
  const [latin, ...others] = coveredBy(among('ABCDEFGHIJKLMNOPQRSTUVWXYZabc'));
  expect(others).toEqual([]);
  // Only those that are there, and no sentence with a hole in it.
  expect(latin?.script.code).toBe('Latn');
  expect(latin?.lines).toEqual(['ABCDEFGHIJKLMNOPQRSTUVWXYZ', 'abc']);
  expect(latin?.sentence).toBeUndefined();
});

test('with all letters there is a sentence, and blanks in it are not missed', () => {
  const small = 'abcdefghijklmnopqrstuvwxyz';
  const covered = coveredBy(among(`${small}${small.toUpperCase()}あいうえお`));
  expect(covered.map(({ sentence }) => sentence)).toEqual([
    'The quick brown fox jumps over the lazy dog',
  ]);
});

test('each is what the browser knows by that name, and its letters are of it', () => {
  const names = new Intl.DisplayNames('en', { type: 'script', fallback: 'none' });
  const parts: Readonly<Record<string, string>> = {
    Hrkt: '[\\p{Script=Hiragana}\\p{Script=Katakana}]',
  };
  for (const { code, letters, sentence = '' } of SCRIPTS) {
    expect([code, typeof names.of(code)]).toEqual([code, 'string']);
    const own = new RegExp(parts[code] ?? `\\p{Script=${code}}`, 'u');
    // The long mark of Arabic is used by others as well.
    const strange = [...letters.join(''), ...sentence].filter(
      (sign) => !own.test(sign) && !/[\s,，\u0640]/u.test(sign),
    );
    expect([code, strange]).toEqual([code, []]);
    expect(letters.every((line) => line.length > 0)).toBe(true);
  }
  expect(coveredBy(() => true)).toHaveLength(SCRIPTS.length);
});
