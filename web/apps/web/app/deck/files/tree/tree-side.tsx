// "Files" beside the file that is read: what was typed and not saved, the folder one is in, its
// tree, and what is asked or refused of it.

import type { JSX } from '@solidjs/web';
import type { ChangedFile, Problem } from '@web/protocol';
import { createMemo, createSignal, For, flush, onCleanup, Show, untrack } from 'solid-js';
import { asSeen } from '../../parts/from-relay';
import { createMedia, ROOMY } from '../../parts/media';
import { PathText } from '../../parts/path-text';
import { useT } from '../../parts/text';
import { useToast } from '../../parts/toast';
import { Trouble } from '../../parts/trouble';
import { problemOf } from '../../store/error';
import type { DeckId } from '../../store/types';
import { unsavedOn } from '../drafts';
import { FileIcon } from '../file-icon';
import type { Names } from '../names';
import { above, from, nameOf } from '../paths';
import type { ReposHere } from '../repos-here';
import type { FilesState } from '../window-state';
import { usePlainWords } from '../words';
import { Crumbs } from './crumbs';
import { isOther } from './deeds';
import type { Leads } from './leads';
import type { TreeModel } from './model';
import { type Entry, type Point, PopMenu } from './pop-menu';
import { type Question, Questions } from './questions';
import type { Item } from './rows';
import { Tree } from './tree';
import styles from './tree.module.scss';

type ToDelete = Extract<Question, { readonly ask: 'delete' }>;
type ToRestore = Extract<Question, { readonly ask: 'restore' }>;

export interface TreeSideProps {
  readonly box: DeckId;
  readonly model: TreeModel;
  readonly state: FilesState;
  readonly here: ReposHere;
  readonly names: Names;
  readonly leads: Leads;
  /** Somebody came by a path: its row is wanted, and not what was in sight the last time. */
  readonly isLed: boolean;
  /** A dialog or a menu lies over it: the keys of the window are not meant for the window. */
  readonly onOver: (is: boolean) => void;
}

export function TreeSide(props: TreeSideProps): JSX.Element {
  const t = useT();
  const toast = useToast();
  const words = usePlainWords();
  const { box, model, state, here, names, leads, isLed } = untrack(() => ({
    ...{ box: props.box, model: props.model, state: props.state, here: props.here },
    ...{ names: props.names, leads: props.leads, isLed: props.isLed },
  }));
  const { deeds } = model;
  const isRoomy = createMedia(ROOMY);
  /**
   * What was typed and not saved is reached from here, also when its file is gone from the tree.
   * Beside its tab, which says so with a dot, it would only move the tree at the first letter.
   */
  const unsaved = createMemo(() => {
    const tabs = isRoomy() ? state.place().tabs : [];
    return unsavedOn(box).filter((path) => !tabs.some((tab) => tab.path === path));
  });
  /** As short as it is said elsewhere: from its repository. */
  const short = (path: string): string => {
    const repo = here.around(path)?.said.repo?.root;
    return repo === undefined ? path : from(repo, path);
  };
  const root = createMemo(() => here.around(state.dir())?.said.repo?.root);
  const [menu, setMenu] = createSignal<{ readonly item: Item; readonly at: Point }>();
  const [question, setQuestion] = createSignal<Question>();
  /** Why the last thing that was done here was not done. */
  const [why, setWhy] = createSignal<Problem>();
  let takeKeys = (_how?: FocusOptions): void => {};
  const over = (is: boolean): void => props.onOver(is);
  onCleanup(() => over(false));

  const fail = (error: unknown): void => {
    const problem = problemOf(error);
    setWhy({ code: problem.code, message: words(problem) });
  };
  const dared = (work: Promise<unknown>): void => {
    setWhy(undefined);
    work.catch(fail);
  };
  const ask = (next: Question): void => {
    setWhy(undefined);
    over(true);
    setQuestion(next);
  };
  const copy = (text: string): void => {
    navigator.clipboard.writeText(asSeen(text)).then(() => toast.say(t('tree.copied')), toast.fail);
  };
  const begin = (kind: 'dir' | 'file', dir: string): void => {
    setWhy(undefined);
    model.begin(kind, dir);
  };
  const drop = (item: Item, dir: string): void => {
    const to = model.landing(item, dir);
    if (to === undefined) return;
    // A folder takes much along, and a hand slips.
    if (item.kind === 'dir') ask({ ask: 'move', path: item.path, to });
    else dared(deeds.move(item.path, to));
  };
  const nothingDone = (path: string): void => {
    setWhy({ code: 'changed', message: t('tree.other.changed', { name: nameOf(path) }) });
  };
  /** By what the relay knows the one that is in sight; `undefined`: there is nothing to go back to. */
  const seenOf = ({ path, isGone }: Item): number | null | undefined => {
    const { state: is, at } = untrack(here.files).get(path) ?? {};
    if (isGone) return is === 'gone' ? null : undefined;
    return is === 'changed' ? at : undefined;
  };
  /** Answers with what is to be asked now, where it is another one than was seen. */
  const rollBack = async (asked: ToRestore): Promise<Question | undefined> => {
    const { path, seen, isStaged } = asked;
    try {
      await deeds.restore(path, seen, isStaged);
      return undefined;
    } catch (error) {
      if (!isOther(error)) throw error;
    }
    const now = await deeds.changeOf(path);
    const isApart = now?.isStagedApart === true;
    const next = { ask: 'restore', path, isStaged: isApart, isAgain: true } as const;
    if (now?.state === 'changed' && now.at !== undefined) return { ...next, seen: now.at };
    // Gone as before, so it was for what is staged. Told of that once, something else is there.
    if (now?.state === 'gone' && isApart && !isStaged) return { ...next, seen: null };
    nothingDone(path);
    return undefined;
  };
  /** Of a file in a repository: git says something else of it than when they were asked. */
  const isWrittenSince = (asked: ToDelete, now: ChangedFile | undefined): boolean =>
    now?.state !== 'gone' && (now?.state !== asked.change?.state || now?.at !== asked.change?.at);
  const remove = async (asked: ToDelete): Promise<Question | undefined> => {
    const { path, kind, change } = asked;
    // The relay is told when it was written, but of one that is as in the last commit nobody knows.
    if (kind === 'file' && untrack(() => here.around(path))?.said.repo !== undefined) {
      const now = await deeds.changeOf(path);
      if (isWrittenSince(asked, now)) return { ...asked, change: now, isAgain: true };
    }
    try {
      await deeds.remove(path, kind, change?.at);
      return undefined;
    } catch (error) {
      if (!isOther(error)) throw error;
    }
    if (kind === 'file' && untrack(() => model.itemAt(path))?.kind === kind) {
      return { ...asked, change: await deeds.changeOf(path), isAgain: true };
    }
    const message = t(`tree.other.${kind}`, { name: nameOf(path) });
    setWhy({ code: 'changed', message });
    return undefined;
  };
  const askDelete = ({ path, kind }: Item): void => {
    const change = kind === 'file' ? untrack(here.files).get(path) : undefined;
    ask({ ask: 'delete', path, kind, change });
  };
  const restore = (item: Item): void => {
    const { path } = item;
    // Of this moment: the menu may have been open for a while.
    const seen = seenOf(item);
    if (seen === undefined) {
      nothingDone(path);
      return;
    }
    const isStaged = untrack(here.files).get(path)?.isStagedApart === true;
    const asked = { ask: 'restore', path, seen, isStaged } as const;
    // Of what is gone, and nowhere else, nothing can be lost by it.
    if (seen === null && !isStaged && deeds.drafts(path).length === 0) {
      dared(rollBack(asked).then((then) => then && ask(then)));
    } else ask(asked);
  };
  /** What is asked as soon as this question is closed. */
  let next: Question | undefined;
  const answered = async (asked: Question): Promise<void> => {
    if (asked.ask === 'move') await deeds.move(asked.path, asked.to);
    else next = await (asked.ask === 'delete' ? remove(asked) : rollBack(asked));
  };
  const entriesOf = (item: Item): readonly (readonly Entry[])[] => {
    const { path, kind, isGone } = item;
    const dir = kind === 'dir' ? path : above(path);
    const repo = here.around(path)?.said.repo?.root;
    const change = here.files().get(path);
    const inRepo = repo === undefined ? path : from(repo, path);
    const lead = (): void => {
      setWhy(undefined);
      leads.terminal(dir).catch(fail);
    };
    const there: readonly (readonly Entry[])[] = [
      [
        { label: t('tree.newFile'), onSelect: () => begin('file', dir) },
        { label: t('tree.newFolder'), onSelect: () => begin('dir', dir) },
      ],
      [
        { label: t('tree.rename'), onSelect: () => model.rename(item) },
        {
          label: t('tree.delete'),
          onSelect: () => askDelete(item),
          isDanger: true,
        },
      ],
      [
        { label: t('tree.terminal'), onSelect: lead },
        { label: t('tree.task'), onSelect: () => leads.task(path, kind, repo) },
      ],
    ];
    const [making = [], changing = [], leading = []] = isGone ? [] : there;
    return [
      making,
      changing,
      [
        { label: t('tree.copy'), onSelect: () => copy(path) },
        ...(inRepo === path
          ? []
          : [{ label: t('tree.copyShort'), onSelect: () => copy(inRepo) } as const]),
      ],
      leading,
      change === undefined
        ? []
        : [
            {
              label: t('tree.changes'),
              onSelect: () => state.show(path, { isChange: true, keys: 'file' }),
            },
            // What is new has nothing to go back to: to take it away is to delete it.
            ...(seenOf(item) === undefined
              ? []
              : [{ label: t('tree.restore'), onSelect: () => restore(item) } as const]),
          ],
    ];
  };

  let scroller: HTMLElement | undefined;
  /** What the tree was scrolled to: its rows come one folder after the other. */
  let scroll = isLed ? 0 : untrack(state.place).scroll;
  const drawn = (): void => {
    if (scroller === undefined) return;
    if (scroll > 0) {
      scroller.scrollTop = scroll;
      if (scroller.scrollTop >= scroll - 1) scroll = 0;
    }
    // They have waited here for the first row.
    if (document.activeElement === scroller) takeKeys({ preventScroll: true });
  };
  const byHand = (): void => {
    scroll = 0;
  };
  const known = isLed ? undefined : untrack(state.open);
  /** All repositories in the tree in one line each: why one could not say what is changed. */
  const troubles = createMemo(() => here.repos().flatMap(({ said }) => said.why ?? []));
  return (
    <nav
      ref={(element) => {
        scroller = element;
        element.addEventListener('keydown', byHand);
      }}
      class={styles.side}
      aria-label={t('tree.title')}
      data-keys
      tabindex={-1}
      onFocus={(event) => {
        if (event.target === event.currentTarget) takeKeys({ preventScroll: true });
      }}
      onScroll={() => {
        if (scroll === 0) state.scrolls('tree', scroller?.scrollTop ?? 0);
      }}
      onWheel={byHand}
      onPointerDown={byHand}
    >
      <Show when={unsaved().length > 0}>
        <h3 class={styles.group}>{t('deck.files.unsaved')}</h3>
        <ul class={styles.unsaved}>
          <For each={unsaved()}>
            {(path) => (
              <li>
                <button
                  type="button"
                  class={styles.row}
                  aria-current={state.open() === path ? 'true' : undefined}
                  title={path}
                  onClick={() => state.show(path, { isKept: true, isChange: false })}
                >
                  <FileIcon name={nameOf(path)} />
                  <span class={styles.name}>
                    <PathText path={short(path)} />
                  </span>
                </button>
              </li>
            )}
          </For>
        </ul>
      </Show>
      <Crumbs
        dir={state.dir()}
        root={root()}
        onLead={state.lead}
        onNew={(kind) => begin(kind, untrack(state.dir))}
        onFoldAll={model.foldAll}
      />
      <Show when={why()}>{(problem) => <Trouble inline problem={problem()} />}</Show>
      <For each={troubles()}>{(problem) => <Trouble inline problem={problem} />}</For>
      <Show when={here.repos().some(({ said }) => said.more)}>
        <p class={styles.note}>{t('tree.moreChanged')}</p>
      </Show>
      <Tree
        model={model}
        state={state}
        here={here}
        known={known}
        focus={(take) => {
          takeKeys = take;
        }}
        onDrawn={drawn}
        onCopy={copy}
        onDelete={askDelete}
        onDrop={drop}
        onMenu={(item, at) => {
          // A finger that stays is told twice, by the browser and by us.
          if (untrack(menu)?.item.top === item.top) return;
          over(true);
          setMenu({ item, at });
        }}
      />
      <Show when={menu()} keyed>
        {({ item, at }) => (
          <PopMenu
            label={t('tree.menu', { name: item.name })}
            at={at}
            groups={entriesOf(item)}
            onClose={(isBack) => {
              setMenu(undefined);
              over(false);
              flush();
              if (!isBack) return;
              model.setActive(item.top);
              flush();
              takeKeys();
            }}
          />
        )}
      </Show>
      <Show when={question()} keyed>
        {(asked) => (
          <Questions
            question={asked}
            deeds={deeds}
            here={here}
            names={names}
            dir={state.dir()}
            onYes={() => answered(asked)}
            onClose={() => {
              const then = next;
              next = undefined;
              setQuestion(then);
              if (then !== undefined) return;
              over(false);
              flush();
              takeKeys();
            }}
          />
        )}
      </Show>
    </nav>
  );
}
