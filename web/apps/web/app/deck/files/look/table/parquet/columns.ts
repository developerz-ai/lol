// The columns of a Parquet file by its schema, which is a tree: what stands in something else that is
// there once is a column as well, `address.city`; what stands in a list or a map is none.
import { asSeen } from '../../../../parts/from-relay';
import { because } from '../../errors';
import { cut } from '../../grid/text';
import {
  type Element,
  FIXED,
  INT96,
  type Meaning,
  OPTIONAL,
  PHYSICAL,
  REPEATED,
  REQUIRED,
} from './footer';

/** Of a column whose values can be shown. */
export interface Flat {
  /** Its place among the parts of a group of rows. */
  readonly at: number;
  readonly physical: number;
  readonly length: number;
  readonly meaning: Meaning | undefined;
  /** How many of those it stands in, and it itself, may be missing. */
  readonly levels: number;
}

export interface Column {
  readonly name: string;
  readonly type: string;
  /** Where in each group of rows its values are, or the first ones of a list. */
  readonly at: number;
  /** `undefined`: one of many values a row. */
  readonly flat?: Flat;
}

interface Node {
  readonly element: Element;
  readonly children: readonly Node[];
  /** So many columns without others stand before it. */
  readonly at: number;
}

const MOST_DEEP = 64;
const MOST_NAME = 200;
/** Of a type: a list of things that have a hundred parts each is told by the first ones. */
const MOST_PARTS = 20;

const treeOf = (elements: readonly Element[]): Node => {
  let [next, leaves] = [0, 0];
  const read = (deep: number): Node => {
    const element = elements[next];
    if (element === undefined || deep > MOST_DEEP) throw because('broken');
    const { repetition = -1, physical, length, children: many } = element;
    const isSaid = deep === 0 || [REQUIRED, OPTIONAL, REPEATED].includes(repetition);
    if (!isSaid || many < 0 || (physical === FIXED && length <= 0)) throw because('broken');
    next += 1;
    const at = leaves;
    if (physical !== undefined) {
      if (PHYSICAL[physical] === undefined) throw because('broken');
      leaves += 1;
      return { element, at, children: [] };
    }
    const children: Node[] = [];
    for (let nth = 0; nth < many; nth += 1) children.push(read(deep + 1));
    return { element, at, children };
  };
  const root = read(0);
  if (root.element.physical !== undefined || next !== elements.length) throw because('broken');
  return root;
};

const SECONDS: Readonly<Record<number, string>> = { 3: 'ms', 6: 'µs', 9: 'ns' };

const plainType = ({ physical = 0, length, meaning }: Element): string => {
  const { is, places = 0, digits = 0, bits = 0, isSigned, isUtc } = meaning ?? {};
  switch (is) {
    case 'text':
      return 'string';
    case 'decimal':
      return `decimal(${digits}, ${places})`;
    case 'time':
    case 'timestamp':
      return `${is}(${SECONDS[places] ?? '?'}${isUtc === true ? ', UTC' : ''})`;
    case 'whole':
      return `${isSigned === true ? '' : 'u'}int${bits}`;
    case 'half':
      return 'float16';
    case 'date':
    case 'uuid':
      return is;
    default:
      if (physical === INT96) return 'timestamp(ns)';
      return physical === FIXED ? `fixed(${length})` : (PHYSICAL[physical] ?? '');
  }
};

const named = (text: string): string => asSeen(cut(text, MOST_NAME));
const short = (text: string): string => (text.length > MOST_NAME ? `${named(text)}…` : text);

/** As the programs that work with such files write it: `list<struct<name: string, count: int32>>`. */
const typeOf = ({ element, children }: Node, isOne = false): string => {
  const { meaning, physical, repetition } = element;
  if (repetition === REPEATED && !isOne)
    return short(`list<${typeOf({ element, children, at: 0 }, true)}>`);
  if (physical !== undefined) return plainType(element);
  const [inside] = children;
  if ((meaning?.is === 'list' || meaning?.is === 'map') && children.length === 1 && inside) {
    // What is repeated has the values in it, or is one itself, as it was before there was a rule.
    const { children: values } = inside;
    if (meaning.is === 'map') return short(`map<${values.map((one) => typeOf(one)).join(', ')}>`);
    // By its name all of it can be the value, and also when there can be many of the one part it has.
    const { name } = inside.element;
    const isOwn = name === 'array' || name === `${element.name}_tuple`;
    const [value = inside] = values.length === 1 && !isOwn ? values : [];
    const isMany = value !== inside && value.element.repetition === REPEATED;
    return short(`list<${typeOf(isMany ? inside : value, true)}>`);
  }
  const parts = children
    .slice(0, MOST_PARTS)
    .map((child) => `${named(child.element.name)}: ${typeOf(child)}`);
  return short(`struct<${parts.join(', ')}${children.length > MOST_PARTS ? ', …' : ''}>`);
};

export const columnsOf = (elements: readonly Element[]): readonly Column[] => {
  const columns: Column[] = [];
  /** `within`: what is meant by the one it stands in, where that is not known. */
  const add = (node: Node, before: string, above: number, within?: Meaning): void => {
    const { element, children, at } = node;
    const { physical, length, meaning = within, repetition } = element;
    const name = short(before + named(element.name));
    const levels = above + (repetition === OPTIONAL ? 1 : 0);
    const isMany = repetition === REPEATED || meaning?.is === 'list' || meaning?.is === 'map';
    if (isMany || (physical === undefined && children.length === 0)) {
      columns.push({ name, at, type: typeOf(node) });
    } else if (physical === undefined) {
      const unknown = meaning?.is === 'bytes' ? meaning : undefined;
      for (const child of children) add(child, `${name}.`, levels, unknown);
    } else {
      const flat = { at, physical, length, meaning, levels };
      columns.push({ name, at, type: typeOf(node), flat });
    }
  };
  for (const child of treeOf(elements).children) add(child, '', 0);
  return columns;
};
