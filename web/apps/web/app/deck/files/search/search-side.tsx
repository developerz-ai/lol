// "Search" beside the file that is read: the lines of all files that have what is typed. The arrows
// walk them, and each is shown in its file while the field keeps the keys.

import type { JSX } from '@solidjs/web';
import { Icon, type IconGlyph } from '@ultimat3/ui';
import { iconCaseSensitive } from '@ultimat3/ui/icons/case-sensitive';
import { iconRegex } from '@ultimat3/ui/icons/regex';
import { iconWholeWord } from '@ultimat3/ui/icons/whole-word';
import type { FoundLine } from '@web/protocol';
import {
  createEffect,
  createMemo,
  createSignal,
  createUniqueId,
  For,
  Show,
  untrack,
} from 'solid-js';
import { asShown } from '../../parts/from-relay';
import { PathText } from '../../parts/path-text';
import { useT } from '../../parts/text';
import { FileIcon } from '../file-icon';
import { above, inFolder, nameOf, shownName } from '../paths';
import { isOldRelay, usePlainWords } from '../words';
import { grouped, pieces, type Search, type Sought } from './search';
import styles from './search.module.scss';

const PAGE = 10;

const SWITCHES: readonly (readonly [Exclude<keyof Sought, 'text'>, IconGlyph])[] = [
  ['isCase', iconCaseSensitive],
  ['isWord', iconWholeWord],
  ['isPattern', iconRegex],
];

const keepFocus = (event: MouseEvent): void => event.preventDefault();

export interface SearchSideProps {
  readonly search: Search;
  readonly dir: string;
  readonly ref: (field: HTMLInputElement) => void;
  readonly onGo: (path: string, line: number, how: Way) => void;
}

/** On the way past a line, by a press on it, or as the one that was looked for: that has the keys. */
export type Way = 'walk' | 'press' | 'done';

export function SearchSide(props: SearchSideProps): JSX.Element {
  const t = useT();
  const words = usePlainWords();
  const id = createUniqueId();
  const search = untrack(() => props.search);
  let list: HTMLElement | undefined;
  /** The line somebody has walked to. */
  const [at, setAt] = createSignal<number>();
  createEffect(
    () => props.dir,
    () => search.again(),
  );
  const lines = createMemo((): readonly FoundLine[] => search.found()?.lines ?? []);
  const groups = createMemo(() => grouped(lines()));
  createEffect(lines, () => {
    setAt(undefined);
  });
  createEffect(at, (row) => {
    if (row === undefined) return;
    list
      ?.querySelectorAll<HTMLElement>('[role="option"]')
      [row]?.scrollIntoView({ block: 'nearest' });
  });
  const go = (row: number, how: Way): void => {
    const [found, line] = [search.found(), untrack(lines)[row]];
    if (found === undefined || line === undefined) return;
    setAt(row);
    props.onGo(inFolder(found.dir, line.name), line.line, how);
  };
  const keys = (event: KeyboardEvent): void => {
    if (event.isComposing) return;
    const last = untrack(lines).length - 1;
    const now = untrack(at);
    const step = { ArrowDown: 1, ArrowUp: -1, PageDown: PAGE, PageUp: -PAGE }[event.key];
    if (step !== undefined && last >= 0) {
      event.preventDefault();
      const from = now ?? (step > 0 ? -1 : last + 1);
      // Those of the words before are still in sight, and nobody means them any more.
      if (search.isFresh()) go(Math.min(last, Math.max(0, from + step)), 'walk');
    } else if (event.key === 'Enter') {
      event.preventDefault();
      if (search.isFresh()) go(now ?? 0, 'done');
      else search.again();
    }
  };
  /** How many there are, or why there are none; nothing while nobody knows. */
  const said = createMemo((): string => {
    const why = search.why();
    // What is no pattern is refused with the code that an old relay has for all of it.
    if (why !== undefined && isOldRelay(why) && search.sought().isPattern) return why.message;
    if (why !== undefined) return words(why);
    const found = search.found();
    if (found === undefined) return search.isBusy() ? t('tree.search.busy') : '';
    if (found.lines.length === 0) return t(found.more ? 'tree.search.cut' : 'tree.search.none');
    const count = found.lines.length;
    return found.more
      ? t('tree.search.more', { count })
      : t('tree.search.found', {
          count,
          files: t('tree.search.files', { count: groups().length }),
        });
  });
  return (
    <>
      <div class={styles.ask}>
        <input
          ref={(element) => props.ref(element)}
          class={styles.field}
          type="text"
          role="combobox"
          aria-expanded={lines().length > 0 ? 'true' : 'false'}
          aria-controls={`${id}-list`}
          aria-autocomplete="list"
          aria-activedescendant={at() === undefined ? undefined : `${id}-${at()}`}
          aria-label={t('tree.search.label')}
          placeholder={t('tree.search.label')}
          autocomplete="off"
          autocapitalize="none"
          autocorrect="off"
          spellcheck="false"
          enterkeyhint="search"
          data-keys
          value={search.sought().text}
          onInput={(event) => search.set({ text: event.currentTarget.value })}
          onKeyDown={keys}
        />
        <span class={styles.switches}>
          <For each={SWITCHES}>
            {([key, icon]) => (
              <button
                type="button"
                class={styles.switch}
                title={t(`tree.search.${key}`)}
                aria-label={t(`tree.search.${key}`)}
                aria-pressed={search.sought()[key] ? 'true' : 'false'}
                onClick={() => search.set({ [key]: !search.sought()[key] })}
              >
                <Icon glyph={icon} />
              </button>
            )}
          </For>
        </span>
      </div>
      <p class={styles.said} role="status">
        {said()}
      </p>
      <div
        ref={(element) => {
          list = element;
          // The field keeps the keys, and with them the arrows go on from what was pressed.
          element.addEventListener('mousedown', keepFocus);
        }}
        id={`${id}-list`}
        class={styles.list}
        role="listbox"
        aria-label={t('tree.search.results')}
      >
        <For each={groups()}>
          {(group) => (
            // biome-ignore lint/a11y/useSemanticElements: a <fieldset> is of a form, this is of a list
            <div role="group" class={styles.group} aria-label={asShown(group.name)}>
              <p class={styles.file} title={asShown(group.name)} role="presentation">
                <FileIcon name={nameOf(group.name)} />
                <span class={styles.name}>{shownName(group.name)}</span>
                <span class={styles.folder}>
                  <PathText path={group.name.includes('/') ? above(group.name) : ''} />
                </span>
                <span class={styles.count}>{group.lines.length}</span>
              </p>
              <For each={group.lines}>
                {(line, index) => {
                  const row = (): number => group.from + index();
                  return (
                    <button
                      type="button"
                      role="option"
                      id={`${id}-${row()}`}
                      class={styles.line}
                      title={line.text.trim()}
                      tabindex={-1}
                      aria-selected={at() === row() ? 'true' : 'false'}
                      onClick={() => go(row(), 'press')}
                      onDblClick={() => go(row(), 'done')}
                    >
                      <span class={styles.number}>{line.line}</span>
                      <span class={styles.text}>
                        <For each={pieces(line)}>
                          {([piece, isFound]) => (
                            <Show when={isFound} fallback={piece}>
                              <mark class={styles.found}>{piece}</mark>
                            </Show>
                          )}
                        </For>
                      </span>
                    </button>
                  );
                }}
              </For>
            </div>
          )}
        </For>
      </div>
    </>
  );
}
