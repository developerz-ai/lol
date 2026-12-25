// Copies a text. In the corner of a block of code, or beside a report.
import type { JSX } from '@solidjs/web';
import { iconCheck } from '@ultimat3/ui/icons/check';
import { iconCopy } from '@ultimat3/ui/icons/copy';
import { createSignal, onCleanup } from 'solid-js';
import { IconButton } from '../parts/button';
import { asSeen } from '../parts/from-relay';
import { useT } from '../parts/text';
import { useToast } from '../parts/toast';

/** How long it says that it worked. */
const SAID_MS = 2000;

export function CopyButton(props: { readonly text: string }): JSX.Element {
  const t = useT();
  const toast = useToast();
  const [copied, setCopied] = createSignal(false);
  let timer: ReturnType<typeof setTimeout> | undefined;
  onCleanup(() => clearTimeout(timer));
  const copy = async (): Promise<void> => {
    try {
      await navigator.clipboard.writeText(asSeen(props.text));
    } catch (error) {
      toast.fail(error);
      return;
    }
    setCopied(true);
    clearTimeout(timer);
    timer = setTimeout(() => setCopied(false), SAID_MS);
  };
  return (
    <IconButton
      small
      icon={copied() ? iconCheck : iconCopy}
      label={copied() ? t('deck.copied') : t('deck.copy')}
      onClick={() => void copy()}
    />
  );
}
