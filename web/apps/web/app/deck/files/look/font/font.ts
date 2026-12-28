// A font as those see it who choose one: its names, its letters in the writing systems it has, a
// sentence from large to small, a field for one's own words, and what can be moved of a variable one.
// What it has not is an empty box (`stand-in.ts`), never a letter of another font.
import { decimal } from '../../../parts/format';
import { make } from '../dom';
import type { Shown, Stage, Viewer } from '../viewer';
import { type About, type Axis, aboutOf } from './about';
import { loadFaces } from './faces';
import type { Runs } from './letters';
import { type Covered, coveredBy, DIGITS, SIGNS } from './scripts';
import { tablesOf } from './tables';

/** The largest for all of Chinese, Japanese and Korean have some 40 MB. */
const MOST = 64 * 1024 * 1024;
/** In pixels of a page that nobody has made larger. */
const SIZES = [64, 40, 28, 20, 16, 12];
const ROOT = 16;
const MOST_WORDS = 200;
/** Of what somebody typed, so many are named that it has not. */
const MOST_MISSING = 20;
/** Of its signs, with each press. */
const STEP = 120;
/** What stands for a sentence in a font without letters. */
const FEW = 12;

/** For whatever a program has no code point of its own: icons, most of all. */
const PRIVATE: Runs = [
  [0xe000, 0xf8ff],
  [0xf0000, 0xffffd],
  [0x100000, 0x10fffd],
];
const ALL: Runs = [[0x21, 0x10ffff]];
/**
 * Where no table tells its letters these are tried, ten thousand in all, which takes a tenth of a second:
 * Latin ones, arrows to dingbats, icons and emoji. No mark is among them, and none that a browser draws
 * by another letter, as it does two brackets among the signs: it could not be told whether they are there.
 */
const TRIED: Runs = [
  [0x21, 0x7e],
  [0xa1, 0x17f],
  [0x2190, 0x2328],
  [0x232b, 0x27bf],
  [0xe000, 0xf8ff],
  [0x1f300, 0x1faff],
];
/** Nothing is seen of these. */
const UNSEEN = /[\p{Cc}\p{Cf}\p{Cs}\p{Z}\p{Variation_Selector}]/u;

/** Its signs within these runs, one after the other as they are asked for. */
function* signsIn(runs: Runs, within: Runs, has: (sign: string) => boolean): Generator<string> {
  for (const [first, last] of runs) {
    for (const [from, to] of within) {
      for (let code = Math.max(first, from); code <= Math.min(last, to); code += 1) {
        const sign = String.fromCodePoint(code);
        if (!UNSEEN.test(sign) && has(sign)) yield sign;
      }
    }
  }
}

/** A line in the font: the stylesheet gives it to these classes, with what a slider has moved. */
const written = (
  text: string,
  className: 'sized' | 'sentence' | 'letters' | 'sign',
  script?: string,
): HTMLElement => {
  const line = make('p', className, [text]);
  line.dir = 'auto';
  if (script !== undefined) line.lang = new Intl.Locale(`und-${script}`).maximize().language;
  return line;
};

/** The parts of the page of one font. */
class Specimen {
  readonly #names: Intl.DisplayNames;

  constructor(
    private readonly t: Stage['t'],
    private readonly has: (sign: string) => boolean,
  ) {
    this.#names = new Intl.DisplayNames(t.locale, { type: 'script' });
  }

  traits({ family, style, weight, version }: About, covered: readonly Covered[]): HTMLElement {
    const rows = [
      ['family', family],
      ['style', style],
      ['weight', weight?.toString()],
      ['version', version],
      ['scripts', covered.map(({ script }) => this.#names.of(script.code)).join(', ')],
    ] as const;
    return make(
      'dl',
      'traits',
      rows.flatMap(([name, value]) =>
        value
          ? [make('dt', undefined, [this.t(`look.font.${name}`)]), make('dd', undefined, [value])]
          : [],
      ),
    );
  }

  /** `move` gets all of them each time, as a style sheet has them. */
  axes(axes: readonly Axis[], move: (settings: string) => void): HTMLElement {
    const now = new Map(axes.map(({ tag, normal }) => [tag, normal]));
    return make(
      'div',
      'axes',
      axes.map(({ tag, name, least, normal, most }) => {
        // Rounded so that each of a thousand places on the slider still says another number.
        const digits = Math.max(2, Math.ceil(3 - Math.log10(most - least)));
        const shown = (at: number): string => String(Number(at.toFixed(digits)));
        const slider = make('input', 'slider');
        slider.type = 'range';
        slider.min = String(least);
        slider.max = String(most);
        slider.step = 'any';
        slider.value = String(normal);
        const value = make('output', undefined, [shown(normal)]);
        // A slider says its value by itself.
        value.setAttribute('aria-hidden', 'true');
        slider.addEventListener('input', () => {
          const at = Number(slider.value);
          now.set(tag, at);
          value.textContent = shown(at);
          move([...now].map(([axis, at]) => `"${axis}" ${at}`).join(', '));
        });
        const said = name === tag ? [tag] : [`${name} `, make('code', undefined, [tag])];
        return make('label', 'axis', [make('span', undefined, said), value, slider]);
      }),
    );
  }

  /** From large to small: `words`, until somebody types others. */
  sizes(words: string, script: string | undefined): readonly HTMLElement[] {
    const lines = SIZES.map((size, at) => {
      const line = written(words, 'sized', script);
      line.style.fontSize = `${size / ROOT}rem`;
      line.dataset.size = String(size);
      // Heard once.
      if (at > 0) line.setAttribute('aria-hidden', 'true');
      return line;
    });
    const missing = make('p', 'note');
    missing.setAttribute('role', 'status');
    const field = make('input', 'field');
    field.type = 'text';
    field.maxLength = MOST_WORDS;
    // Signs of its own are nothing in the font of the page.
    if (script !== undefined) field.placeholder = words;
    field.spellcheck = false;
    field.autocomplete = 'off';
    field.addEventListener('input', () => {
      for (const line of lines) line.textContent = field.value || words;
      const signs = [...new Set(field.value)].filter(
        (sign) => !UNSEEN.test(sign) && !this.has(sign),
      );
      missing.textContent =
        signs.length === 0
          ? ''
          : this.t('look.font.missing', { signs: signs.slice(0, MOST_MISSING).join(' ') });
    });
    const label = make('label', 'typed', [
      make('span', undefined, [this.t('look.font.words')]),
      field,
    ]);
    return [label, make('div', 'sizes', [missing, ...lines])];
  }

  #part(title: string, children: readonly HTMLElement[]): HTMLElement {
    return make('section', undefined, [make('h3', 'heading', [title]), ...children]);
  }

  script({ script: { code }, lines, sentence }: Covered, isFirst: boolean): HTMLElement {
    return this.#part(this.#names.of(code) ?? code, [
      // That of the first stands above in all sizes.
      ...(sentence === undefined || isFirst ? [] : [written(sentence, 'sentence', code)]),
      // Apart, or those of some systems join and take another shape.
      ...lines.map((line) => written([...line].join(' '), 'letters', code)),
    ]);
  }

  digits(): readonly HTMLElement[] {
    const lines = [DIGITS, SIGNS].map((signs) => [...signs].filter(this.has).join(' '));
    const all = lines.filter(Boolean).map((line) => written(line, 'letters'));
    return all.length === 0 ? [] : [this.#part(this.t('look.font.digits'), all)];
  }

  /** Its signs with their code points, some with each press: there can be thousands. */
  signs(title: string, signs: Iterator<string>): readonly HTMLElement[] {
    let next = signs.next();
    if (next.done === true) return [];
    const list = make('ul', 'signs');
    const more = make('button', 'more', [this.t('look.font.more')]);
    more.type = 'button';
    const add = (): void => {
      for (let count = 0; count < STEP && next.done !== true; count += 1) {
        const code = (next.value.codePointAt(0) ?? 0).toString(16).toUpperCase().padStart(4, '0');
        const sign = written(next.value, 'sign');
        list.append(make('li', 'glyph', [sign, make('code', undefined, [`U+${code}`])]));
        next = signs.next();
      }
      more.hidden = next.done === true;
    };
    more.addEventListener('click', add);
    add();
    return [this.#part(title, [list, more])];
  }
}

export const font: Viewer = async (stage): Promise<Shown> => {
  const { source, still, t } = stage;
  const bytes = await still(source.whole(MOST, stage.progress));
  const tables = await still(tablesOf(bytes));
  const about = aboutOf(tables);
  const { runs, glyphs, axes } = about;
  const show = await still(loadFaces(bytes, runs));
  const { family, has, letGo } = show();

  const covered = coveredBy(has);
  const [first] = covered;
  // Without letters of a system that is known here, its signs are what there is to see.
  const isOdd = first === undefined;
  const signs = (): Generator<string> => signsIn(runs ?? TRIED, isOdd ? ALL : PRIVATE, has);
  const which = !isOdd ? 'own' : runs === undefined ? 'some' : 'all';
  const few = (): string => {
    const some = signs();
    return Array.from({ length: FEW }, () => some.next().value ?? '').join('');
  };
  const words = first?.sentence ?? first?.lines.join('') ?? few();

  const made = new Specimen(t, has);
  const why = tables.lost ?? (about.isCut ? 'cut' : undefined);
  const page = make('div', 'specimen');
  page.style.setProperty('--own', family);
  page.append(
    made.traits(about, covered),
    ...(why === undefined ? [] : [make('p', 'note', [t(`look.font.${why}`)])]),
    ...(axes.length === 0
      ? []
      : [made.axes(axes, (settings) => page.style.setProperty('--moved', settings))]),
    ...made.sizes(words, first?.script.code),
    ...covered.map((each) => made.script(each, each === first)),
    ...made.digits(),
    ...made.signs(t(`look.font.${which}`), signs()),
  );
  const scroller = make('div', 'reader', [page]);
  stage.el.append(scroller);
  stage.facts(
    glyphs === undefined
      ? tables.called
      : `${tables.called} · ${t('look.font.glyphs', { many: decimal(t.locale, glyphs, 0) })}`,
  );
  return { scroller, dispose: letGo };
};
