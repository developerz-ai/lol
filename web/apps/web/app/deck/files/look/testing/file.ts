// A file on a server that is none, and a stage to draw it on.
import { lookStrings } from '@web/i18n/look';
import { translatorOf } from '../../../parts/translator';
import type { PartOrWhy } from '../contract';
import { Lane } from '../lane';
import { Source } from '../source';
import { stillIn } from '../still';
import type { Hooks, Stage } from '../viewer';
import { El } from './page';

export interface Asked {
  readonly path: string;
  readonly at: number;
  readonly length: number;
  readonly stamp?: string;
}

/** What a relay would say to `files.bytes`, for these files. */
export const answering = (files: Readonly<Record<string, Uint8Array | string>>) => {
  const asked: Asked[] = [];
  const read = async (
    path: string,
    part: { readonly at: number; readonly length: number; readonly stamp?: string },
  ): Promise<PartOrWhy> => {
    asked.push({ path, ...part });
    const file = files[path];
    if (file === undefined) return { why: { code: 'not_found', message: 'It is not there.' } };
    const bytes = Buffer.from(file as string);
    const stamp = String(bytes.length);
    if (part.stamp !== undefined && part.stamp !== stamp) {
      return { why: { code: 'changed', message: 'It is another one.' } };
    }
    const cut = bytes.subarray(part.at, part.at + part.length);
    return { bytes: cut.toString('base64'), size: bytes.length, stamp };
  };
  return { asked, read };
};

export const aSource = (
  path: string,
  files: Readonly<Record<string, Uint8Array | string>>,
  signal: AbortSignal = new AbortController().signal,
) => {
  const { asked, read } = answering(files);
  return {
    asked,
    // A clock that stands: how large a part is does not hang on how busy the machine is.
    source: new Source(path, {
      read,
      signal,
      lane: new Lane(() => 0),
      wait: async () => undefined,
    }),
  };
};

/** What a viewer said to its frame. */
export interface Told {
  facts: string;
  changes: number;
  readonly links: string[];
  /** What was open, each time it asked to be drawn anew. */
  readonly anew: string[];
  /** Files that were gone to. */
  readonly gone: (readonly [path: string, line: number | undefined])[];
  readonly failures: unknown[];
}

export const t = translatorOf(lookStrings);

export const aStage = (path: string, files: Readonly<Record<string, Uint8Array | string>>) => {
  const closing = new AbortController();
  const { source, asked } = aSource(path, files, closing.signal);
  const el = new El('div');
  const told: Told = { facts: '', changes: 0, links: [], anew: [], gone: [], failures: [] };
  const stage: Stage = {
    el: el as never,
    source,
    signal: closing.signal,
    still: stillIn(closing.signal),
    t,
    percent: (share) => `${Math.round(share * 100)}%`,
    progress: () => undefined,
    facts: (words) => {
      told.facts = words;
    },
    fail: (error) => void told.failures.push(error),
    link: (address) => void told.links.push(address),
    go: (to, line) => void told.gone.push([to, line]),
  };
  const hooks: Hooks = {
    changed: () => {
      told.changes += 1;
    },
    anew: (open) => void told.anew.push(open),
  };
  return { el, stage, hooks, told, asked, close: () => closing.abort() };
};
