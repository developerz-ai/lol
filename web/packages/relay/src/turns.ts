// So many jobs at a time, the others wait: what one member asks for at once is not all done at once.
export type Turns = <T>(job: () => Promise<T>, now?: 'first') => Promise<T>;

/** `first` goes before what waits already: a person looks at that one. */
export const turns = (most: number): Turns => {
  const waiting: (() => void)[] = [];
  let busy = 0;
  return async (job, now) => {
    if (busy < most) busy += 1;
    else {
      await new Promise<void>((go) => {
        if (now === 'first') waiting.unshift(go);
        else waiting.push(go);
      });
    }
    try {
      return await job();
    } finally {
      // The place is handed on, so that nobody gets in between.
      const next = waiting.shift();
      if (next === undefined) busy -= 1;
      else next();
    }
  };
};
