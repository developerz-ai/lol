// The files of the folder a terminal is in: the way to one on the left, by the tree, by what is
// changed or by a word in it, and the files that are open on the right. To look around in, and for
// a change that is small.

import type { JSX } from '@solidjs/web';
import { iconPanelLeftClose } from '@ultimat3/ui/icons/panel-left-close';
import { iconPanelLeftOpen } from '@ultimat3/ui/icons/panel-left-open';
import { filesStrings } from '@web/i18n/files';
import {
  createMemo,
  createSignal,
  createUniqueId,
  flush,
  Match,
  onCleanup,
  onSettled,
  Show,
  Switch,
  untrack,
} from 'solid-js';
import { useRepos } from '../git/repos';
import { useNav } from '../nav/nav';
import { shortcutOf } from '../nav/shortcut-of';
import { hearKeys } from '../nav/shortcuts';
import { IconButton } from '../parts/button';
import { copyAsSeen } from '../parts/from-relay';
import { createMedia, ROOMY } from '../parts/media';
import { Sheet } from '../parts/sheet';
import { Splitter } from '../parts/splitter';
import { Text, useT } from '../parts/text';
import { useDeck } from '../store/context';
import { later } from '../term/browser-host';
import { onCovered } from '../term/keyboard';
import { unsavedOn } from './drafts';
import { FileTabs } from './file-tabs';
import styles from './files.module.scss';
import { GoTo } from './go-to';
import { FilePane } from './look/file-pane';
import { createNames } from './names';
import { isUnder, from as nameFrom, nameOf } from './paths';
import { dropPlaces } from './places';
import { createReposHere } from './repos-here';
import { createSearch } from './search/search';
import { SearchSide, type Way } from './search/search-side';
import { beside } from './side/beside';
import { ChangesSide } from './side/changes-side';
import { createFilesSide, LEAST, MOST, USUAL } from './side/kept';
import { SideWays } from './side/ways';
import { createLeads } from './tree/leads';
import { createTreeModel } from './tree/model';
import { TreeSide } from './tree/tree-side';
import { isField, markedText, windowKey } from './window-keys';
import { createFilesState, type FilesSheet } from './window-state';

export interface FilesWindowProps {
  readonly sheet: FilesSheet;
  readonly onClose: () => void;
}

export function FilesWindow(props: FilesWindowProps): JSX.Element {
  return (
    <Text strings={filesStrings}>
      <Files sheet={props.sheet} onClose={props.onClose} />
    </Text>
  );
}

function Files(props: FilesWindowProps): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  const repos = useRepos();
  const id = createUniqueId();
  const sheet = untrack(() => props.sheet);
  const { box, of, dir: from, at, find } = sheet;
  untrack(() =>
    dropPlaces((one) => deck.relayOf(one)?.state() === 'online' && deck.session(one) === undefined),
  );
  const state = untrack(() => createFilesState(sheet, later));
  // From here on it is as somebody leaves it: a reload does not ask for the same file once more.
  onSettled(() => nav.settle({ name: 'files', box, of, dir: from }));
  const here = createReposHere(repos, box, state.dir);
  const names = createNames(deck, box, state.dir);
  const unsavedAt = (path: string): string => t('tree.name.unsaved', { name: nameOf(path) });
  const model = untrack(() => createTreeModel({ deck, box, repos, here, state, names, unsavedAt }));
  const leads = createLeads({ deck, nav, box, of });
  const search = createSearch({ deck, box, dir: state.dir, later });
  const side = createFilesSide(() => localStorage);
  const which = createMemo(() => state.place().side);

  /** Those before the one in view, as the field names them. */
  const seen = createMemo((): readonly string[] => {
    const top = state.dir();
    const others = state.place().seen.map(({ path }) => path);
    return others
      .filter((path) => path !== state.open() && isUnder(top, path))
      .map((path) => nameFrom(top, path));
  });
  /** On a phone the field is not there beside a file, nor is it in a side that is hidden. */
  const [finding, setFinding] = createSignal(false);
  let field: HTMLInputElement | undefined;
  let sought: HTMLInputElement | undefined;
  /** A menu or a question lies over the window. */
  let isUnderneath = false;

  const lookFor = (text: string | undefined): void => {
    if (text !== undefined) search.set({ text });
    side.hide(false);
    state.beside('search');
    flush();
    // On a phone the file lies where the side is.
    if (sought?.checkVisibility?.() === false) state.back();
    flush();
    sought?.focus();
    sought?.setSelectionRange(0, sought.value.length);
  };
  // Heard here as well: under a sheet the page has no panes to hear it.
  hearKeys((event) => {
    if (isUnderneath) return false;
    const isTyping = isField(document.activeElement);
    const does = shortcutOf(event, true)?.does === 'file' ? 'file' : windowKey(event, isTyping);
    const open = untrack(state.open);
    if (does === undefined || (does === 'close' && open === undefined)) return false;
    if (does === 'file') {
      setFinding(true);
      flush();
      field?.focus();
    } else if (does === 'side') side.toggle();
    else if (does === 'search') lookFor(markedText());
    else if (open !== undefined) state.close(open);
    return true;
  });
  let uncover = (): void => {};
  onCleanup(() => uncover());
  /** The keyboard of a phone lies over the end of the list. */
  const watchCover = (element: HTMLElement): void => {
    const cover = (pixels: number): void => element.style.setProperty('--covered', `${pixels}px`);
    uncover = onCovered(element, globalThis.visualViewport ?? null, cover);
  };
  // Of the whole page: all that is marked with Ctrl+A begins at the title, above what is drawn here.
  onSettled(() => {
    document.addEventListener('copy', copyAsSeen);
    return () => document.removeEventListener('copy', copyAsSeen);
  });

  const isRoomy = createMedia(ROOMY);
  /** With the file beside the way to it there is no way back: the text was thrown away. */
  const leave = (path: string): void => (isRoomy() ? state.close(path) : state.back());
  const goToLine = (path: string, line: number, how: Way): void => {
    // Where the file lies over the list, one who walks it would be gone from it with the first step.
    if (!isRoomy() && how === 'walk') return;
    const keys = how === 'done' || !isRoomy() ? 'file' : 'quiet';
    state.show(path, { line, isChange: false, keys });
  };
  const nextFile = (path: string, way: 1 | -1): void => {
    const next = beside(untrack(here.repos), path, way);
    if (next !== undefined) state.show(next.path, { isChange: true, keys: 'file' });
  };
  return (
    <Sheet
      wide
      title={t('tree.title')}
      focus={find === true ? 'input' : state.isFileFirst ? '[data-file]' : '[data-keys]'}
      onClose={props.onClose}
    >
      <div
        ref={watchCover}
        class={styles.window}
        style={{ '--side': `${side.width()}rem` }}
        data-open={state.open() === undefined ? undefined : 'true'}
        data-find={finding() ? 'true' : undefined}
        data-hidden={side.isHidden() ? 'true' : undefined}
      >
        <div class={styles.side}>
          <GoTo
            ref={(element) => {
              field = element;
            }}
            dir={state.dir()}
            names={names}
            seen={seen()}
            marks={here.marks()}
            typed={state.place().typed}
            onTyped={state.typed}
            onGo={(path, line) => state.show(path, { line, isChange: false, keys: 'file' })}
            onFinding={setFinding}
          />
          <div class={styles.ways}>
            <SideWays id={id} side={which()} changed={here.files().size} onSide={state.beside} />
            <span class={styles.hide}>
              <IconButton
                small
                icon={iconPanelLeftClose}
                label={t('tree.hide')}
                keys="mod+b"
                onClick={() => side.hide(true)}
              />
            </span>
          </div>
          <div
            id={`${id}-side`}
            class={styles.panel}
            role="tabpanel"
            aria-labelledby={`${id}-${which()}`}
          >
            <Switch>
              <Match when={which() === 'tree'}>
                <TreeSide
                  box={box}
                  model={model}
                  state={state}
                  here={here}
                  names={names}
                  leads={leads}
                  isLed={at !== undefined}
                  onOver={(is) => {
                    isUnderneath = is;
                  }}
                />
              </Match>
              <Match when={which() === 'changes'}>
                <ChangesSide
                  box={box}
                  repos={here.repos()}
                  open={state.open()}
                  onOpen={({ path }) => state.show(path, { isChange: true })}
                />
              </Match>
              <Match when={which() === 'search'}>
                <SearchSide
                  search={search}
                  dir={state.dir()}
                  ref={(element) => {
                    sought = element;
                  }}
                  onGo={goToLine}
                />
              </Match>
            </Switch>
          </div>
          <span class={styles.edge}>
            <Splitter
              of="start"
              label={t('tree.width')}
              value={side.width()}
              least={LEAST}
              most={MOST}
              onChange={side.widen}
              onReset={() => side.widen(USUAL, true)}
            />
          </span>
        </div>
        <div class={styles.main}>
          <div class={styles.strip}>
            <Show when={side.isHidden()}>
              <IconButton
                small
                icon={iconPanelLeftOpen}
                label={t('tree.unhide')}
                keys="mod+b"
                onClick={() => side.hide(false)}
              />
            </Show>
            <FileTabs
              id={id}
              tabs={state.place().tabs}
              open={state.open()}
              unsaved={unsavedOn(box)}
              onShow={(path) => state.show(path)}
              onKeep={state.keep}
              onClose={state.close}
            />
          </div>
          <Show when={state.front()} keyed fallback={<p class={styles.pick}>{t('tree.pick')}</p>}>
            {({ path, isChange }) => (
              <div
                id={`${id}-file`}
                class={styles.front}
                role="tabpanel"
                aria-labelledby={`${id}-tab`}
              >
                <FilePane
                  box={box}
                  path={path}
                  change={here.files().get(path)}
                  root={here.around(path)?.root}
                  commit={here.around(path)?.said.repo?.commit ?? undefined}
                  isChange={isChange}
                  to={state.toOf(path)}
                  top={state.place().seen[0]?.top}
                  onTop={(top) => state.scrolls('file', top)}
                  onBack={() => leave(path)}
                  onGo={(to, line) => state.show(to, { line, isChange: false, keys: 'file' })}
                  onSaved={(written) => repos.touched(box, [path, written])}
                  onEdited={state.keep}
                  onNextFile={(way) => nextFile(path, way)}
                />
              </div>
            )}
          </Show>
        </div>
      </div>
    </Sheet>
  );
}
