// Nobody is signed in any more: the session ended, perhaps while the computer was asleep. The page goes
// where one signs in, unless somebody has typed in a file and not saved it: that would be gone.

import type { JSX } from '@solidjs/web';
import { createSignal, Show } from 'solid-js';
import { LinkButton } from '../parts/button';
import { Sheet } from '../parts/sheet';
import { useT } from '../parts/text';
import { hasDrafts } from './drafts';

export interface SignedOut {
  readonly tell: () => void;
  /** It has stayed, and nobody has read that yet. */
  readonly isSaid: () => boolean;
  readonly close: () => void;
}

export const createSignedOut = (leave: () => void): SignedOut => {
  const [isSaid, setIsSaid] = createSignal(false);
  return {
    tell: () => {
      if (hasDrafts()) setIsSaid(true);
      else leave();
    },
    isSaid,
    close: () => setIsSaid(false),
  };
};

export function SignedOutSheet(props: { readonly out: SignedOut }): JSX.Element {
  const t = useT();
  return (
    <Show when={props.out.isSaid()}>
      <Sheet
        title={t('deck.store.signedOut')}
        onClose={() => props.out.close()}
        small
        footer={
          // In a tab of its own: this one has the text.
          <LinkButton kind="primary" away href={new URL('/sign-in', location.href).href}>
            {t('deck.signedOut.again')}
          </LinkButton>
        }
      >
        <p>{t('deck.signedOut.words')}</p>
      </Sheet>
    </Show>
  );
}
