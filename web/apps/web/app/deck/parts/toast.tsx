// A line that says that something happened, for what has no place of its own on the page: the
// kit's notices, loaded after it. The list they stand in is there before the first, or a screen
// reader would not read it out.

import type { JSX } from '@solidjs/web';
import type { ToastStore } from '@ultimat3/ui';
import { createContext, createSignal, onCleanup, onSettled, Show, useContext } from 'solid-js';
import { problemOf } from '../store/error';
import { isUnloaded, loadOver, whenIdle } from './later';
import { useT } from './text';
import styles from './toast.module.scss';

export interface Toasts {
  /** Something went well: a fact, past tense. */
  say(text: string, action?: { readonly label: string; readonly run: () => void }): void;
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
  const [region, setRegion] = createSignal<
    { readonly part: Over; readonly store: ToastStore } | undefined
  >();
  /** What is to be said while the kit's script cannot be had: in plain, one at a time. */
  const [plain, setPlain] = createSignal<string | undefined>();
  let leaving: ReturnType<typeof setTimeout> | undefined;
  const inPlain = (text: string): void => {
    clearTimeout(leaving);
    setPlain(text);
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
  const show = (input: Parameters<ToastStore['show']>[0]): void => {
    void store().then(
      (each) => each.show(input),
      () => inPlain(input.message),
    );
  };
  const toasts: Toasts = {
    say: (message, action) =>
      show({
        message,
        action: action === undefined ? undefined : { label: action.label, onAction: action.run },
      }),
    fail: (error) => {
      const { message, fix } = isUnloaded(error)
        ? { message: t('deck.unloaded.title'), fix: t('deck.unloaded.words') }
        : problemOf(error);
      // It has to be read, and may ask for something.
      show({
        message: fix === undefined ? message : `${message} ${fix}`,
        tone: 'danger',
        dwell: 'long',
      });
    },
  };
  return (
    <ToastContext value={toasts}>
      {props.children}
      <Show when={plain()}>
        {(text) => (
          <p class={styles.plain} role="alert">
            {text()}
          </p>
        )}
      </Show>
      <Show when={region()} keyed>
        {({ part, store }) => <part.ToastsOver store={store} />}
      </Show>
    </ToastContext>
  );
}
