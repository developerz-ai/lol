// The files of the folder a terminal is in, as a tree in git's colours, and the file that was picked
// beside it. A look, no editor for a day's work.

import type { JSX } from '@solidjs/web';
import { iconCornerLeftUp } from '@ultimat3/ui/icons/corner-left-up';
import type { ChangedFiles, Problem } from '@web/protocol';
import { createMemo, createSignal, For, onSettled, Show, untrack } from 'solid-js';
import { IconButton } from '../parts/button';
import { PathText } from '../parts/path-text';
import { Sheet } from '../parts/sheet';
import { useT } from '../parts/text';
import { Trouble } from '../parts/trouble';
import { useDeck } from '../store/context';
import { problemOf } from '../store/error';
import type { DeckId } from '../store/types';
import { unsavedOn } from './drafts';
import { FileIcon } from './file-icon';
import { FileView } from './file-view';
import styles from './files.module.scss';
import { marksOf } from './marks';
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
  const [changed, setChanged] = createSignal<ChangedFiles>({ files: [], more: false });
  const [why, setWhy] = createSignal<Problem>();
  /** What was typed and not saved is reached from here, also when its file is gone from the tree. */
  const [unsaved, setUnsaved] = createSignal(untrack(() => unsavedOn(box)));
  const marks = createMemo(() => marksOf(changed().files));
  const pick = (path: string | undefined): void => {
    setOpen(path);
    setUnsaved(unsavedOn(box));
  };
  const look = (): void => {
    setUnsaved(unsavedOn(box));
    // Of a server that is away the tree says it.
    deck.call(box, 'files.changed', { box, dir: untrack(dir) }).then(
      (found) => {
        setChanged(found);
        setWhy(undefined);
      },
      (error) => {
        const problem = problemOf(error);
        setWhy(problem.code === 'box_failed' ? problem : undefined);
      },
    );
  };
  onSettled(look);
  return (
    <Sheet wide title={t('deck.files.title')} onClose={props.onClose}>
      <div class={styles.window} data-open={open() === undefined ? undefined : 'true'}>
        <nav class={styles.side} aria-label={t('deck.files.title')}>
          <Show when={unsaved().length > 0}>
            <h3 class={styles.group}>{t('deck.files.unsaved')}</h3>
            <ul class={styles.rows}>
              <For each={unsaved()}>
                {(path) => (
                  <li>
                    <button
                      type="button"
                      class={styles.row}
                      aria-current={open() === path ? 'true' : undefined}
                      onClick={() => pick(path)}
                    >
                      <FileIcon name={path.slice(path.lastIndexOf('/') + 1)} />
                      <span class={styles.name}>
                        <PathText path={path} />
                      </span>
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
          <Show when={why()}>{(problem) => <Trouble inline problem={problem()} />}</Show>
          <Show when={changed().more}>
            <p class={styles.none}>{t('deck.files.moreChanged')}</p>
          </Show>
          <Show when={dir()} keyed>
            {(at) => <Tree box={box} dir={at} open={open()} onOpen={pick} marks={marks()} />}
          </Show>
        </nav>
        <Show when={open()} keyed fallback={<p class={styles.pick}>{t('deck.files.pick')}</p>}>
          {(path) => (
            <FileView box={box} path={path} onBack={() => pick(undefined)} onSaved={look} />
          )}
        </Show>
      </div>
    </Sheet>
  );
}
