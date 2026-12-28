// What a font says of itself: its names, how heavy it is, and what of it can be moved.
// https://learn.microsoft.com/typography/opentype/spec/name, …/os2, …/head, …/maxp and …/fvar
import { asSeen } from '../../../parts/from-relay';
import { type Runs, runsIn } from './letters';
import type { Tables, Tag } from './tables';

/** Of a font that has many looks in one: `wght`, from 100 to 900. */
export interface Axis {
  /** As a style sheet calls it. */
  readonly tag: string;
  readonly name: string;
  readonly least: number;
  readonly normal: number;
  readonly most: number;
}

export interface About {
  readonly family?: string | undefined;
  readonly style?: string | undefined;
  readonly weight?: number | undefined;
  readonly version?: string | undefined;
  readonly glyphs?: number | undefined;
  readonly axes: readonly Axis[];
  /** Its letters, where a table that is read here tells them. */
  readonly runs?: Runs | undefined;
  /** Something in it leads nowhere, so that not all it says is here. */
  readonly isCut: boolean;
}

/** Of a name, in bytes; a licence can be a name, and is none of these. */
const MOST_NAME = 512;
/** Those made by hand have fifteen at most. */
const MOST_AXES = 64;
/** What is read of each, in bytes. */
const AXIS = 20;
/** Not to be shown to people, says the font. */
const HIDDEN = 1;

interface Name {
  readonly rank: number;
  readonly at: number;
  readonly length: number;
  readonly encoding: 'utf-16be' | 'macintosh';
}

const ENGLISH = 9;
const AMERICAN = 0x409;
const rankOf = (platform: number, language: number): number => {
  if (platform !== 3) return 2;
  if (language === AMERICAN) return 4;
  return (language & 0x3ff) === ENGLISH ? 3 : 1;
};

type NameOf = (id: number) => string | undefined;

/** The best of each, found in one go: a name by its number, in English where it is there. */
const namesIn = (table: DataView, cut: () => void): NameOf => {
  const all = new Map<number, Name>();
  const count = table.getUint16(2);
  const texts = table.getUint16(4);
  for (let nth = 0; nth < count; nth += 1) {
    const field = (number: number): number => table.getUint16(6 + nth * 12 + number * 2);
    const [platform, encoding, language, id] = [field(0), field(1), field(2), field(3)];
    const isMac = platform === 1 && encoding === 0 && language === 0;
    if (!isMac && platform !== 0 && platform !== 3) continue;
    const rank = rankOf(platform, language);
    if (rank <= (all.get(id)?.rank ?? 0)) continue;
    const [length, at] = [field(4), texts + field(5)];
    if (at + length > table.byteLength) cut();
    else all.set(id, { rank, at, length, encoding: isMac ? 'macintosh' : 'utf-16be' });
  }
  return (id) => {
    const name = all.get(id);
    if (name === undefined) return undefined;
    const isLong = name.length > MOST_NAME;
    const bytes = new Uint8Array(
      table.buffer as ArrayBuffer,
      table.byteOffset + name.at,
      isLong ? MOST_NAME : name.length,
    );
    const text = asSeen(new TextDecoder(name.encoding).decode(bytes)).replace(/\s+/g, ' ').trim();
    return text === '' ? undefined : text + (isLong ? '…' : '');
  };
};

/** Whole numbers and their parts of 65536. */
const fixed = (table: DataView, at: number): number => table.getInt32(at) / 65536;
const rounded = (value: number): number => Math.round(value * 1000) / 1000;

const axesIn = (table: DataView, cut: () => void, nameOf: NameOf): readonly Axis[] => {
  const [first = 0, count = 0, size = 0] = [4, 8, 10].map((at) => table.getUint16(at));
  if (count > MOST_AXES || size < AXIS) {
    cut();
    return [];
  }
  return Array.from({ length: count }, (_, nth): Axis | undefined => {
    const at = first + nth * size;
    const tag = String.fromCharCode(...[0, 1, 2, 3].map((byte) => table.getUint8(at + byte)));
    // Not rounded: a short one would have no length.
    const [least = 0, normal = 0, most = 0] = [4, 8, 12].map((part) => fixed(table, at + part));
    const isShown = (table.getUint16(at + 16) & HIDDEN) === 0;
    // It becomes part of a style, so it is held to its shape.
    if (!isShown || !/^[A-Za-z][\w ]{3}$/.test(tag)) return undefined;
    if (!(least <= normal && normal <= most && least < most)) return undefined;
    return { tag, name: nameOf(table.getUint16(at + 18)) ?? tag, least, normal, most };
  }).filter((axis) => axis !== undefined);
};

export const aboutOf = ({ of }: Pick<Tables, 'of'>): About => {
  let isCut = false;
  const cut = (): void => {
    isCut = true;
  };
  /** What a table says; one that leads out of itself says nothing, and the others still do. */
  const told = <T>(tag: Tag, read: (table: DataView, cut: () => void) => T): T | undefined => {
    const table = of.get(tag);
    if (table === undefined) return undefined;
    try {
      return read(table, cut);
    } catch (error) {
      if (!(error instanceof RangeError)) throw error;
      cut();
      return undefined;
    }
  };
  const nameOf = told('name', namesIn) ?? (() => undefined);
  const glyphs = told('maxp', (table) => table.getUint16(4));
  const revision = told('head', (table) => rounded(fixed(table, 4)));
  const weight = told('OS/2', (table) => table.getUint16(4));
  return {
    family: nameOf(16) ?? nameOf(1),
    style: nameOf(17) ?? nameOf(2),
    weight: weight === 0 ? undefined : weight,
    version: nameOf(5)?.replace(/^version /i, '') ?? revision?.toString(),
    glyphs,
    axes: told('fvar', (table) => axesIn(table, cut, nameOf)) ?? [],
    runs: told('cmap', (table) => runsIn(table, glyphs)),
    isCut,
  };
};
