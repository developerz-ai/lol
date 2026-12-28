// What a viewer waits for. Its window may be closed meanwhile, and nothing that comes after may begin
// then: no worker, no player. So each wait ends there, also one that would have no end.

export type Still = <T>(work: Promise<T>) => Promise<T>;

export const stillIn =
  (signal: AbortSignal): Still =>
  (work) =>
    new Promise((resolve, reject) => {
      const end = (): void => reject(signal.reason);
      if (signal.aborted) end();
      signal.addEventListener('abort', end, { once: true });
      work.then(resolve, reject).finally(() => signal.removeEventListener('abort', end));
    });
