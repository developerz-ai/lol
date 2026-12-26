import type { JSX } from '@solidjs/web';
import { Show } from 'solid-js';
import { Confirm } from '../parts/sheet';
import { useT } from '../parts/text';
import { useCloser } from './closer';

/** Over any page, as a terminal can be closed from any. */
export function CloseQuestion(): JSX.Element {
  const t = useT();
  const closer = useCloser();
  return (
    <Show when={closer.asks()}>
      {(one) => (
        <Confirm
          title={t('term.tabs.closeTitle', { name: one().name })}
          action={t('term.tabs.closeAction')}
          onConfirm={async () => one().run()}
          onClose={closer.answered}
        >
          {one().theirs ? t('term.tabs.closeTheirs') : t('session.close.shell')}
        </Confirm>
      )}
    </Show>
  );
}
