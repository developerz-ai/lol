// The files of the folder a terminal is in: what git sees changed there first, then the tree, and
// the file that was picked beside them. A look and a small change, no editor for a day's work.

import type { JSX } from '@solidjs/web';
import { iconCornerLeftUp } from '@ultimat3/ui/icons/corner-left-up';
import type { ChangedFile } from '@web/protocol';
import { createSignal, For, onSettled, Show, untrack } from 'solid-js';
import { IconButton } from '../parts/button';
import { PathText } from '../parts/path-text';
import { Sheet } from '../parts/sheet';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import { FileView } from './file-view';
import styles from './files.module.scss';
import { Tree } from './tree';

const above = (dir: string): string => dir.slice(0, dir.lastIndexOf('/')) || '/';

export function FilesWindow(props: {
  readonly box: DeckId;
  readonly dir: string;
  readonly onClose: () => void;
}): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const box = untrack(() => props.box);
  const [dir, setDir] = createSignal(untrack(() => props.dir));
  const [open, setOpen] = createSignal<string>();
  const [changed, setChanged] = createSignal<readonly ChangedFile[]>([]);
  const look = (): void => {
    // Not a word when it fails: the tree says what is wrong with the server.
    deck.call(box, 'files.changed', { box, dir: untrack(dir) }).then(setChanged, () => undefined);
  };
  onSettled(look);
  return (
    <Sheet wide title={t('deck.files.title')} onClose={props.onClose}>
      <div class={styles.window} data-open={open() === undefined ? undefined : 'true'}>
        <nav class={styles.side} aria-label={t('deck.files.title')}>
          <Show when={changed().length > 0}>
            <h3 class={styles.group}>{t('deck.files.changedTitle')}</h3>
            <ul class={styles.rows}>
              <For each={changed()}>
                {(file) => (
                  <li>
                    <button
                      type="button"
                      class={styles.row}
                      disabled={file.state === 'gone'}
                      aria-current={open() === file.path ? 'true' : undefined}
                      onClick={() => setOpen(file.path)}
                    >
                      <span class={styles.name}>
                        <PathText path={file.name} />
                      </span>
                      <span class={styles.mark}>{t(`deck.files.${file.state}`)}</span>
                    </button>
                  </li>
                )}
              </For>
            </ul>
          </Show>
          <div class={styles.where}>
            <span class={styles.path} title={dir()}>
              <PathText path={dir()} />
            </span>
            <IconButton
              small
              icon={iconCornerLeftUp}
              label={t('deck.files.up')}
              disabled={dir() === '/'}
              onClick={() => setDir(above)}
            />
          </div>
          <Show when={dir()} keyed>
            {(at) => <Tree box={box} dir={at} open={open()} onOpen={setOpen} />}
          </Show>
        </nav>
        <Show when={open()} keyed fallback={<p class={styles.pick}>{t('deck.files.pick')}</p>}>
          {(path) => (
            <FileView box={box} path={path} onBack={() => setOpen(undefined)} onSaved={look} />
          )}
        </Show>
      </div>
    </Sheet>
  );
}
