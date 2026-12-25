// What is not on the first picture: fetched when it is asked for, and all of it as soon as the
// page stands and has nothing to do, so that the first ⌘K does not wait for a satellite. The
// service worker keeps the files, so without a network they are there too.
import { defineError } from '@ultimat3/core/page';
import { lazy, onSettled } from 'solid-js';

const PartMissing = defineError({
  code: 'X_LOL_PART_MISSING',
  title: 'A part of the deck is not there',
  offSocket: true,
  cause: () => 'nobody has said where the menus and dialogs are loaded from',
  fix: () =>
    "call setOver(() => import('./parts/over')) where the deck begins, as app/deck/app.tsx does",
});

const PartUnloaded = defineError({
  code: 'X_LOL_PART_UNLOADED',
  title: 'A part of the deck did not load',
  offSocket: true,
  cause: () => 'its script did not come: no network, or a newer deck has taken its place',
  fix: () => 'call location.reload(): it fetches the deck that is there now',
});

const unloaded = (sourceError: unknown) => new PartUnloaded(undefined, { sourceError });

/** Nothing is wrong with what a relay sent: it is a script that did not come. */
export const isUnloaded = (error: unknown): boolean => error instanceof PartUnloaded;

type Load<M> = () => Promise<M>;

/** The component `name` of a file that is loaded when it is first drawn, or by `ahead`. */
export const part = <M extends Record<string, unknown>, K extends keyof M & string>(
  load: Load<M>,
  name: K,
) =>
  lazy(
    async () => {
      try {
        return await load();
      } catch (error) {
        throw isUnloaded(error) ? error : unloaded(error);
      }
    },
    { export: name },
  );

/** One fetch for everybody who asks; one that failed is tried again by the next. */
export const once = <M>(load: Load<M>): Load<M> => {
  let asked: Promise<M> | undefined;
  return () => {
    asked ??= load().catch((error: unknown) => {
      asked = undefined;
      throw unloaded(error);
    });
    return asked;
  };
};

type Over = typeof import('./over');
let over: Load<Over> | undefined;

/**
 * Menu, dialogs and notices: one chunk, they share most of their code. Its `import()` stands in
 * `app.tsx`: this module is in the chunk that all pages share and `over.tsx` imports from, and the
 * island build refuses two chunks that name each other.
 */
export const setOver = (load: Load<Over>): void => {
  over = once(load);
};
export const loadOver: Load<Over> = async () => {
  if (over === undefined) throw new PartMissing();
  return over();
};

/** Runs when the browser has nothing better to do; answers how to call it off. */
export const whenIdle = (run: () => void): (() => void) => {
  // Not in Safari.
  if (typeof requestIdleCallback !== 'function') {
    const timer = setTimeout(run, 200);
    return () => clearTimeout(timer);
  }
  const id = requestIdleCallback(run, { timeout: 5000 });
  return () => cancelIdleCallback(id);
};

interface Later {
  readonly preload: () => Promise<unknown>;
}

/** For the body of a component: what is one key away from it is there before it is pressed. */
export const ahead = (...parts: readonly Later[]): void => {
  // One that does not come is asked for again, and said, by who opens it.
  const nobody = (): void => undefined;
  onSettled(() =>
    whenIdle(() => {
      for (const part of parts) part.preload().catch(nobody);
    }),
  );
};
