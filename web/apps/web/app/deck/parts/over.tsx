// What lies over the page, drawn by the kit: one chunk of the script, loaded by `later.ts`. The
// parts of the deck that use it are `menu.tsx`, `sheet.tsx` and `toast.tsx`.

import type { JSX } from '@solidjs/web';
import {
  Dialog,
  type IconGlyph,
  Menu as KitMenu,
  Toaster,
  type ToastStore,
  toastStore,
} from '@ultimat3/ui';
import type { Problem } from '@web/protocol';
import { createSignal, flush, onSettled, Show, untrack } from 'solid-js';
import { problemOf } from '../store/error';
import { Button, IconButton } from './button';
import type { MenuProps } from './menu';
import menu from './menu.module.scss';
import type { ConfirmProps, SheetProps } from './sheet';
import sheet from './sheet.module.scss';
import { useT } from './text';
import toast from './toast.module.scss';
import { Trouble } from './trouble';

export { toastStore };

export function MenuOver(
  props: MenuProps & {
    readonly icon: IconGlyph;
    /** It was pressed before this was here. */
    readonly open: boolean;
  },
): JSX.Element {
  const [open, setOpen] = createSignal(() => props.open);
  return (
    <KitMenu
      class={menu.menu}
      align="end"
      label={props.label}
      open={open()}
      onOpenChange={setOpen}
      items={props.items.map(({ label, onSelect, danger, disabled }) => ({
        id: label,
        label,
        // Closed first: the dots have the focus again, and what opens now gives it back to them.
        onSelect: () => {
          setOpen(false);
          flush();
          onSelect();
        },
        destructive: danger,
        disabled,
      }))}
      trigger={(control) => (
        <IconButton
          icon={props.icon}
          label={props.label}
          control={control}
          onClick={() => setOpen((was) => !was)}
        />
      )}
    />
  );
}

/**
 * Closes the dialog in it when it is taken away: only then does the browser give the focus back to
 * who opened it, and "Back" takes a sheet away without a word. `focus` has it first.
 */
const closedOnLeaving = (
  focus: string | undefined,
  close: () => void,
): ((el: HTMLElement) => void) => {
  let around: HTMLElement | undefined;
  onSettled(() => {
    if (focus !== undefined) around?.querySelector<HTMLElement>(focus)?.focus();
    // Chrome lets no page refuse an Escape that is the first key after a load: it closes the dialog
    // and says so some letters later. This is its notice before that, and the keys are given on now.
    const dialog = around?.querySelector('dialog');
    dialog?.addEventListener('cancel', (event) => {
      if (event.target === dialog && !event.cancelable) close();
    });
    // Given back here and not in `onCleanup`: whoever gets the focus hears of it within `close()`,
    // and what they write then would be refused as a write of this component.
    return () => dialog?.close();
  });
  return (el) => {
    around = el;
  };
};

export function SheetOver(props: SheetProps): JSX.Element {
  return (
    <span
      class={sheet.around}
      ref={closedOnLeaving(
        untrack(() => props.focus),
        () => props.onClose(),
      )}
    >
      <Dialog
        open
        class={[
          sheet.dialog,
          props.small === true && sheet.small,
          props.wide === true && sheet.wide,
        ]
          .filter(Boolean)
          .join(' ')}
        title={props.title}
        footer={props.footer}
        onClose={() => props.onClose()}
      >
        {props.children}
      </Dialog>
    </span>
  );
}

/** A sheet that asks. */
export function ConfirmOver(props: ConfirmProps): JSX.Element {
  const t = useT();
  const [busy, setBusy] = createSignal(false);
  const [trouble, setTrouble] = createSignal<Problem | undefined>();
  // Not while it runs: a refusal would be told to nobody.
  const close = (): void => {
    if (!busy()) props.onClose();
  };
  const confirm = async (): Promise<void> => {
    setBusy(true);
    setTrouble(undefined);
    try {
      await props.onConfirm();
      props.onClose();
    } catch (error) {
      setTrouble(problemOf(error));
      setBusy(false);
    }
  };
  return (
    <SheetOver
      title={props.title}
      onClose={close}
      // The way out: Enter by mistake takes nothing away.
      focus="footer button"
      small
      footer={
        <>
          <Button onClick={close}>{t('deck.keep')}</Button>
          <Button kind="danger" busy={busy()} onClick={() => void confirm()}>
            {props.action}
          </Button>
        </>
      }
    >
      <p class={sheet.question}>{props.children}</p>
      <Show when={trouble()}>{(why) => <Trouble problem={why()} />}</Show>
    </SheetOver>
  );
}

export function ToastsOver(props: { readonly store: ToastStore }): JSX.Element {
  const t = useT();
  return (
    <Toaster
      store={props.store}
      label={t('deck.notices')}
      placement="block-end-center"
      class={toast.region}
    />
  );
}
