// Parts of a long page that are drawn when they are about to be seen. Until then their text stands
// there as it is, to be searched and copied: a large change has more colours than a page can take.

export interface Near {
  /** Runs it once the element is near, or at once where nobody can tell. Gives the way to forget it. */
  wait(element: Element, run: () => void): () => void;
  /** This is what scrolls. From here on it is watched, until the returned function is called. */
  within(view: Element): () => void;
}

/** So much above and below what is in sight. */
const MARGIN = '600px 0px';

export const createNear = (): Near => {
  const waiting = new Map<Element, () => void>();
  let observer: IntersectionObserver | undefined;
  return {
    wait: (element, run) => {
      if (typeof IntersectionObserver !== 'function') {
        run();
        return () => undefined;
      }
      waiting.set(element, run);
      observer?.observe(element);
      return () => {
        waiting.delete(element);
        observer?.unobserve(element);
      };
    },
    within: (view) => {
      if (typeof IntersectionObserver !== 'function') return () => undefined;
      const seen = (entries: readonly IntersectionObserverEntry[]): void => {
        for (const { target, isIntersecting } of entries) {
          if (!isIntersecting) continue;
          observer?.unobserve(target);
          waiting.get(target)?.();
          waiting.delete(target);
        }
      };
      observer = new IntersectionObserver(seen, { root: view, rootMargin: MARGIN });
      for (const element of waiting.keys()) observer.observe(element);
      return () => observer?.disconnect();
    },
  };
};
