// A line that says that something happened, for what has no place of its own on the page: the
// kit's notices, loaded after it. The list they stand in is there before the first, or a screen
// reader would not read it out.

import type { JSX } from '@solidjs/web';
import type { ToastStore } from '@ultimat3/ui';
import { createContext, createSignal, onCleanup, onSettled, Show, useContext } from 'solid-js';
import { problemOf } from '../store/error';
import { Button } from './button';
import { isUnloaded, loadOver, whenIdle } from './later';
import { useRenew } from './renew';
import { useT } from './text';
import styles from './toast.module.scss';

interface Action {
  readonly label: string;
  readonly run: () => void;
}

interface Notice {
  readonly message: string;
  readonly action?: Action | undefined;
}

export interface Toasts {
  /** Something went well: a fact, past tense. */
  say(text: string, action?: Action): void;
  /** It stays until it is pressed or put away. */
  keep(text: string, action: Action): void;
  /** Something caught: its own words, and what to do. */
  fail(error: unknown): void;
}

const ToastContext = createContext<Toasts>();

export const useToast = (): Toasts => useContext(ToastContext);

/** As long as the kit's `long`. */
const PLAIN_MS = 8000;

type Over = Awaited<ReturnType<typeof loadOver>>;

export function ToastRegion(props: { readonly children: JSX.Element }): JSX.Element {
  const t = useT();
  const renews = useRenew();
  const [region, setRegion] = createSignal<
    { readonly part: Over; readonly store: ToastStore } | undefined
  >();
  /** What is to be said while the kit's script cannot be had: in plain, one at a time. */
  const [plain, setPlain] = createSignal<Notice | undefined>();
  let leaving: ReturnType<typeof setTimeout> | undefined;
  const inPlain = (notice: Notice): void => {
    clearTimeout(leaving);
    setPlain(notice);
    leaving = setTimeout(() => setPlain(undefined), PLAIN_MS);
  };
  let made: Promise<ToastStore> | undefined;
  let live: ToastStore | undefined;
  let gone = false;
  /** Never for a page that was left while it was loading. */
  const present = async (): Promise<Over> => {
    const part = await loadOver();
    return gone ? new Promise(() => undefined) : part;
  };
  const store = (): Promise<ToastStore> => {
    made ??= present().then(
      (part) => {
        const store = part.toastStore();
        live = store;
        setRegion({ part, store });
        return store;
      },
      (error: unknown) => {
        made = undefined;
        throw error;
      },
    );
    return made;
  };
  const nobody = (): void => undefined;
  onSettled(() => whenIdle(() => void store().catch(nobody)));
  onCleanup(() => {
    gone = true;
    live?.stop();
    clearTimeout(leaving);
  });
  const show = (
    { message, action }: Notice,
    how: Partial<Parameters<ToastStore['show']>[0]> = {},
  ): void => {
    void store().then(
      (each) =>
        each.show({
          ...how,
          message,
          action: action === undefined ? undefined : { label: action.label, onAction: action.run },
        }),
      () => inPlain({ message, action }),
    );
  };
  const toasts: Toasts = {
    say: (message, action) => show({ message, action }),
    keep: (message, action) => show({ message, action }, { dwell: 'sticky' }),
    fail: (error) => {
      const isMissing = isUnloaded(error);
      if (isMissing && renews()) return;
      const { message, fix } = isMissing
        ? { message: t('deck.unloaded.title'), fix: t('deck.unloaded.words') }
        : problemOf(error);
      const action = isMissing
        ? { label: t('deck.reload'), run: () => location.reload() }
        : undefined;
      // It has to be read, and may ask for something.
      show(
        { message: fix === undefined ? message : `${message} ${fix}`, action },
        { tone: 'danger', dwell: 'long' },
      );
    },
  };
  return (
    <ToastContext value={toasts}>
      {props.children}
      <Show when={plain()}>
        {(notice) => (
          <div class={styles.plain}>
            <p role="alert">{notice().message}</p>
            <Show when={notice().action}>
              {(action) => (
                <Button small onClick={() => action().run()}>
                  {action().label}
                </Button>
              )}
            </Show>
          </div>
        )}
      </Show>
      <Show when={region()} keyed>
        {({ part, store }) => <part.ToastsOver store={store} />}
      </Show>
    </ToastContext>
  );
}
