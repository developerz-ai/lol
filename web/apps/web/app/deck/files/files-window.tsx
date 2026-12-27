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
import { inFolder, Tree } from './tree';

interface Said extends ChangedFiles {
  readonly why?: Problem | undefined;
}

const NOTHING: Said = { files: [], more: false };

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
  /** What git has said, by the folder it was asked for: each repository in the tree has its own. */
  const [said, setSaid] = createSignal<ReadonlyMap<string, Said>>(new Map());
  const marks = createMemo(() => marksOf([...said().values()].flatMap(({ files }) => files)));
  const some = <K extends 'why' | 'more'>(what: K): Said[K] | undefined =>
    [...said().values()].map((one) => one[what]).find(Boolean);
  /** What was typed and not saved is reached from here, also when its file is gone from the tree. */
  const unsaved = createMemo(() => unsavedOn(box));
  /** The last time each was asked: only what was said to that counts. */
  const asked = new Map<string, number>();
  const ask = (repo: string): void => {
    const turn = (asked.get(repo) ?? 0) + 1;
    asked.set(repo, turn);
    const hear = (next: (was: Said) => Said): void => {
      if (asked.get(repo) !== turn) return;
      setSaid((was) => new Map(was).set(repo, next(was.get(repo) ?? NOTHING)));
    };
    deck.call(box, 'files.changed', { box, dir: repo }).then(
      ({ files, more }) => hear(() => ({ files, more })),
      (error) => {
        const problem = problemOf(error);
        // Of a server that is away the tree says it.
        const why = problem.code === 'box_failed' ? problem : undefined;
        hear(({ files, more }) => ({ files, more, why }));
      },
    );
  };
  /** After a save: only what the file is in can have changed by it. */
  const look = (saved: readonly string[]): void => {
    for (const repo of asked.keys()) {
      if (saved.some((path) => path.startsWith(inFolder(repo, '')))) ask(repo);
    }
  };
  onSettled(() => ask(untrack(dir)));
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
                      onClick={() => setOpen(path)}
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
          <Show when={some('why')}>{(problem) => <Trouble inline problem={problem()} />}</Show>
          <Show when={some('more')}>
            <p class={styles.none}>{t('deck.files.moreChanged')}</p>
          </Show>
          <Show when={dir()} keyed>
            {(at) => (
              <Tree
                box={box}
                dir={at}
                open={open()}
                onOpen={setOpen}
                marks={marks()}
                onRepo={(repo) => {
                  if (!asked.has(repo)) ask(repo);
                }}
              />
            )}
          </Show>
        </nav>
        <Show when={open()} keyed fallback={<p class={styles.pick}>{t('deck.files.pick')}</p>}>
          {(path) => (
            <FileView
              box={box}
              path={path}
              onBack={() => setOpen(undefined)}
              onSaved={(written) => look([path, written])}
            />
          )}
        </Show>
      </div>
    </Sheet>
  );
}
