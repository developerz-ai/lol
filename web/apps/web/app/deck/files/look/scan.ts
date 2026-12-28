// A file that somebody else wrote is read on the thread of the page. So what looks through it goes
// from its first letter to its last once: a pattern that begins anew at each sign, and goes on to the
// end each time, needs hours for a few megabytes of that sign. `worst.test.ts` holds each to it.

/** How often `sign` stands in it; it is not counted further than `most`. */
export const countOf = (text: string, sign: string, most = Infinity): number => {
  let count = 0;
  for (let at = text.indexOf(sign); at >= 0 && count < most; at = text.indexOf(sign, at + 1)) {
    count += 1;
  }
  return count;
};

/** What is no element, from its first signs to its last. */
const OTHERS = [
  ['<!--', '-->'],
  ['<![CDATA[', ']]>'],
  ['<?', '?>'],
  ['<!', '>'],
] as const;

/**
 * Whether more than `most` elements stand in each other. A browser goes up through all that are around
 * one for each that it reads: 5000 of them, and a file of two megabytes takes half a minute.
 */
export const isDeeper = (xml: string, most: number): boolean => {
  let deep = 0;
  for (let at = xml.indexOf('<'); at >= 0; at = xml.indexOf('<', at)) {
    const other = OTHERS.find(([start]) => xml.startsWith(start, at));
    if (other !== undefined) {
      const [start, end] = other;
      const last = xml.indexOf(end, at + start.length);
      if (last < 0) return false;
      at = last + end.length;
    } else if (xml[at + 1] === '/') {
      deep = Math.max(0, deep - 1);
      at += 1;
    } else {
      let quote = '';
      for (at += 1; at < xml.length && (quote !== '' || xml[at] !== '>'); at += 1) {
        const sign = xml[at] ?? '';
        if (sign === quote) quote = '';
        else if (quote === '' && (sign === '"' || sign === "'")) quote = sign;
      }
      if (xml[at - 1] !== '/') deep += 1;
      if (deep > most) return true;
    }
  }
  return false;
};
