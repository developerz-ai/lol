// A link out of a terminal or of what an agent wrote was pressed: where it leads, in full, before
// anything opens. Its text can say something else than its address, and a click that was meant for
// the terminal opens nothing.

import type { JSX } from '@solidjs/web';
import { iconCopy } from '@ultimat3/ui/icons/copy';
import { iconExternalLink } from '@ultimat3/ui/icons/external-link';
import { onSettled } from 'solid-js';
import { Button, LinkButton } from '../parts/button';
import { Sheet } from '../parts/sheet';
import { useT } from '../parts/text';
import { useToast } from '../parts/toast';
import styles from './link-sheet.module.scss';

/** In the sheet, so drawn when that is: the sheet itself is loaded after the page. */
function Address(props: { readonly href: string }): JSX.Element {
  let line: HTMLElement | undefined;
  // Enter opens it.
  onSettled(() => {
    line?.closest('dialog')?.querySelector<HTMLElement>('footer a')?.focus();
  });
  return (
    <p
      class={styles.address}
      ref={(el) => {
        line = el;
      }}
    >
      {props.href}
    </p>
  );
}

export function LinkSheet(props: {
  /** Of a web page. */
  readonly href: string;
  readonly onClose: () => void;
}): JSX.Element {
  const t = useT();
  const toast = useToast();
  const copy = async (): Promise<void> => {
    try {
      await navigator.clipboard.writeText(props.href);
    } catch (error) {
      toast.fail(error); // it stays, to be marked and copied by hand
      return;
    }
    toast.say(t('deck.copied'));
    props.onClose();
  };
  return (
    <Sheet
      title={t('deck.link.title', { host: new URL(props.href).host })}
      onClose={props.onClose}
      footer={
        <>
          <Button onClick={props.onClose}>{t('deck.link.cancel')}</Button>
          <Button icon={iconCopy} onClick={() => void copy()}>
            {t('deck.copy')}
          </Button>
          <LinkButton
            away
            kind="primary"
            icon={iconExternalLink}
            href={props.href}
            onClick={props.onClose}
          >
            {t('deck.link.open')}
          </LinkButton>
        </>
      }
    >
      <Address href={props.href} />
    </Sheet>
  );
}
