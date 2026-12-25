// Rows by id, each a signal of its own: a push about one server reaches what shows that server,
// and nothing else. The list of ids is a signal beside them, so new numbers never touch a list.
import { type Accessor, createSignal } from 'solid-js';

export interface Cell<T> {
  readonly read: Accessor<T>;
  readonly write: (value: T) => void;
}

/**
 * A signal of any value: boxed, as a function would be taken for an updater. The store writes from
 * the socket and once while it is made; `ownedWrite` allows the latter.
 */
export const createCell = <T>(first: T): Cell<T> => {
  const [read, write] = createSignal<{ readonly value: T }>(
    { value: first },
    { ownedWrite: true, equals: (a, b) => a.value === b.value },
  );
  return { read: () => read().value, write: (value) => void write({ value }) };
};

export interface Table<T> {
  /** Tracked: also for an id that is not there yet. */
  get(id: string): T | undefined;
  /** As it is now, not tracked. */
  peek(id: string): T | undefined;
  values(): readonly T[];
  put(id: string, value: T): void;
  drop(id: string): void;
  /** Tracked: changes when `shape` of a row does, or a row comes or goes. */
  watch(): void;
}

/** `shape`: what of a row decides where it stands in the lists. */
export const createTable = <T>(shape: (value: T) => string): Table<T> => {
  const rows = new Map<string, Cell<T | undefined>>();
  const now = new Map<string, T>();
  const shapes = new Map<string, string>();
  const version = createCell(0);
  let count = 0;
  const changed = (): void => {
    count += 1;
    version.write(count);
  };
  const row = (id: string): Cell<T | undefined> => {
    const known = rows.get(id);
    if (known !== undefined) return known;
    const made = createCell(now.get(id));
    rows.set(id, made);
    return made;
  };
  return {
    get: (id) => row(id).read(),
    peek: (id) => now.get(id),
    values: () => [...now.values()],
    put: (id, value) => {
      now.set(id, value);
      row(id).write(value);
      const next = shape(value);
      if (shapes.get(id) === next) return;
      shapes.set(id, next);
      changed();
    },
    drop: (id) => {
      if (!now.delete(id)) return;
      shapes.delete(id);
      row(id).write(undefined);
      changed();
    },
    watch: () => void version.read(),
  };
};

/** For `equals` of a memo: the same ids in the same order is no change. */
export const sameList = (a: readonly string[], b: readonly string[]): boolean =>
  a.length === b.length && a.every((id, at) => id === b[at]);
