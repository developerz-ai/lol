// One file of text, to read, and to change when somebody asks for it: its text, or how it differs
// from the last commit. It follows whoever else writes it, which is an agent, all the time.

import type { JSX } from '@solidjs/web';
import { type ChangedFile, MAX_FILE_BYTES } from '@web/protocol';
import { createEffect, createMemo, createSignal, flush, onCleanup, Show, untrack } from 'solid-js';
import { hearKeys } from '../nav/shortcuts';
import { Button } from '../parts/button';
import { isApple } from '../parts/key-names';
import { useT } from '../parts/text';
import { Trouble } from '../parts/trouble';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import { Code, type TextHand } from './code';
import { DiffView } from './diff/diff-view';
import { passKey } from './diff/step-key';
import { draftOf } from './drafts';
import { createBefore } from './edit/before';
import { createChanged } from './edit/changed';
import styles from './edit/file.module.scss';
import { FileHead } from './edit/file-head';
import { createHeld } from './edit/held';
import { Notes } from './edit/notes';
import { createRollBack, LateNote, type RollBack, RollBackQuestion } from './edit/roll-back';
import { lineHeight } from './edit/sight';
import { languageIn } from './kinds';
import { type Way, Ways } from './look/ways';

/** Somebody asked for this file by its name, and not by a row of the tree: its keys are wanted. */
export interface Goto {
  readonly path: string;
  /** This one is marked, and in sight. */
  readonly line?: number | undefined;
  /** But the keys stay where they are: somebody walks a list of such lines. */
  readonly isQuiet?: true | undefined;
}

export interface FileViewProps {
  readonly box: DeckId;
  readonly path: string;
  /** A new one each time it is asked for, also when the file is there already. */
  readonly to?: Goto | undefined;
  /** So many lines were above what was in sight when it was left. */
  readonly top?: number | undefined;
  /** Scrolled: so many are now. */
  readonly onTop?: ((top: number) => void) | undefined;
  /** What git says of it. Another one each time it was written, and none once it is as it was. */
  readonly change?: ChangedFile | undefined;
  /** Of the repository it is in. */
  readonly root?: string | undefined;
  /** The last one of that: a file can be written and committed with nothing said of it. */
  readonly commit?: string | undefined;
  /** On a phone the tree is gone while a file is there. */
  readonly onBack: () => void;
  /** With the file it has written: another one, where this is a link. */
  readonly onSaved: (written: string) => void;
  /** Somebody has typed in it. */
  readonly onEdited?: ((path: string) => void) | undefined;
  /** In the view of the changes the next one was asked for after the last, or the one before. */
  readonly onNextFile?: ((way: 1 | -1) => void) | undefined;
}

interface TextProps extends FileViewProps {
  readonly way: 'text' | 'changes';
  readonly onWay: (way: Way) => void;
  /** It can be drawn, too. */
  readonly isDrawn: boolean;
  /** It is no text, or too much of it: somebody else says what it is. */
  readonly onNoText: () => void;
}

const isField = (target: EventTarget | null): boolean =>
  /^(?:INPUT|TEXTAREA)$/.test((target as Partial<Element> | null)?.nodeName ?? '');

export function FileView(props: TextProps): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const { box, path } = untrack(() => ({ box: props.box, path: props.path }));
  const name = path.slice(path.lastIndexOf('/') + 1);
  let hand: TextHand | undefined;
  let changes: HTMLElement | undefined;
  let root: HTMLElement | undefined;

  const held = createHeld(deck, {
    ...{ box, path },
    still: (run) => {
      const change = (): void => {
        run();
        flush();
      };
      if (hand === undefined) change();
      else hand.still(change);
    },
    onSaved: (written) => props.onSaved(written),
    onNoText: () => {
      props.onNoText();
      return true;
    },
    tooLarge: () => ({
      code: 'too_big',
      message: t('edit.tooLarge', { most: MAX_FILE_BYTES / 1024 }),
      fix: t('edit.tooLargeFix'),
    }),
  });
  const { draft, text, ends } = held;
  /** Almost always a file is only looked at. What was typed before is gone on with. */
  const [writes, setWrites] = createSignal(untrack(() => draftOf(box, path)) !== undefined);
  const before = createBefore(deck, {
    ...{ box, path },
    change: () => props.change,
    root: () => props.root,
    commit: () => props.commit,
    isEdited: writes,
  });

  /** Just brought back: git says so a little later. */
  const [isBack, setIsBack] = createSignal(false);
  const isGone = createMemo(
    () =>
      props.change?.state === 'gone' &&
      draft() === undefined &&
      !isBack() &&
      before.why()?.code !== 'invalid',
  );
  /** Another one each time git says something else of it: it was written, or committed. */
  const told = createMemo(() => JSON.stringify([props.commit, props.change]));
  let closed = false;
  onCleanup(() => {
    closed = true;
  });
  /** With nothing in it somebody is about to write it: as a rule they have just made it. */
  const open = async (): Promise<void> => {
    await held.read();
    if (closed || view() !== 'text' || draft() !== undefined || held.known()?.text !== '') return;
    setWrites(true);
    flush();
    if (!isField(document.activeElement)) hand?.focus();
  };
  let hasRead = false;
  createEffect(
    () => ({ told: told(), isGone: isGone() }),
    ({ isGone: none }) => {
      if (none) return;
      void (hasRead ? held.follow() : open());
      hasRead = true;
    },
  );
  createEffect(told, () => void setIsBack(false), { defer: true });

  const now = createMemo((): string | undefined => {
    if (isGone()) return '';
    return held.isThere() ? text() : undefined;
  });
  const { was, hunks, count, isAny } = createChanged({
    ...{ before, text: now },
    change: () => props.change,
    root: () => props.root,
  });
  const ways = createMemo((): readonly Way[] =>
    isGone()
      ? []
      : [
          ...(props.isDrawn ? (['drawn'] as const) : []),
          'text',
          ...(isAny() ? (['changes'] as const) : []),
        ],
  );
  /**
   * What somebody has typed beside what the server has: they are to choose. Or `theirs`: what the
   * server has beside the last commit, although somebody has typed another text.
   */
  const [shows, setShows] = createSignal<'mine' | 'theirs'>();
  const view = createMemo((): 'text' | 'changes' | 'mine' | 'theirs' => {
    if (shows() === 'mine' && held.isBehind()) return 'mine';
    if (shows() === 'theirs' && draft() !== undefined && held.known() !== undefined)
      return 'theirs';
    return isGone() || (props.way === 'changes' && isAny()) ? 'changes' : 'text';
  });

  createEffect(
    () => ({ view: view(), isOver: shows() !== undefined && shows() !== view() }),
    ({ view: now, isOver }) => {
      // Good for once: the next letter that is typed brings nobody back there.
      if (isOver) setShows(undefined);
      if (now === 'text') rollBack.forget();
    },
  );

  const isTheirs = (): boolean => view() === 'theirs';
  const canRevert = (): boolean =>
    (view() === 'changes' || isTheirs()) &&
    // Not of what is not to be seen.
    sides() !== undefined &&
    // Gone for git, and there after all: a commit is to take it away, somebody has written it again.
    (props.change?.state === 'changed' || (props.change?.state === 'gone' && !isGone())) &&
    props.change.was === undefined &&
    held.known() !== undefined;
  const language = createMemo(() => languageIn(name, (isGone() ? was() : now()) ?? ''));
  /** What stands beside what. */
  const sides = createMemo(() => {
    const theirs = held.known()?.text;
    const then = view() === 'mine' ? theirs : (before.text() ?? undefined);
    const isNew = view() !== 'mine' && before.text() === null;
    if (then === undefined && !isNew) return undefined;
    const label = view() === 'mine' ? t('edit.mine', { name }) : t('diff.label', { name });
    return { was: then ?? '', now: (view() === 'theirs' ? theirs : now()) ?? '', label, isNew };
  });

  /** A press on a line among the changes goes there in the text; good until another is asked for. */
  const [own, setOwn] = createSignal<{ readonly to: Goto; readonly over: Goto | undefined }>();
  const to = createMemo((): Goto | undefined => {
    const mine = own();
    return mine !== undefined && mine.over === props.to ? mine.to : props.to;
  });
  const goLine = (line: number): void => {
    setOwn({ to: { path, line }, over: props.to });
    setShows(undefined);
    props.onWay('text');
  };

  const focus = (): void => {
    if (untrack(view) === 'text') hand?.focus();
    else changes?.focus({ preventScroll: true });
  };
  /** The one that was answered last. */
  let went: Goto | undefined;
  /** How far down it is to be, in pixels: the text may come only later, or once more. */
  let aim: ((element: HTMLElement) => number) | undefined;
  /** Where that has scrolled to; somewhere else, and somebody reads on from there. */
  let scrolled = 0;
  /** What was scrolled so, and how far it was the last time: the text goes and comes back. */
  let scroller: HTMLElement | undefined;
  let left: number | undefined;
  createEffect(
    () => ({
      ...{ isThere: held.isThere(), to: to(), now: held.known(), view: view() },
      top: untrack(() => props.top) ?? 0,
    }),
    ({ isThere, to: asked, view: shown, top }) => {
      const isAsked = asked !== undefined && asked !== went;
      went = asked;
      const element = isThere && shown === 'text' ? hand?.view : undefined;
      const isNew = element !== undefined && element !== scroller;
      const line = isAsked ? asked.line : undefined;
      // Not at the very top: the lines before it say where one is.
      if (line !== undefined) {
        aim = (own) => (line - 1) * lineHeight(own) - own.clientHeight / 3;
      } else if (isNew && left !== undefined) {
        const was = left;
        aim = () => was;
      } else aim ??= (own) => top * lineHeight(own);
      if (element !== undefined) {
        if (line !== undefined || isNew || element.scrollTop === scrolled) {
          element.scrollTop = Math.max(0, aim(element));
          scrolled = element.scrollTop;
        }
        scroller = element;
      }
      // The keys scroll it. While it is read they wait here, unless somebody takes them elsewhere.
      if (!(isAsked && asked.isQuiet !== true) && document.activeElement !== root) return;
      if (isThere || shown !== 'text') focus();
      else root?.focus({ preventScroll: true });
    },
  );
  const scroll = (event: { readonly currentTarget: HTMLElement }): void => {
    const { currentTarget: element } = event;
    left = element.scrollTop;
    props.onTop?.(Math.round(left / lineHeight(element)));
  };

  const type = (next: string): void => {
    // With the first letter: it is told once, not with each.
    if (draft() === undefined) props.onEdited?.(path);
    held.type(next);
  };
  const begin = (): void => {
    if (view() !== 'text') {
      setShows(undefined);
      props.onWay('text');
    }
    setWrites(true);
    flush();
    hand?.focus();
  };
  const turn = (): void => {
    if (!writes()) {
      begin();
      return;
    }
    setWrites(false);
    flush();
    hand?.focus();
  };
  const throwAway = (): void => {
    held.drop();
    props.onSaved(path);
    props.onBack();
  };
  const compare = async (isOn: boolean): Promise<void> => {
    if (!isOn) {
      setShows(undefined);
      flush();
      // What was pressed is gone, and the keys with it.
      focus();
      return;
    }
    // After a save that was refused: what the server has by now, and no more word of that.
    if (held.why() !== undefined) await held.read();
    flush();
    setShows(held.isBehind() ? 'mine' : undefined);
    flush();
    focus();
  };
  const rollBack: RollBack = createRollBack(deck, {
    ...{ box, path, held },
    isStaged: () => props.change?.isStagedApart === true,
    isTheirs,
    showTheirs: (isOn) => setShows(isOn ? 'theirs' : undefined),
    onThere: () => {
      // Git says so a little later.
      if (isGone()) setIsBack(true);
    },
    onSaid: () => props.onSaved(path),
  });
  const bringBack = (): void => {
    root?.focus({ preventScroll: true });
    void rollBack.bringBack();
  };

  const press = (event: KeyboardEvent): boolean => {
    const { key, altKey, ctrlKey, metaKey, shiftKey } = event;
    const mod = ctrlKey || metaKey;
    // The browser would save the page.
    if (key.toLowerCase() === 's' && mod && !(altKey || shiftKey)) {
      held.save();
      return true;
    }
    if (mod || altKey) return false;
    if (key === 'e' && !isField(event.target) && ends() !== null && !isGone()) {
      begin();
      return true;
    }
    if (view() !== 'text') {
      passKey(event, changes);
      return false;
    }
    if (key !== 'F3' && key !== 'F7') return false;
    if (key === 'F3') hand?.findNext(shiftKey ? -1 : 1);
    else hand?.toChange(shiftKey ? -1 : 1);
    return true;
  };
  // Wherever in the window the keys are. In the field of the search it is the browser's own.
  hearKeys((event) => {
    const mod = isApple(navigator.platform) ? event.metaKey : event.ctrlKey;
    const isFind = mod && !(event.altKey || event.shiftKey) && event.key.toLowerCase() === 'f';
    if (!isFind || view() !== 'text' || !held.isThere() || hand === undefined) return false;
    if ((event.target as Partial<Element> | null)?.closest?.('search') != null) return false;
    hand.find();
    return true;
  });
  const said = (): string => {
    if (isGone()) return t('edit.gone');
    if (draft() !== undefined) return t('deck.files.unsaved');
    return held.isSaved() ? t('deck.files.saved') : '';
  };
  return (
    <section
      ref={(element) => {
        root = element;
        // Not `onKeyDown`, here and in all that is in it: Solid hears those at the document, after
        // everything that is heard on the way there, and what is inside has to be asked first.
        element.addEventListener('keydown', (event) => {
          if (!event.defaultPrevented && press(event)) event.preventDefault();
        });
      }}
      class={styles.file}
      aria-label={path}
      tabindex="-1"
      data-file
      onFocus={() => {
        if (held.isThere() || view() !== 'text') focus();
      }}
    >
      <FileHead
        path={path}
        root={props.root}
        count={count()}
        state={said()}
        onBack={() => props.onBack()}
      >
        <Show when={isGone()}>
          <Button small busy={rollBack.busy()} onClick={bringBack}>
            {t('edit.restore')}
          </Button>
        </Show>
        <Show when={canRevert()}>
          <Button small kind="quiet" onClick={rollBack.ask}>
            {t('edit.revertAll')}
          </Button>
        </Show>
        <Show when={ends() !== null && view() === 'text'}>
          <Button small kind="quiet" onClick={turn}>
            {t(writes() ? 'deck.files.look' : 'deck.files.edit')}
          </Button>
        </Show>
        <Show when={draft()}>
          <Button
            small
            kind="primary"
            busy={held.busy()}
            onClick={() => {
              held.save();
              // Once it is saved there is no such button.
              focus();
            }}
          >
            {t('deck.files.save')}
          </Button>
        </Show>
        <Ways
          way={view() === 'text' ? 'text' : 'changes'}
          ways={ways()}
          onWay={(way) => {
            setShows(undefined);
            props.onWay(way);
          }}
        />
      </FileHead>
      <Show when={!(isGone() && held.why()?.code === 'not_found')}>
        <Notes
          held={held}
          isCompared={view() === 'mine'}
          onCompare={(isOn) => void compare(isOn)}
          onThrowAway={throwAway}
        />
      </Show>
      <Show when={rollBack.isLate() && view() !== 'text'}>
        <LateNote onBack={isTheirs() ? begin : undefined} />
      </Show>
      <Show when={view() !== 'text' && view() !== 'mine' && before.why()}>
        {(problem) => (
          <Trouble
            problem={problem()}
            action={
              <Show when={!before.isNever()}>
                <Button small onClick={before.ask}>
                  {t('deck.retry')}
                </Button>
              </Show>
            }
          />
        )}
      </Show>
      <Show
        when={view() === 'text'}
        fallback={
          <Show when={sides()}>
            {(both) => (
              <DiffView
                ref={(element) => {
                  changes = element;
                }}
                was={both().was}
                now={both().now}
                language={language()}
                label={both().label}
                isNew={both().isNew}
                // Neither is for the text of the server: they are of the one somebody has typed.
                onRevert={isGone() || isTheirs() || ends() === null ? undefined : type}
                onLine={isGone() || isTheirs() ? undefined : goLine}
                onEnd={(way) => props.onNextFile?.(way)}
              />
            )}
          </Show>
        }
      >
        <Show when={held.isThere()}>
          <Code
            ref={(own) => {
              hand = own;
            }}
            text={text()}
            name={name}
            language={language()}
            label={path}
            line={to()?.line}
            onScroll={scroll}
            isEdited={writes() && ends() !== null}
            onType={type}
            onEdit={ends() === null ? undefined : begin}
            was={was()}
            hunks={hunks()}
          />
        </Show>
      </Show>
      <RollBackQuestion name={name} of={rollBack} />
    </section>
  );
}
