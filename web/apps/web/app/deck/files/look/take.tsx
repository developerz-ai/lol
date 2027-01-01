// The way to the file itself: a button for the download, and while it runs how far it is and the
// button that ends it. It stands in the head of what a viewer draws, and of a text that the deck
// shows itself and that is not all there.

import type { JSX } from '@solidjs/web';
import { iconDownload } from '@ultimat3/ui/icons/download';
import { iconX } from '@ultimat3/ui/icons/x';
import { Show, untrack } from 'solid-js';
import { IconButton } from '../../parts/button';
import { percent } from '../../parts/format';
import { useT } from '../../parts/text';
import type { RestProps } from './contract';
import { createDownload, type Download } from './download';
import { Lane } from './lane';
import { problemIn } from './say';
import { Source } from './source';
import { styles } from './styles.gen';

export function Take(props: {
  readonly download: Download;
  readonly onStart: () => void;
}): JSX.Element {
  const t = useT();
  return (
    <Show
      when={props.download.part() !== undefined}
      fallback={
        <IconButton
          small
          icon={iconDownload}
          label={t('look.download')}
          onClick={() => props.onStart()}
        />
      }
    >
      <span class={styles.about} role="status">
        {percent(t.locale, (props.download.part() ?? 0) * 100)}
      </span>
      <IconButton small icon={iconX} label={t('look.stop')} onClick={() => props.download.stop()} />
    </Show>
  );
}

/** All of a text of which the deck has a part. */
export function Rest(props: RestProps): JSX.Element {
  const t = useT();
  const { path, read, fail } = untrack(() => ({ ...props }));
  const download = createDownload(
    path.slice(path.lastIndexOf('/') + 1),
    (signal) => new Source(path, { read, signal, lane: new Lane() }),
  );
  const start = (): void => {
    download.start().catch((error: unknown) => fail(problemIn(t, error)));
  };
  return <Take download={download} onStart={start} />;
}
