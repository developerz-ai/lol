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
