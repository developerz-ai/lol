// The flag of the country a server stands in, before its name; nothing where that is not known.

import type { JSX } from '@solidjs/web';
import { Show } from 'solid-js';
import { useT } from './text';

/** From `A` to the sign that is drawn as a flag when two stand together, and else as the letter. */
const TO_SIGN = 0x1f1e6 - 65;

export function Flag(props: { readonly of: string | undefined }): JSX.Element {
  const t = useT();
  const name = (country: string): string | undefined =>
    new Intl.DisplayNames(t.locale, { type: 'region' }).of(country);
  return (
    <Show when={props.of}>
      {(country) => (
        <>
          <span role="img" title={name(country())} aria-label={name(country())}>
            {country().replace(/./g, (letter) =>
              String.fromCodePoint(letter.charCodeAt(0) + TO_SIGN),
            )}
          </span>{' '}
        </>
      )}
    </Show>
  );
}
