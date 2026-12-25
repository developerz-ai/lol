// What lies over the page, drawn by the kit: one chunk of the script, loaded by `later.ts`. The
// parts of the deck that use it are `menu.tsx`, `sheet.tsx` and `toast.tsx`.

import type { JSX } from '@solidjs/web';
import {
  ConfirmDialog,
  Dialog,
  Drawer,
  type IconGlyph,
  Menu as KitMenu,
  Toaster,
  type ToastStore,
  toastStore,
} from '@ultimat3/ui';
import { createSignal, flush, onCleanup, onSettled } from 'solid-js';
import { problemOf } from '../store/error';
import { IconButton } from './button';
import type { MenuProps } from './menu';
import menu from './menu.module.scss';
import type { ConfirmProps, SheetProps } from './sheet';
import sheet from './sheet.module.scss';
import { useT } from './text';
import toast from './toast.module.scss';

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

/** As the stylesheet's `respond-down(md)`: a phone, or a window as narrow. */
const NARROW = '(width < 48rem)';

/**
 * Closes the dialog in it when it is taken away: only then does the browser give the focus back to
 * who opened it, and "Back" takes a sheet away without a word.
 */
const closedOnLeaving = (): ((el: HTMLElement) => void) => {
  let around: HTMLElement | undefined;
  onCleanup(() => around?.querySelector('dialog')?.close());
  return (el) => {
    around = el;
  };
};

export function SheetOver(props: SheetProps): JSX.Element {
  // Read once: a dialog that turned into a drawer would lose what is typed in it.
  const { matches: narrow } = matchMedia(NARROW);
  return (
    <span class={sheet.around} ref={closedOnLeaving()}>
      {narrow ? (
        <Drawer
          open
          side="block-end"
          size="auto"
          class={sheet.drawer}
          title={props.title}
          footer={props.footer}
          onClose={() => props.onClose()}
        >
          {props.children}
        </Drawer>
      ) : (
        <Dialog
          open
          class={props.broad === true ? `${sheet.dialog} ${sheet.broad}` : sheet.dialog}
          title={props.title}
          footer={props.footer}
          onClose={() => props.onClose()}
        >
          {props.children}
        </Dialog>
      )}
    </span>
  );
}

/**
 * The kit's is opened by a button of its own and does not say when it closes. Here it is a menu
 * that opens it: that button is not shown, and the dialog's own events do the rest.
 */
export function ConfirmOver(props: ConfirmProps): JSX.Element {
  const t = useT();
  const closed = closedOnLeaving();
  let around: HTMLElement | undefined;
  onSettled(() => {
    const dialog = around?.querySelector('dialog');
    const answered = (): void => props.onClose();
    dialog?.addEventListener('close', answered);
    dialog?.showModal();
    return () => dialog?.removeEventListener('close', answered);
  });
  return (
    <span
      class={sheet.confirm}
      ref={(el) => {
        around = el;
        closed(el);
      }}
    >
      <ConfirmDialog
        title={props.title}
        consequence={props.children}
        trigger={props.action}
        confirmLabel={props.action}
        cancelLabel={t('deck.keep')}
        onConfirm={async () => {
          try {
            await props.onConfirm();
            return undefined;
          } catch (error) {
            const { message, fix } = problemOf(error);
            return fix === undefined ? message : `${message} ${fix}`;
          }
        }}
      />
    </span>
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
