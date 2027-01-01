// One file of an archive, as it is seen: text in its colours, a picture, or in words what it is and why
// it is not shown. As much of it is unpacked as is shown, whatever it says of its size.
import { MAX_FILE_BYTES } from '@web/protocol';
import { bytes as sized } from '../../../parts/format';
import { asSeen } from '../../../parts/from-relay';
import colours from '../../code.module.scss';
import { languageIn } from '../../kinds';
import { paint } from '../../paint';
import { make } from '../dom';
import { because, type Reason, toldIn } from '../errors';
import { measure } from '../image/address';
import type { LookTranslator } from '../say';
import { sniff } from '../sniff';
import { stillIn } from '../still';
import { shownName } from './folders';
import type { Item, Part } from './held';

/** Unpacked, all of it in memory. */
const MOST_PICTURE = 16 * 1024 * 1024;
/** Whether it is text is told by as much. */
const START = 32 * 1024;
/** Words that get a colour, an element for each. All of a long source file has fewer. */
const MOST_PAINTED = 50_000;

export interface Seen {
  readonly nodes: readonly HTMLElement[];
  /** Unpacked, where all of it was. */
  readonly size?: number | undefined;
  readonly letGo?: () => void;
}

const isText = (start: Uint8Array): boolean => {
  if (start.includes(0)) return false;
  try {
    // Its last letter may be cut.
    new TextDecoder('utf-8', { fatal: true }).decode(start, { stream: true });
    return true;
  } catch {
    return false;
  }
};

const printed = (text: string, name: string): HTMLElement => {
  const code = make('code');
  let plain = '';
  let left = MOST_PAINTED;
  for (const [at, line] of paint(text, languageIn(name, text)).entries()) {
    if (at > 0) plain += '\n';
    for (const [colour, words] of line) {
      if (colour === undefined || left === 0) {
        plain += words;
        continue;
      }
      left -= 1;
      const piece = make('span', undefined, [words]);
      piece.className = colours[colour] ?? '';
      if (plain !== '') code.append(plain);
      code.append(piece);
      plain = '';
    }
  }
  code.append(plain);
  return make('pre', 'heldText', [code]);
};

/** The address of a picture that this browser can draw: by what it is, never anything that could be a page. */
const drawn = async (
  { bytes }: Part,
  mime: string,
  alt: string,
  signal: AbortSignal,
): Promise<Seen | undefined> => {
  const src = URL.createObjectURL(new Blob([bytes], { type: mime }));
  const letGo = (): void => URL.revokeObjectURL(src);
  const still = stillIn(signal);
  const image = make('img', 'heldPicture');
  image.alt = alt;
  try {
    await still(measure(src));
    image.src = src;
    await still(image.decode());
    return { nodes: [image], size: bytes.length, letGo };
  } catch (error) {
    letGo();
    signal.throwIfAborted();
    if (toldIn(error).reason === 'manyPixels') throw error;
    return undefined;
  }
};

const said = (kind: string, words: string, size?: number): Seen => ({
  nodes: [make('div', 'other', [make('p', 'kind', [kind]), make('p', 'note', [words])])],
  size,
});

const ITS_OWN: ReadonlySet<Reason | undefined> = new Set([
  'locked',
  'packing',
  'broken',
  'tooBig',
  'manyPixels',
]);
/** What is wrong with this one file, in its place; anything else is wrong with all of it, or the line. */
export const whyNot = (t: LookTranslator, item: Item, error: unknown): Seen => {
  const { reason, vars } = toldIn(error);
  if (reason === undefined || !ITS_OWN.has(reason)) throw error;
  return said(shownName(item.name), t(`look.why.${reason}`, vars as never));
};

export const lookInto = async (
  t: LookTranslator,
  item: Item,
  signal: AbortSignal,
): Promise<Seen> => {
  const { read } = item;
  if (read === undefined) throw because('broken');
  const name = item.name.slice(item.name.lastIndexOf('/') + 1);
  const part = await read(MAX_FILE_BYTES, signal);
  signal.throwIfAborted();
  const { bytes, end } = part;
  if (bytes.length === 0) {
    // Nothing came, or not even nothing is right.
    if (end !== 'all') throw because('broken');
    return said(t('look.type.empty'), t('look.other.none'), 0);
  }
  const size = end === 'all' ? bytes.length : undefined;
  if (isText(bytes.subarray(0, START))) {
    const text = asSeen(new TextDecoder().decode(bytes, { stream: size === undefined }));
    const words = {
      all: undefined,
      more: t('look.archive.beginning', { size: sized(t.locale, bytes.length) }),
      cut: t('look.archive.rest'),
      damaged: t('look.archive.damaged'),
    }[end];
    const note = words === undefined ? [] : [make('p', 'heldNote', [words])];
    return { nodes: [...note, printed(text, name)], size };
  }
  if (end === 'damaged') throw because('broken');
  const { is, called, mime = '' } = sniff(bytes);
  if (mime.startsWith('image/')) {
    const all = end === 'more' ? await read(MOST_PICTURE, signal) : part;
    if (all.end === 'more') throw because('tooBig', { most: `${MOST_PICTURE / 1024 ** 2} MB` });
    // Behind what was looked at first it can be damaged too.
    if (all.end !== 'all') throw because('broken');
    const seen = await drawn(all, mime, shownName(name), signal);
    if (seen !== undefined) return seen;
  }
  const large = size ?? item.size;
  const words = t('look.other.words');
  return said(
    [t(`look.type.${is}`), called].filter(Boolean).join(', '),
    large === undefined ? words : `${sized(t.locale, large)}. ${words}`,
    size,
  );
};
