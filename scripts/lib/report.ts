// What bin/doctor found: one line a finding, in sections, and what --prune is about to delete.

import type { Runner } from './exec';
import { removeTree } from './run-tmp';

export const DAY_MS = 86_400_000;

export interface Report {
  readonly lines: string[];
  fixes: number;
  /** Said at once, not with the report: what is deleted next. */
  readonly say: (text: string) => void;
}

export const report = (say: Report['say']): Report => ({ lines: [], fixes: 0, say });

export const ok = (r: Report, text: string): void => void r.lines.push(`  ok    ${text}`);
export const note = (r: Report, text: string): void => void r.lines.push(`  note  ${text}`);
export const fix = (r: Report, text: string): void => {
  r.lines.push(`  FIX   ${text}`);
  r.fixes += 1;
};

/** A file or directory nobody needs, by what is known of it. */
export interface Leftover {
  readonly path: string;
  readonly kib: number;
  /** Since it was last used. */
  readonly ageMs: number;
}

export const mib = (kib: number): string => (kib < 1024 ? `${kib}K` : `${Math.round(kib / 1024)}M`);

export const total = (list: readonly Leftover[]): string =>
  mib(list.reduce((sum, l) => sum + l.kib, 0));

const days = (l: Leftover): string => {
  const n = Math.floor(l.ageMs / DAY_MS);
  return `${n} day${n === 1 ? '' : 's'} old`;
};

/** Each path of `ages` with its size; one that is gone by now is left out. */
export async function measured(
  run: Runner,
  ages: ReadonlyMap<string, number>,
): Promise<Leftover[]> {
  if (ages.size === 0) return [];
  const { stdout } = await run(['du', '-s', '-k', ...ages.keys()]);
  return stdout.split('\n').flatMap((line) => {
    const [kib = '', path = ''] = line.split('\t');
    const ageMs = ages.get(path);
    return ageMs === undefined ? [] : [{ path, kib: Number(kib), ageMs }];
  });
}

/** More of them are a number. */
const SHOWN = 5;

const each = (l: Leftover): string => `${l.path} (${mib(l.kib)}, ${days(l)})`;

/** Their size, then the first of them a line each. */
export const listed = (list: readonly Leftover[]): string =>
  [
    `, ${total(list)}:`,
    ...list.slice(0, SHOWN).map(each),
    ...(list.length > SHOWN ? [`and ${list.length - SHOWN} more`] : []),
  ].join('\n        ');

/** With `prune` each is named, with its size and age, and then removed; without, only listed. */
export function dispose(r: Report, what: string, list: readonly Leftover[], prune: boolean): void {
  if (list.length === 0) return;
  if (!prune) {
    note(r, `${list.length} ${what} (bin/doctor --prune)${listed(list)}`);
    return;
  }
  for (const l of list) {
    r.say(`removing ${each(l)}`);
    removeTree(l.path);
  }
  note(r, `removed ${list.length} ${what}, ${total(list)}`);
}
