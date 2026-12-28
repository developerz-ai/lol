// The values of a database as the cells of a grid.
import { bytes as sizeOf } from '../../../parts/format';
import { asSeen } from '../../../parts/from-relay';
import type { Cell } from '../grid/book';
import type { LookTranslator } from '../say';
import type { Sql } from './create';
import type { Far, Field, Value } from './record';

/** Of a piece of SQL that stands in each row for what is not known here. */
const MOST_SQL = 80;

/**
 * As SQLite writes one, with as few digits as say this very number: SQLite itself writes up to 17,
 * other ones in other releases.
 */
export const realOf = (value: number): string => {
  if (!Number.isFinite(value)) return value > 0 ? 'Inf' : '-Inf';
  const [digits = '', power = '0'] = value.toExponential().split('e');
  const isPlain = value === 0 || (Number(power) >= -4 && Number(power) < 17);
  const text = isPlain ? String(value) : digits;
  const whole = text.includes('.') ? text : `${text}.0`;
  if (isPlain) return whole;
  return `${whole}e${power[0]}${power.slice(1).padStart(2, '0')}`;
};

const hexOf = (value: Uint8Array): string =>
  Array.from(value, (byte) => byte.toString(16).padStart(2, '0')).join(' ');

const NONE: Cell = { is: 'none', text: 'NULL' };

export const cellOf = (t: LookTranslator, field: Field | Far): Cell => {
  if (field === 'far') return { is: 'none', text: t('look.database.far') };
  const { value, isCut } = field;
  if (value === null) return NONE;
  if (typeof value === 'bigint') return { is: 'number', text: String(value) };
  if (typeof value === 'number') return { is: 'number', text: realOf(value) };
  // The grid says that there is more, and what is copied has no words of ours in it.
  const cut = isCut && { isCut };
  if (typeof value === 'string') return { text: asSeen(value), ...cut };
  const text = `${sizeOf(t.locale, field.size)}: ${hexOf(value)}`.trim();
  return { is: 'bytes', text, ...cut };
};

export const isSql = (value: Value | Sql): value is Sql =>
  typeof value === 'object' && value !== null && 'sql' in value;

/** The SQL that works it out: what comes of it only SQLite can say. */
export const cellOfSql = ({ sql }: Sql, before = ''): Cell => {
  const text = asSeen(sql).replaceAll(/\s+/g, ' ');
  return {
    is: 'none',
    text: `${before}${text.length > MOST_SQL ? `${text.slice(0, MOST_SQL)}…` : text}`,
  };
};
