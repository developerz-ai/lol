// The rows of the tree under the hand: which one has the keys, what a press, a letter or a drag does
// to them. What stands in them comes from the model.

import type { JSX } from '@solidjs/web';
import { bindLongPress } from '@ultimat3/ui';
import {
  createEffect,
  createMemo,
  createSignal,
  For,
  flush,
  Match,
  onCleanup,
  onSettled,
  Switch,
  untrack,
} from 'solid-js';
import { isApple } from '../../parts/key-names';
import { useT } from '../../parts/text';
import { useToast } from '../../parts/toast';
import { Trouble } from '../../parts/trouble';
import { later } from '../../term/browser-host';
import { above } from '../paths';
import { isField } from '../window-keys';
import type { FilesState } from '../window-state';
import { createTyping, treeKey } from './keys';
import type { TreeModel } from './model';
import { NameField } from './name-field';
import type { Point } from './pop-menu';
import { ArrivalLine, TreeLine } from './row';
import { groupsOf, type Item, isItem, keyOf } from './rows';
import styles from './tree.module.scss';

export interface TreeProps {
  readonly model: TreeModel;
  readonly state: FilesState;
  /** The file in front when the window came back: the tree is scrolled as it was, and not to it. */
  readonly known: string | undefined;
  /** Without a row it is the menu of the folder on top. */
  readonly onMenu: (item: Item | undefined, at: Point) => void;
  readonly onDelete: (item: Item) => void;
  readonly onCopy: (path: string) => void;
  /** This row was dropped on this folder. */
  readonly onDrop: (item: Item, dir: string) => void;
  /** Files of this device were dropped on this folder. */
  readonly onBring: (files: readonly File[], dir: string) => void;
  /** And a folder among them, which a browser does not send. */
  readonly onFolder: () => void;
  /** There are more rows than a moment ago, or others. */
  readonly onDrawn: () => void;
  /** Hands out how the row that Tab leads to gets the keys. */
  readonly focus: (take: (how?: FocusOptions) => void) => void;
}

/** From here on it is worth it that a browser leaves them out while they are not seen. */
const MANY = 50;
/** So long a drag rests on a folder that is closed before it opens. */
const REST_MS = 600;

/** From outside of the page: what is in it is told only once it is dropped. */
export const holdsFiles = (event: DragEvent): boolean =>
  event.dataTransfer?.types.includes('Files') === true;

export function Tree(props: TreeProps): JSX.Element {
  const t = useT();
  const toast = useToast();
  const { model, state } = untrack(() => ({ model: props.model, state: props.state }));
  let root!: HTMLElement;
  const lines = new Map<string, HTMLElement>();
  const typing = createTyping();
  const rows = () => model.shown().rows;
  const groups = createMemo(() => groupsOf(rows()));

  const go = (to: Item | undefined, how?: FocusOptions): void => {
    if (to === undefined) return;
    model.setActive(to.path);
    lines.get(to.path)?.focus(how);
  };
  const take = (how?: FocusOptions): void => go(untrack(model.stop), how);
  /** By a hand or a key, after something has changed: once that is drawn. */
  const takeDrawn = (): void => {
    flush();
    take();
  };
  untrack(() => props.focus(take));

  const show = (item: Item, isKept: boolean): void => {
    const { path, isGone } = item;
    // Of one that is gone there is what it was, and nothing else.
    state.show(path, { isKept, isChange: isGone, keys: isKept ? 'file' : undefined });
  };
  const press = (item: Item): void => {
    if (item.kind === 'dir') model.toggle(item, !item.isOpen);
    else show(item, false);
  };
  const keys = (item: Item, event: KeyboardEvent): void => {
    const next = typing(untrack(rows), item, event, event.timeStamp);
    const it =
      next === undefined
        ? treeKey(untrack(rows), item, event, isApple(navigator.platform))
        : undefined;
    if (next === undefined && it === undefined) return;
    // What is marked somewhere is what is to be copied.
    if (it?.does === 'copy' && document.getSelection()?.isCollapsed === false) return;
    event.preventDefault();
    if (next !== undefined) go(next);
    if (it === undefined) return;
    if (it.does === 'go') go(it.to);
    else if (it.does === 'unfold' || it.does === 'fold') model.toggle(it.on, it.does === 'unfold');
    else if (it.does === 'show') show(it.on, untrack(state.open) === it.on.path);
    else if (it.does === 'copy') props.onCopy(it.on.path);
    else if (it.on.isGone) return;
    else if (it.does === 'rename') model.rename(it.on);
    else props.onDelete(it.on);
  };

  /** One row has it at a time: the two that it concerns are told, and not each of thousands asked. */
  const one = (which: () => Item | undefined, tell: (line: Element, is: boolean) => void): void => {
    let last: Element | undefined;
    createEffect(
      () => ({ path: which()?.path, groups: groups() }),
      ({ path }) => {
        const line = path === undefined ? undefined : lines.get(path);
        if (last !== undefined && last !== line) tell(last, false);
        if (line !== undefined) tell(line, true);
        last = line;
      },
    );
  };
  const [landing, setLanding] = createSignal<string>();
  // The one that Tab leads to, the one whose file is in front, the folder something is held over.
  one(model.stop, (line, is) => line.setAttribute('tabindex', is ? '0' : '-1'));
  one(
    () => model.itemAt(state.open()),
    (line, is) => line.setAttribute('aria-selected', `${is}`),
  );
  one(
    () => model.itemAt(landing()),
    (line, is) => {
      if (is) line.setAttribute('data-landing', 'true');
      else line.removeAttribute('data-landing');
    },
  );

  // A row that is gone while it has the keys leaves them to the next one.
  createEffect(
    () => {
      rows();
      const { activeElement } = document;
      return [...lines.values()].some((each) => each === activeElement);
    },
    (had) => {
      props.onDrawn();
      const isLost = had && (document.activeElement ?? document.body) === document.body;
      if (isLost && untrack(model.field) === undefined) take();
    },
  );

  /** The file whose row was brought into sight: once, and not whenever a folder is read again. */
  let seen = untrack(() => props.known);
  createEffect(
    () => ({ path: state.open(), item: model.itemAt(state.open()) }),
    ({ path, item }) => {
      const to = path === undefined ? seen : path === seen ? undefined : item?.path;
      const line = to === undefined ? undefined : lines.get(to);
      if (path === undefined) seen = undefined;
      else if (line !== undefined) seen = path;
      line?.scrollIntoView({ block: 'nearest' });
    },
  );

  const itemOn = (event: { readonly target: EventTarget | null }): Item | undefined => {
    const line = (event.target as Partial<Element> | null)?.closest?.('[data-path]');
    return untrack(() => model.itemAt(line?.getAttribute('data-path') ?? undefined));
  };
  let dragged: Item | undefined;
  let callOff = (): void => {};
  const land = (dir: string | undefined): void => {
    if (dir === untrack(landing)) return;
    callOff();
    setLanding(dir);
    const item = untrack(() => model.itemAt(dir));
    if (dir === undefined || item === undefined || item.isOpen) return;
    callOff = later(() => model.toggle(item, true), REST_MS);
  };
  onCleanup(() => callOff());
  /** The folder something is held over: that of a file, the one on top where there is no row. */
  const over = (event: DragEvent): string | undefined => {
    const item = itemOn(event);
    const dir =
      item === undefined ? untrack(state.dir) : item.kind === 'dir' ? item.path : above(item.path);
    if (dragged === undefined) return holdsFiles(event) ? dir : undefined;
    return model.landing(dragged, dir) === undefined ? undefined : dir;
  };
  const bring = ({ dataTransfer }: DragEvent, dir: string): void => {
    const all = [...(dataTransfer?.items ?? [])].filter(({ kind }) => kind === 'file');
    const isFolder = all.map((each) => each.webkitGetAsEntry?.()?.isDirectory === true);
    const files = [...(dataTransfer?.files ?? [])].filter((_, at) => isFolder[at] !== true);
    if (files.length > 0) props.onBring(files, dir);
    if (isFolder.includes(true)) props.onFolder();
  };
  /** Where a finger has come down: it is told only that it has stayed there. */
  let down: { readonly item: Item | undefined; readonly at: Point } | undefined;
  onSettled(() =>
    bindLongPress(root, () => {
      if (down !== undefined) props.onMenu(down.item, down.at);
    }),
  );
  return (
    <div
      ref={(element) => {
        root = element;
      }}
      class={styles.tree}
      role="tree"
      aria-label={t('tree.title')}
      data-landing={landing() === state.dir() ? 'true' : undefined}
      onPointerDown={(event) => {
        down = { item: itemOn(event), at: { x: event.clientX, y: event.clientY } };
        // Under a finger a press that stays opens the menu.
        const line = (event.target as Partial<Element> | null)?.closest?.('[data-path]');
        line?.setAttribute('draggable', event.pointerType === 'mouse' ? 'true' : 'false');
      }}
      onContextMenu={(event) => {
        // A row has answered itself; in the field for a name it is the browser's own.
        if (event.defaultPrevented || isField(event.target)) return;
        event.preventDefault();
        props.onMenu(undefined, { x: event.clientX, y: event.clientY });
      }}
      onDragStart={(event) => {
        dragged = itemOn(event);
        if (dragged === undefined || dragged.isGone) {
          dragged = undefined;
          event.preventDefault();
          return;
        }
        event.dataTransfer?.setData('text/plain', dragged.path);
        if (event.dataTransfer) event.dataTransfer.effectAllowed = 'move';
      }}
      onDragOver={(event) => {
        const dir = over(event);
        land(dir);
        if (dir !== undefined) event.preventDefault();
      }}
      onDragLeave={(event) => {
        if (!root.contains(event.relatedTarget as Node | null)) land(undefined);
      }}
      onDrop={(event) => {
        const [item, dir] = [dragged, over(event)];
        land(undefined);
        dragged = undefined;
        if (dir === undefined) return;
        event.preventDefault();
        if (item === undefined) bring(event, dir);
        else props.onDrop(item, dir);
      }}
      onDragEnd={() => {
        dragged = undefined;
        land(undefined);
      }}
    >
      <For each={groups()} keyed={(group) => group.key}>
        {(group) => (
          <div
            class={group().rows.length < MANY ? undefined : styles.many}
            style={{ '--rows': `${group().rows.length}` }}
            role="none"
          >
            <For each={group().rows} keyed={keyOf}>
              {(row) => {
                const level = (): number => row().level;
                const item = (): Item | undefined => {
                  const now = row();
                  return isItem(now) ? now : undefined;
                };
                const note = (): 'empty' | 'more' | undefined => {
                  const now = row();
                  return now.kind === 'note' ? now.says : undefined;
                };
                const arrival = () => {
                  const now = row();
                  return now.kind === 'arrival' ? now.of : undefined;
                };
                const why = () => {
                  const now = row();
                  return now.kind === 'trouble' ? now.why : undefined;
                };
                const naming = () => (row().kind === 'field' ? model.field() : undefined);
                return (
                  <Switch>
                    <Match when={item()}>
                      {(it) => {
                        const path = untrack(() => it().path);
                        let mine: HTMLElement | undefined;
                        onCleanup(() => {
                          if (lines.get(path) === mine) lines.delete(path);
                        });
                        return (
                          <TreeLine
                            ref={(line) => {
                              mine = line;
                              lines.set(path, line);
                            }}
                            item={it()}
                            onPress={() => press(it())}
                            onTwice={() => {
                              if (it().kind === 'file') show(it(), true);
                            }}
                            onKeyDown={(event) => keys(it(), event)}
                            onFocus={() => model.setActive(path)}
                            onMenu={(at) => props.onMenu(it(), at)}
                          />
                        );
                      }}
                    </Match>
                    <Match when={naming()} keyed>
                      {(now) => (
                        <NameField
                          naming={now}
                          top={state.dir()}
                          level={level()}
                          list={(dir) => model.folders.of(dir).list}
                          onName={(path, waiting) =>
                            model.name(now, path, waiting).then(
                              (isBack) => {
                                // Not from who has gone on: with its row the field can be gone.
                                const on = document.activeElement;
                                const isHere =
                                  on === document.body || (isField(on) && root.contains(on));
                                if (isBack && isHere) takeDrawn();
                              },
                              (error) => {
                                if (naming() === now) throw error;
                                toast.fail(error);
                              },
                            )
                          }
                          onLeave={(isBack) => {
                            model.leave();
                            if (isBack) takeDrawn();
                          }}
                        />
                      )}
                    </Match>
                    <Match when={arrival()}>
                      {(it) => <ArrivalLine of={it()} level={level()} onGiveUp={model.giveUp} />}
                    </Match>
                    <Match when={note()}>
                      {(says) => (
                        <p class={styles.note} role="none" style={{ '--level': `${level()}` }}>
                          {t(`tree.${says()}`)}
                        </p>
                      )}
                    </Match>
                    <Match when={why()}>
                      {(problem) => (
                        <div role="none" style={{ '--level': `${level()}` }} class={styles.note}>
                          <Trouble inline problem={problem()} />
                        </div>
                      )}
                    </Match>
                  </Switch>
                );
              }}
            </For>
          </div>
        )}
      </For>
    </div>
  );
}
