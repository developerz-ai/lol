// What makes one text out of another, as one piece: the painter looks at nothing else again, and
// the field is given no more than that, so that its own undo takes back just this.

/** From `from` on one has the text up to `was`, the other that up to `now`; the rest they share. */
export interface Change {
  readonly from: number;
  readonly was: number;
  readonly now: number;
}

/** The first half of a sign that is written with two. */
const isHalf = (text: string, at: number): boolean => (text.charCodeAt(at) & 0xfc00) === 0xd800;

export const changeOf = (was: string, now: string): Change => {
  const most = Math.min(was.length, now.length);
  let from = 0;
  while (from < most && was.charCodeAt(from) === now.charCodeAt(from)) from += 1;
  if (from > 0 && isHalf(now, from - 1)) from -= 1;
  let end = 0;
  while (
    end < most - from &&
    was.charCodeAt(was.length - 1 - end) === now.charCodeAt(now.length - 1 - end)
  ) {
    end += 1;
  }
  if (end > 0 && isHalf(now, now.length - end - 1)) end -= 1;
  return { from, was: was.length - end, now: now.length - end };
};
