// The files of the folder a terminal is in, as a tree in git's colours, and the file that was picked
// beside it. A look, no editor for a day's work.

import type { JSX } from '@solidjs/web';
import { iconCornerLeftUp } from '@ultimat3/ui/icons/corner-left-up';
import type { ChangedFiles, Problem } from '@web/protocol';
import {
  createMemo,
  createSignal,
  For,
  flush,
  onCleanup,
  onSettled,
  Show,
  untrack,
} from 'solid-js';
import { useNav } from '../nav/nav';
import type { Sheet as Asked } from '../nav/place';
import { shortcutOf } from '../nav/shortcut-of';
import { hearKeys } from '../nav/shortcuts';
import { IconButton } from '../parts/button';
import { copyAsSeen } from '../parts/from-relay';
import { PathText } from '../parts/path-text';
import { Sheet } from '../parts/sheet';
import { useT } from '../parts/text';
import { Trouble } from '../parts/trouble';
import { useDeck } from '../store/context';
import { problemOf } from '../store/error';
import { later } from '../term/browser-host';
import { onCovered } from '../term/keyboard';
import { unsavedOn } from './drafts';
import { FileIcon } from './file-icon';
import type { Goto } from './file-view';
import styles from './files.module.scss';
import { GoTo } from './go-to';
import { FilePane } from './look/file-pane';
import { marksOf } from './marks';
import { createNames } from './names';
import { dropPlaces, isUnder, keepPlace, lookedAt, type Place, placeFor, unfold } from './places';
import { inFolder, Tree } from './tree';

interface Said extends ChangedFiles {
  readonly why?: Problem | undefined;
}

const NOTHING: Said = { files: [], more: false };

const above = (dir: string): string => dir.slice(0, dir.lastIndexOf('/')) || '/';

/** Scrolling is told all the time, and kept when it comes to rest. */
const REST_MS = 200;

export function FilesWindow(props: {
  readonly sheet: Extract<Asked, { readonly name: 'files' }>;
  readonly onClose: () => void;
}): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  const { box, of, dir: from, at, find } = untrack(() => props.sheet);
  untrack(() =>
    dropPlaces((one) => deck.relayOf(one)?.state() === 'online' && deck.session(one) === undefined),
  );
  const begins = placeFor(of, from, at);
  const [place, setPlace] = createSignal<Place>(begins);
  // From here on it is as somebody leaves it: a reload does not ask for the same file once more.
  onSettled(() => {
    keepPlace(of, from, begins);
    nav.settle({ name: 'files', box, of, dir: from });
  });
  const change = (next: (was: Place) => Place): void => {
    setPlace((was) => {
      const now = next(was);
      keepPlace(of, from, now);
      return now;
    });
  };
  const dir = createMemo(() => place().dir);
  const open = createMemo(() => (place().isOpen ? place().seen[0]?.path : undefined));
  const folders = createMemo(() => place().unfolded);
  const unfolded = createMemo((): ReadonlySet<string> => new Set(folders()));

  /** What somebody asked for by its name, or comes back to: it has the keys. */
  const [to, setTo] = createSignal<Goto | undefined>(
    untrack(() => {
      const path = open();
      return path === undefined || find === true ? undefined : { path, line: at?.line };
    }),
  );
  const toOf = (path: string): Goto | undefined => {
    const goto = to();
    return goto?.path === path ? goto : undefined;
  };
  /** The row to bring into sight. */
  const [row, setRow] = createSignal<Pick<Goto, 'path'> | undefined>(at);
  const show = (path: string, asked?: Goto): void => {
    setTo(asked);
    change((was) => lookedAt(withScrolled(was), path));
    scrolled.file = undefined;
    if (asked !== undefined) setRow(asked);
  };
  const back = (): void => {
    const path = untrack(open);
    change((was) => ({ ...withScrolled(was), isOpen: false }));
    scrolled.file = undefined;
    // On a phone the tree was not there until now.
    if (path !== undefined) setRow({ path });
  };

  const fold = (path: string): void => {
    setRow(undefined);
    change((was) => {
      const others = was.unfolded.filter((each) => each !== path);
      return others.length < was.unfolded.length
        ? { ...was, unfolded: others }
        : unfold(was, [path]);
    });
  };

  let side: HTMLElement | undefined;
  /** What the tree was scrolled to: its rows come one folder after the other. */
  let scroll = at === undefined ? untrack(place).scroll : 0;
  const drawn = (): void => {
    if (scroll === 0 || side === undefined) return;
    side.scrollTop = scroll;
    if (side.scrollTop >= scroll - 1) scroll = 0;
  };
  /** Scrolled to since it was kept: the tree, and the first file. */
  const scrolled: Record<'tree' | 'file', number | undefined> = {
    ...{ tree: undefined, file: undefined },
  };
  const withScrolled = (was: Place): Place => {
    const [first, ...others] = was.seen;
    const { tree = was.scroll, file } = scrolled;
    const seen = first && file !== undefined ? [{ ...first, top: file }, ...others] : was.seen;
    return { ...was, seen, scroll: tree };
  };
  const rest = (): void => {
    change(withScrolled);
    scrolled.tree = undefined;
    scrolled.file = undefined;
  };
  let callOff = (): void => {};
  const scrolls = (what: 'tree' | 'file', to: number): void => {
    scrolled[what] = to;
    callOff();
    callOff = later(rest, REST_MS);
  };
  onCleanup(() => {
    callOff();
    keepPlace(of, from, withScrolled(untrack(place)));
  });

  const names = createNames(deck, box, dir);
  /** Those before the one in view, as the field names them. */
  const seen = createMemo((): readonly string[] => {
    const top = dir();
    const others = place().seen.filter(({ path }) => path !== open() && isUnder(top, path));
    return others.map(({ path }) => path.slice(inFolder(top, '').length));
  });
  /** On a phone the field is not there beside a file; for somebody who asks for it, it is. */
  const [finding, setFinding] = createSignal(false);
  let field: HTMLInputElement | undefined;
  // Heard here as well: under a sheet the page has no panes to hear it.
  hearKeys((event) => {
    if (shortcutOf(event, true)?.does !== 'file') return false;
    setFinding(true);
    flush();
    field?.focus();
    return true;
  });
  let uncover = (): void => {};
  onCleanup(() => uncover());
  /** The keyboard of a phone lies over the end of the list. */
  const watchCover = (element: HTMLElement): void => {
    const cover = (pixels: number): void => element.style.setProperty('--covered', `${pixels}px`);
    uncover = onCovered(element, globalThis.visualViewport ?? null, cover);
  };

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
  // Of the whole page: all that is marked with Ctrl+A begins at the title, above what is drawn here.
  onSettled(() => document.addEventListener('copy', copyAsSeen));
  onCleanup(() => document.removeEventListener('copy', copyAsSeen));
  return (
    <Sheet
      wide
      title={t('deck.files.title')}
      focus={find === true ? 'input' : '[data-file]'}
      onClose={props.onClose}
    >
      <div
        ref={watchCover}
        class={styles.window}
        data-open={open() === undefined ? undefined : 'true'}
        data-find={finding() ? 'true' : undefined}
      >
        <div class={styles.side}>
          <GoTo
            ref={(element) => {
              field = element;
            }}
            dir={dir()}
            names={names}
            seen={seen()}
            marks={marks()}
            typed={place().typed}
            onTyped={(typed) => change((was) => ({ ...was, typed }))}
            onGo={(path, line) => show(path, { path, line })}
            onFinding={setFinding}
          />
          <nav
            ref={(element) => {
              side = element;
            }}
            class={styles.tree}
            aria-label={t('deck.files.title')}
            onScroll={() => {
              if (scroll === 0) scrolls('tree', side?.scrollTop ?? 0);
            }}
            onWheel={() => {
              scroll = 0;
            }}
            onPointerDown={() => {
              scroll = 0;
            }}
            onFocusIn={() => {
              scroll = 0;
            }}
          >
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
                        onClick={() => show(path)}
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
                onClick={() => change((was) => unfold({ ...was, dir: above(was.dir) }, [was.dir]))}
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
                  onOpen={(path) => show(path)}
                  unfolded={unfolded()}
                  onFold={fold}
                  to={row()}
                  onDrawn={drawn}
                  marks={marks()}
                  onRepo={(repo) => {
                    if (!asked.has(repo)) ask(repo);
                  }}
                />
              )}
            </Show>
          </nav>
        </div>
        <Show when={open()} keyed fallback={<p class={styles.pick}>{t('deck.files.pick')}</p>}>
          {(path) => (
            <FilePane
              box={box}
              path={path}
              to={toOf(path)}
              top={place().seen[0]?.top}
              onTop={(top) => scrolls('file', top)}
              onBack={back}
              onGo={(path, line) => show(path, { path, line })}
              onSaved={(written) => look([path, written])}
            />
          )}
        </Show>
      </div>
    </Sheet>
  );
}
