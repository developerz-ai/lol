import { afterEach, expect, test } from 'bun:test';
import { createNear } from './near';

const own = globalThis.IntersectionObserver;
afterEach(() => {
  globalThis.IntersectionObserver = own;
});

type Tell = (
  entries: readonly { readonly target: unknown; readonly isIntersecting: boolean }[],
) => void;

/** An observer that a test calls by hand, and what it was asked to watch. */
const watch = () => {
  const watched = new Set<unknown>();
  let tell: Tell | undefined;
  globalThis.IntersectionObserver = class {
    constructor(run: Tell) {
      tell = run;
    }
    observe(element: unknown): void {
      watched.add(element);
    }
    unobserve(element: unknown): void {
      watched.delete(element);
    }
    disconnect(): void {
      watched.clear();
    }
  } as unknown as typeof IntersectionObserver;
  return {
    watched,
    tell: (target: unknown, isIntersecting = true) => tell?.([{ target, isIntersecting }]),
  };
};
const part = (name: string): Element => ({ name }) as unknown as Element;

test('a part is told once that it is near, whether it came before the page or after it', () => {
  const { watched, tell } = watch();
  const near = createNear();
  const [early, late, view] = [part('early'), part('late'), part('view')];
  const seen: string[] = [];
  near.wait(early, () => seen.push('early'));
  const stop = near.within(view);
  near.wait(late, () => seen.push('late'));
  expect([...watched]).toEqual([early, late]);
  tell(early, false);
  expect(seen).toEqual([]);
  tell(early);
  tell(early);
  expect([seen, [...watched]]).toEqual([['early'], [late]]);
  stop();
  expect(watched.size).toBe(0);
});

test('a part that is gone is not waited for', () => {
  const { watched, tell } = watch();
  const near = createNear();
  near.within(part('view'));
  const gone = part('gone');
  const seen: string[] = [];
  near.wait(gone, () => seen.push('gone'))();
  tell(gone);
  expect([seen, watched.size]).toEqual([[], 0]);
});

test('where nobody can tell what is near, all of it is', () => {
  Reflect.deleteProperty(globalThis, 'IntersectionObserver');
  const near = createNear();
  const seen: string[] = [];
  const forget = near.wait(part('a'), () => seen.push('a'));
  near.within(part('view'))();
  forget();
  expect(seen).toEqual(['a']);
});
