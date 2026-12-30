// A line of the relay's to take elsewhere. When the relay sent something else in its place there is
// nothing to copy, and the reader is told so.
import type { JSX } from '@solidjs/web';
import { Show } from 'solid-js';
import { CopyCode } from '../parts/code';
import { useT } from '../parts/text';
import { Trouble } from '../parts/trouble';

/** `line`: of `keyCommand`, `publicKeyLine` or `bareKey`. */
export function KeyLine(props: { readonly line: string | undefined }): JSX.Element {
  const t = useT();
  return (
    <Show
      when={props.line}
      fallback={<Trouble problem={{ code: 'internal', message: t('setup.key.notAKey') }} />}
    >
      {(line) => <CopyCode text={line()} />}
    </Show>
  );
}
