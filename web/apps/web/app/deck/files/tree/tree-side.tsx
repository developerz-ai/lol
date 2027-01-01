// "Files" beside the file that is read: what was typed and not saved, the folder one is in, its
// tree, and what is asked or refused of it.

import type { JSX } from '@solidjs/web';
import type { ChangedFile, Problem } from '@web/protocol';
import { createMemo, createSignal, For, flush, onCleanup, Show, untrack } from 'solid-js';
import { asSeen, asShown } from '../../parts/from-relay';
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
import { above, from, inFolder, nameOf, shownName } from '../paths';
import type { ReposHere } from '../repos-here';
import type { FilesState } from '../window-state';
import { usePlainWords } from '../words';
import { Crumbs } from './crumbs';
import { isOther } from './deeds';
import type { Leads } from './leads';
import type { TreeModel } from './model';
import { targetOf } from './name';
import { type Entry, type Point, PopMenu } from './pop-menu';
import { type Question, Questions } from './questions';
import type { Item } from './rows';
import { Tree } from './tree';
import styles from './tree.module.scss';

type ToDelete = Extract<Question, { readonly ask: 'delete' }>;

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
  /** Without a row it is that of the folder on top. */
  const [menu, setMenu] = createSignal<{ readonly item: Item | undefined; readonly at: Point }>();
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
  /** One after the other: a file can be there, and its name taken, while something else is asked. */
  const waiting: Question[] = [];
  const ask = (next: Question): void => {
    if (untrack(question) !== undefined) {
      waiting.push(next);
      return;
    }
    // What was said of the others that were dropped with it stays.
    if (next.ask !== 'replace') setWhy(undefined);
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
  /**
   * A file of this device into this folder, in place of the one that they have `seen` there. Answers
   * with what has its name and nobody has said may go: that is never replaced.
   */
  const bringOne = async (
    dir: string,
    file: File,
    seen: string | undefined,
  ): Promise<string | undefined> => {
    const path = inFolder(dir, file.name);
    const say = (code: string, message: string): undefined => {
      setWhy({ code, message: `${shownName(`/${file.name}`)}: ${message}` });
    };
    if (targetOf(dir, file.name) !== path) return say('invalid_name', t('tree.name.bad'));
    const there = untrack(() => model.itemAt(path));
    try {
      // Seen in the tree: whoever says no has not waited for all of it to be sent.
      const isTaken = seen === undefined && there?.kind === 'file' && !there.isGone;
      const taken = isTaken ? await deeds.seenAt(path) : undefined;
      if (taken !== undefined) return taken;
      await model.bring(dir, file, seen);
      return undefined;
    } catch (error) {
      const problem = problemOf(error);
      const isOther = problem.code === 'exists' || problem.code === 'changed';
      const taken = isOther ? await deeds.seenAt(path).catch(() => undefined) : undefined;
      return taken ?? say(problem.code, words(problem));
    }
  };
  /** What has such a name already is asked about, all at once; and again what is another by then. */
  const bring = async (
    files: readonly File[],
    dir: string,
    seen?: ReadonlyMap<File, string>,
  ): Promise<void> => {
    setWhy(undefined);
    const all = new Map<File, string>();
    await Promise.all(
      files.map(async (file) => {
        const taken = await bringOne(dir, file, seen?.get(file));
        if (taken !== undefined) all.set(file, taken);
      }),
    );
    if (all.size > 0) ask({ ask: 'replace', path: dir, files: all, isAgain: seen !== undefined });
  };
  /** Of a file in a repository: git says something else of it than when they were asked. */
  const isWrittenSince = (asked: ToDelete, now: ChangedFile | undefined): boolean =>
    now?.state !== 'gone' && (now?.state !== asked.change?.state || now?.at !== asked.change?.at);
  /** Answers with what is to be asked now, where it is another one than was seen. */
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
    const message = t(`tree.other.${kind}`, { name: shownName(path) });
    setWhy({ code: 'changed', message });
    return undefined;
  };
  const askDelete = ({ path, kind }: Item): void => {
    const change = kind === 'file' ? untrack(here.files).get(path) : undefined;
    ask({ ask: 'delete', path, kind, change });
  };
  /** What is asked as soon as this question is closed. */
  let next: Question | undefined;
  const answered = async (asked: Question): Promise<void> => {
    if (asked.ask === 'move') await deeds.move(asked.path, asked.to);
    // How far it is stands in the tree, and not under the question.
    else if (asked.ask === 'replace') void bring([...asked.files.keys()], asked.path, asked.files);
    else next = await remove(asked);
  };
  const foldAll: Entry = { label: t('tree.foldAll'), onSelect: model.foldAll };
  const entriesOfTop = (): readonly (readonly Entry[])[] => {
    const dir = untrack(state.dir);
    return [
      [
        { label: t('tree.newFile'), keys: 'newFile', onSelect: () => begin('file', dir) },
        { label: t('tree.newFolder'), onSelect: () => begin('dir', dir) },
      ],
      [foldAll],
    ];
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
        { label: t('tree.newFile'), keys: 'newFile', onSelect: () => begin('file', dir) },
        { label: t('tree.newFolder'), onSelect: () => begin('dir', dir) },
      ],
      [
        { label: t('tree.rename'), keys: 'rename', onSelect: () => model.rename(item) },
        {
          label: t('tree.delete'),
          keys: 'delete',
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
        { label: t('tree.copy'), keys: 'copyPath', onSelect: () => copy(path) },
        ...(inRepo === path
          ? []
          : [{ label: t('tree.copyShort'), onSelect: () => copy(inRepo) } as const]),
      ],
      leading,
      kind === 'dir' ? [foldAll] : [],
      change === undefined
        ? []
        : [
            {
              label: t('tree.changes'),
              onSelect: () => state.show(path, { isChange: true, keys: 'file' }),
            },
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
                  title={asShown(path)}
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
      />
      <Show when={why()}>{(problem) => <Trouble inline problem={problem()} />}</Show>
      <For each={troubles()}>{(problem) => <Trouble inline problem={problem} />}</For>
      <Show when={here.repos().some(({ said }) => said.more)}>
        <p class={styles.note}>{t('tree.moreChanged')}</p>
      </Show>
      <Tree
        model={model}
        state={state}
        known={known}
        focus={(take) => {
          takeKeys = take;
        }}
        onDrawn={drawn}
        onCopy={copy}
        onDelete={askDelete}
        onDrop={drop}
        onBring={(files, dir) => void bring(files, dir)}
        onFolder={() => setWhy({ code: 'folder', message: t('tree.noFolders') })}
        onMenu={(item, at) => {
          // A finger that stays is told twice, by the browser and by us.
          const was = untrack(menu);
          if (was !== undefined && was.item?.path === item?.path) return;
          over(true);
          setMenu({ item, at });
        }}
      />
      <Show when={menu()} keyed>
        {({ item, at }) => (
          <PopMenu
            label={t('tree.menu', { name: item?.name ?? shownName(state.dir()) })}
            at={at}
            groups={item === undefined ? entriesOfTop() : entriesOf(item)}
            onClose={(isBack) => {
              setMenu(undefined);
              over(false);
              flush();
              if (!isBack) return;
              if (item !== undefined) model.setActive(item.path);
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
              const then = next ?? waiting.shift();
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
