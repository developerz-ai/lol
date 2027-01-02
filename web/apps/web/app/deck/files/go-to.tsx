// "Go to file": a part of a name, and the files it fits under it, the best one picked. Nothing typed:
// the last files, then what git sees changed. One field and one list, and nothing around them.
// Ours: the kit's `SearchableSelect` is a field of a form, whose rows are words in one piece.

import type { JSX } from '@solidjs/web';
import type { Problem } from '@web/protocol';
import {
  createEffect,
  createMemo,
  createSignal,
  createUniqueId,
  For,
  Show,
  untrack,
} from 'solid-js';
import { asShown } from '../parts/from-relay';
import { keepFocus } from '../parts/keep-focus';
import { Keys } from '../parts/keys';
import { PathText } from '../parts/path-text';
import { useT } from '../parts/text';
import { FileIcon } from './file-icon';
import styles from './files.module.scss';
import type { Marks } from './marks';
import { finder, type Hit, indexOf, readAsked } from './match';
import type { Names } from './names';
import { inFolder } from './paths';

const PAGE = 8;

export function GoTo(props: {
  readonly dir: string;
  readonly names: Names;
  /** The files somebody looked at, from this folder, the last one first and the one in view not. */
  readonly seen: readonly string[];
  /** That one: a line without a name is one of it. */
  readonly front: string | undefined;
  readonly marks: Marks;
  /** What was looked for the last time: it is there again, and the next letter takes its place. */
  readonly typed: string;
  readonly onTyped: (typed: string) => void;
  readonly onGo: (path: string, line: number | undefined) => void;
  /** The field has the keys, or gives them away. */
  readonly onFinding: (is: boolean) => void;
  readonly ref: (field: HTMLInputElement) => void;
}): JSX.Element {
  const t = useT();
  const id = createUniqueId();
  const [isOpen, setIsOpen] = createSignal(false);
  /** `undefined`: nobody types here, and the field says what it is for. */
  const [typed, setTyped] = createSignal<string>();
  const [at, setAt] = createSignal(0);
  let field: HTMLInputElement | undefined;
  let list: HTMLElement | undefined;
  /** It got the keys a moment ago. */
  let isFresh = false;

  const asked = createMemo(() => readAsked(typed() ?? '', props.dir));
  const isEmpty = (): boolean => asked().texts.every((text) => text === '');
  /** What is known without all the names: enough to find the last ones again. */
  const some = createMemo((): readonly string[] => {
    const changed = [...props.marks]
      .filter(([path, { inside, state }]) => {
        return inside === undefined && state !== 'gone' && path.startsWith(inFolder(props.dir, ''));
      })
      .map(([path]) => path.slice(inFolder(props.dir, '').length));
    return [...new Set([...props.seen, ...changed])];
  });
  const isGone = (name: string): boolean =>
    props.marks.get(inFolder(props.dir, name))?.state === 'gone';
  const find = createMemo(() => finder(props.names.index() ?? indexOf(some()), isGone));
  const hits = createMemo((): readonly Hit[] => {
    if (!isOpen()) return [];
    if (isEmpty()) {
      const { front } = props;
      const all = asked().line === undefined ? some() : front === undefined ? [] : [front];
      return all.slice(0, 50).map((name) => ({ name, marks: [] }));
    }
    return find()(asked(), props.seen);
  });
  const picked = (): number => Math.min(at(), hits().length - 1);
  createEffect(picked, (row) => {
    list?.children[row]?.scrollIntoView?.({ block: 'nearest' });
  });

  const go = (hit: Hit | undefined): void => {
    if (hit === undefined) return;
    const { line } = untrack(asked);
    const path = inFolder(props.dir, hit.name);
    leave();
    props.onGo(path, line);
  };
  const selectAll = (): void => field?.setSelectionRange(0, field.value.length);
  const enter = (): void => {
    props.names.read();
    setTyped(props.typed);
    setAt(0);
    setIsOpen(true);
    props.onFinding(true);
    isFresh = true;
    // When the last words are in it: the next letter is instead of them.
    queueMicrotask(selectAll);
  };
  const leave = (): void => {
    setIsOpen(false);
    setTyped(undefined);
    props.onFinding(false);
  };
  const keys = (event: KeyboardEvent): void => {
    const count = hits().length;
    const step = { ArrowDown: 1, ArrowUp: -1, PageDown: PAGE, PageUp: -PAGE }[event.key];
    if (step !== undefined) {
      event.preventDefault();
      if (!isOpen()) setIsOpen(true);
      else if (count > 0) {
        const next = picked() + step;
        const isPage = Math.abs(step) > 1;
        setAt(isPage ? Math.max(0, Math.min(count - 1, next)) : (next + count) % count);
      }
    } else if (event.key === 'Enter' && !event.isComposing) {
      event.preventDefault();
      go(hits()[picked()]);
    } else if (event.key === 'Escape' && isOpen()) {
      // The list first; the next one is for the window.
      event.preventDefault();
      event.stopPropagation();
      setIsOpen(false);
    }
  };

  /** Why there is no row, in one line; nothing while the names are on their way. */
  const none = (): string => {
    if (isEmpty()) return t('tree.pick');
    const { names } = props;
    const why = names.why();
    if (why !== undefined) return wordsOf(why);
    if (names.index() === undefined) return '';
    return names.isMore() ? t('tree.more') : t('tree.none');
  };
  const wordsOf = ({ code, message }: Problem): string =>
    // An older relay does not know the question.
    code === 'invalid' ? t('tree.noNames') : message;

  return (
    <div class={styles.find}>
      <div class={styles.asked}>
        <input
          ref={(element) => {
            field = element;
            props.ref(element);
          }}
          class={styles.field}
          type="text"
          role="combobox"
          aria-expanded={isOpen() ? 'true' : 'false'}
          aria-controls={id}
          aria-autocomplete="list"
          aria-activedescendant={hits().length === 0 ? undefined : `${id}-${picked()}`}
          aria-label={t('deck.files.find')}
          placeholder={t('deck.files.find')}
          autocomplete="off"
          autocapitalize="none"
          autocorrect="off"
          spellcheck="false"
          enterkeyhint="go"
          value={typed() ?? ''}
          onFocus={enter}
          onBlur={leave}
          onClick={() => {
            // The press that led here has put the caret between the letters.
            if (isFresh) selectAll();
            isFresh = false;
          }}
          onInput={(event) => {
            isFresh = false;
            setTyped(event.currentTarget.value);
            props.onTyped(event.currentTarget.value);
            setAt(0);
            setIsOpen(true);
          }}
          onKeyDown={keys}
        />
        <Show when={typed() === undefined}>
          <span class={styles.key}>
            <Keys of="goToFile" />
          </span>
        </Show>
      </div>
      <Show when={isOpen()}>
        <div
          id={id}
          ref={(element) => {
            list = element;
            // Its bar and its edge as well: the field keeps the keys, and with them the list stays.
            element.addEventListener('mousedown', keepFocus);
          }}
          class={styles.found}
          role="listbox"
          aria-label={t('deck.files.find')}
        >
          <For
            each={hits()}
            keyed={(hit) => hit.name}
            fallback={<p class={styles.none}>{none()}</p>}
          >
            {(hit, row) => {
              const { name } = untrack(hit);
              const begin = name.lastIndexOf('/') + 1;
              return (
                <button
                  type="button"
                  id={`${id}-${row()}`}
                  role="option"
                  tabindex={-1}
                  class={styles.hit}
                  data-state={props.marks.get(inFolder(props.dir, name))?.state}
                  title={asShown(name)}
                  aria-selected={row() === picked() ? 'true' : 'false'}
                  onPointerMove={() => setAt(row())}
                  onClick={() => go(hit())}
                >
                  <FileIcon name={name.slice(begin)} />
                  <span class={styles.name}>{marked(name.slice(begin), hit().marks)}</span>
                  <span class={styles.in}>
                    <PathText path={name.slice(0, Math.max(0, begin - 1))} />
                  </span>
                </button>
              );
            }}
          </For>
        </div>
      </Show>
    </div>
  );
}

/** The name with the letters that were typed told apart. */
const marked = (name: string, marks: Hit['marks']): JSX.Element => {
  let end = 0;
  const parts = marks.flatMap(([from, to]) => {
    const before = asShown(name.slice(end, from));
    end = to;
    return [before, <span class={styles.typed}>{asShown(name.slice(from, to))}</span>];
  });
  return [...parts, asShown(name.slice(end))];
};
