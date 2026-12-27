// A processor in a few words, as people call it.
import type { Cpu } from '@web/protocol';
import { decimal } from './format';
import type { DeckTranslator } from './text';

/** Without what every one of its kind has in its name. */
export const cpuName = (model: string): string => {
  const short = model
    .replace(/\((?:R|TM|C)\)|\([^)]*\)|@.*$|\bwith .*$|^\d+th Gen /gi, ' ')
    .replace(/\b(?:CPU|Processor|\d+-Core)\b/gi, ' ')
    .replace(/\s+/g, ' ')
    .trim();
  return short === '' ? model : short;
};

/** `8 cores · 16 threads · 4.4GHz`: threads only where a core has more than one. */
export const cpuSize = (t: DeckTranslator, { cores, threads, mhz }: Cpu): string =>
  [
    t('deck.cpu.cores', { count: cores }),
    threads === cores ? undefined : t('deck.cpu.threads', { count: threads }),
    mhz === null ? undefined : `${decimal(t.locale, mhz / 1000)}GHz`,
  ]
    .filter((part) => part !== undefined)
    .join(' · ');
