// The files of the folder a terminal is in: what git sees changed there first, then the tree, and
// the file that was picked beside them. A look and a small change, no editor for a day's work.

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
import { draftOf, unsavedOn } from './drafts';
import { FileView } from './file-view';
import styles from './files.module.scss';
import { Tree } from './tree';

interface Row {
  readonly path: string;
  readonly name: string;
  readonly mark: 'new' | 'changed' | 'gone' | 'unsaved';
}

/** What was typed and not saved is reached from here, also when its file is gone from the tree. */
const rowsOf = (box: DeckId, { files }: ChangedFiles): readonly Row[] => [
  ...unsavedOn(box)
    .filter((path) => files.every((file) => file.path !== path))
    .map((path) => ({ path, name: path, mark: 'unsaved' as const })),
  ...files.map(({ path, name, state }) => ({ path, name, mark: state })),
];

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
  const rows = createMemo(() => rowsOf(box, changed()));
  const look = (): void => {
    // Of a server that is away the tree says it.
    deck.call(box, 'files.changed', { box, dir: untrack(dir) }).then(
      (found) => {
        setChanged(found);
        setWhy(undefined);
      },
      (error) => {
        setChanged((was) => ({ ...was })); // what is unsaved is looked at anew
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
          <Show when={rows().length > 0 || why() !== undefined}>
            <h3 class={styles.group}>{t('deck.files.changedTitle')}</h3>
            <Show when={why()}>{(problem) => <Trouble inline problem={problem()} />}</Show>
            <ul class={styles.rows}>
              <For each={rows()}>
                {(file) => (
                  <li>
                    <button
                      type="button"
                      class={styles.row}
                      disabled={file.mark === 'gone' && draftOf(box, file.path) === undefined}
                      aria-current={open() === file.path ? 'true' : undefined}
                      onClick={() => setOpen(file.path)}
                    >
                      <span class={styles.name}>
                        <PathText path={file.name} />
                      </span>
                      <span class={styles.mark}>{t(`deck.files.${file.mark}`)}</span>
                    </button>
                  </li>
                )}
              </For>
              <Show when={changed().more}>
                <li class={styles.none}>{t('deck.files.more')}</li>
              </Show>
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
