// Where a link in a document of a server leads: into itself, or to another file there.
import { besideOf } from '../source';

export interface Lead {
  readonly path?: string;
  readonly line?: number;
  /** In the same document, as its address is written. */
  readonly heading?: string;
}

const decoded = (text: string): string => {
  try {
    return decodeURIComponent(text);
  } catch {
    return text;
  }
};

/**
 * `undefined`: nowhere here. What begins with `/` is of a site or of a repository, and nobody knows
 * of which; a folder has nothing to show.
 */
export const leads = (from: string, href: string): Lead | undefined => {
  if (/^[a-z][a-z\d+.-]*:|^\//i.test(href)) return undefined;
  const [, way = '', mark = ''] = /^([^?#]*)(?:\?[^#]*)?(?:#(.*))?$/.exec(href) ?? [];
  if (way === '') return mark === '' ? undefined : { heading: decoded(mark).toLowerCase() };
  if (/(?:^|\/)\.{0,2}$/.test(way)) return undefined;
  const line = /^L(\d+)/.exec(mark)?.[1];
  const path = besideOf(from, decoded(way));
  return line === undefined ? { path } : { path, line: Number(line) };
};

/** The address of each heading in turn, as GitHub makes them. */
export const slugs = (): ((words: string) => string) => {
  const used = new Map<string, number>();
  return (words) => {
    const slug = words
      .trim()
      .toLowerCase()
      .replace(/[^\p{L}\p{N}\p{M}\s_-]/gu, '')
      .replace(/\s/g, '-');
    let mine = slug;
    for (let next = used.get(slug) ?? 0; used.has(mine); mine = `${slug}-${next}`) {
      next += 1;
      used.set(slug, next);
    }
    used.set(mine, 0);
    return mine;
  };
};
