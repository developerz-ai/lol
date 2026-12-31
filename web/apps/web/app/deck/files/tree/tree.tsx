// The rows of the tree under the hand: which one has the keys, what a press, a letter or a drag does
// to them. What stands in them comes from the model.

import type { JSX } from '@solidjs/web';
import { bindLongPress } from '@ultimat3/ui';
import {
  createEffect,
  createSignal,
  For,
  flush,
  Match,
  onCleanup,
  onSettled,
  Switch,
  untrack,
} from 'solid-js';
import { useT } from '../../parts/text';
import { Trouble } from '../../parts/trouble';
import { later } from '../../term/browser-host';
import { above } from '../paths';
import type { ReposHere } from '../repos-here';
import type { FilesState } from '../window-state';
import { createTyping, treeKey } from './keys';
import type { TreeModel } from './model';
import { NameField } from './name-field';
import type { Point } from './pop-menu';
import { TreeLine } from './row';
import { type Item, isItem, keyOf } from './rows';
import styles from './tree.module.scss';

export interface TreeProps {
  readonly model: TreeModel;
  readonly state: FilesState;
  readonly here: ReposHere;
  /** The file in front when the window came back: the tree is scrolled as it was, and not to it. */
  readonly known: string | undefined;
  readonly onMenu: (item: Item, at: Point) => void;
  readonly onDelete: (item: Item) => void;
  readonly onCopy: (path: string) => void;
  /** This row was dropped on this folder. */
  readonly onDrop: (item: Item, dir: string) => void;
  /** There are more rows than a moment ago, or others. */
  readonly onDrawn: () => void;
  /** Hands out how the row that Tab leads to gets the keys. */
  readonly focus: (take: (how?: FocusOptions) => void) => void;
}

/** So long a drag rests on a folder that is closed before it opens. */
const REST_MS = 600;

export function Tree(props: TreeProps): JSX.Element {
  const t = useT();
  const { model, state, here } = untrack(() => ({
    ...{ model: props.model, state: props.state, here: props.here },
  }));
  let root!: HTMLElement;
  const buttons = new Map<string, HTMLElement>();
  const typing = createTyping();
  const rows = () => model.shown().rows;

  const go = (to: Item | undefined, how?: FocusOptions): void => {
    if (to === undefined) return;
    model.setActive(to.top);
    buttons.get(to.top)?.focus(how);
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
    const it = next === undefined ? treeKey(untrack(rows), item, event) : undefined;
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

  // A row that is gone while it has the keys leaves them to the next one.
  createEffect(
    () => {
      rows();
      const { activeElement } = document;
      return [...buttons.values()].some((each) => each === activeElement);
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
      const to = path === undefined ? seen : path === seen ? undefined : item?.top;
      const button = to === undefined ? undefined : buttons.get(to);
      if (path === undefined) seen = undefined;
      else if (button !== undefined) seen = path;
      button?.scrollIntoView({ block: 'nearest' });
    },
  );

  const itemOn = (event: { readonly target: EventTarget | null }): Item | undefined => {
    const line = (event.target as Partial<Element> | null)?.closest?.('[data-path]');
    return untrack(() => model.itemAt(line?.getAttribute('data-path') ?? undefined));
  };
  let dragged: Item | undefined;
  const [landing, setLanding] = createSignal<string>();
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
    return dragged === undefined || model.landing(dragged, dir) === undefined ? undefined : dir;
  };
  /** Where a finger has come down: it is told only that it has stayed there. */
  let down: { readonly item: Item | undefined; readonly at: Point } | undefined;
  onSettled(() =>
    bindLongPress(root, () => {
      if (down?.item !== undefined) props.onMenu(down.item, down.at);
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
        if (item === undefined || dir === undefined) return;
        event.preventDefault();
        props.onDrop(item, dir);
      }}
      onDragEnd={() => {
        dragged = undefined;
        land(undefined);
      }}
    >
      <For each={rows()} keyed={keyOf}>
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
          const why = () => {
            const now = row();
            return now.kind === 'trouble' ? now.why : undefined;
          };
          const naming = () => (row().kind === 'field' ? model.field() : undefined);
          return (
            <Switch>
              <Match when={item()}>
                {(it) => {
                  const top = untrack(() => it().top);
                  let mine: HTMLElement | undefined;
                  onCleanup(() => {
                    if (buttons.get(top) === mine) buttons.delete(top);
                  });
                  return (
                    <TreeLine
                      ref={(button) => {
                        mine = button;
                        buttons.set(top, button);
                      }}
                      item={it()}
                      change={here.files().get(it().path)}
                      isStop={model.stop()?.top === top}
                      isShown={state.open() === it().path}
                      isLanding={it().kind === 'dir' && landing() === it().path}
                      onPress={() => press(it())}
                      onTwice={() => {
                        if (it().kind === 'file') show(it(), true);
                      }}
                      onKeyDown={(event) => keys(it(), event)}
                      onFocus={() => model.setActive(top)}
                      onMenu={(at) => props.onMenu(it(), at)}
                    />
                  );
                }}
              </Match>
              <Match when={naming()}>
                {(field) => (
                  <NameField
                    naming={field()}
                    level={level()}
                    list={(dir) => model.folders.of(dir).list}
                    onName={async (path) => {
                      const now = field();
                      await model.name(now, path);
                      // A new file is there to be written in: it has them.
                      if (now.kind === 'dir' || now.path !== undefined) takeDrawn();
                    }}
                    onLeave={(isBack) => {
                      model.leave();
                      if (isBack) takeDrawn();
                    }}
                  />
                )}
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
  );
}
