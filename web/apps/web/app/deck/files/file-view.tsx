// One file of text, to read, and to change when somebody asks for it: its text, or how it differs
// from the last commit. It follows whoever else writes it, which is an agent, all the time.

import type { JSX } from '@solidjs/web';
import { type ChangedFile, MAX_FILE_BYTES, type Problem } from '@web/protocol';
import {
  createEffect,
  createMemo,
  createSignal,
  flush,
  onCleanup,
  onSettled,
  Show,
  untrack,
} from 'solid-js';
import { hearKeys } from '../nav/shortcuts';
import { Button } from '../parts/button';
import { asShown } from '../parts/from-relay';
import { isApple } from '../parts/key-names';
import { useT } from '../parts/text';
import { Trouble } from '../parts/trouble';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import { Code, type TextHand } from './code';
import { DiffView } from './diff/diff-view';
import { passKey, wayOf } from './diff/step-key';
import { draftOf } from './drafts';
import { createBefore } from './edit/before';
import { createChanged } from './edit/changed';
import styles from './edit/file.module.scss';
import { FileHead } from './edit/file-head';
import { createHeld, type Held, type Near } from './edit/held';
import { Notes } from './edit/notes';
import { createPlace } from './edit/place';
import { Rest } from './edit/rest';
import { languageIn } from './kinds';
import { type Way, Ways } from './look/ways';
import { shownName } from './paths';
import { holds } from './places';
import { isField } from './window-keys';

/** Somebody asked for this file by its name, and not by a row of the tree: its keys are wanted. */
export interface Goto {
  readonly path: string;
  /** This one is marked, and in sight. */
  readonly line?: number | undefined;
  /** But the keys stay where they are: somebody walks a list of such lines. */
  readonly isQuiet?: true | undefined;
  /** It was made a moment ago: it is typed in at once, behind what was typed for it before. */
  readonly isNew?: true | undefined;
  /** To its last change, and not the first: they come from the file after it. */
  readonly isBack?: true | undefined;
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
  readonly onNoText: (why: Problem) => void;
  /** What was typed in it is saved at once. */
  readonly isToSave?: boolean | undefined;
}

export function FileView(props: TextProps): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const { box, path } = untrack(() => ({ box: props.box, path: props.path }));
  const name = shownName(path);
  let hand: TextHand | undefined;
  let changes: HTMLElement | undefined;
  let root: HTMLElement | undefined;

  const place = createPlace({
    held: () => held,
    hand: () => hand,
    top: () => untrack(() => props.top) ?? 0,
    onTop: (top) => props.onTop?.(top),
  });
  const held: Held = createHeld(deck, {
    ...{ box, path, still: place.still },
    // Where it is opened: lines are told by their number in the file, also in a part of it.
    near: untrack(() => props.to?.line ?? (props.top ?? 0) + 1),
    onSaved: (written) => {
      setMade(props.change);
      props.onSaved(written);
    },
    onNoText: (why) => {
      props.onNoText(why);
      return true;
    },
    replace: (next) => replace(next),
    tooLarge: () => ({
      code: 'too_big',
      message: t('edit.tooLarge', { most: MAX_FILE_BYTES / 1024 }),
      fix: t('edit.tooLargeFix'),
    }),
  });
  const { draft, text, ends, part } = held;
  /** What git said when it was saved last: that it is gone is over then. */
  const [made, setMade] = createSignal<ChangedFile | undefined>();
  /** Almost always a file is only looked at. What was typed before is gone on with. */
  const [writes, setWrites] = createSignal(
    untrack(() => draftOf(box, path) !== undefined || props.to?.isNew === true),
  );
  const before = createBefore(deck, {
    ...{ box, path },
    change: () => props.change,
    root: () => props.root,
    commit: () => props.commit,
    isEdited: writes,
  });

  const isGone = createMemo(
    () =>
      props.change?.state === 'gone' &&
      props.change !== made() &&
      draft() === undefined &&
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
  if (untrack(() => props.isToSave) === true) onSettled(() => held.save());
  let hasRead = false;
  createEffect(
    () => ({ told: told(), isGone: isGone() }),
    ({ isGone: none }) => {
      if (none) return;
      void (hasRead ? held.follow() : open());
      hasRead = true;
    },
  );

  const now = createMemo((): string | undefined => {
    if (isGone()) return '';
    return held.isThere() ? text() : undefined;
  });
  const { was, hunks, count, isAny, isComing } = createChanged({
    ...{ before, text: now, isPart: () => part() !== undefined },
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
  /** What somebody has typed beside what the server has: they are to choose. */
  const [isCompared, setIsCompared] = createSignal(false);
  const view = createMemo((): 'text' | 'changes' | 'mine' => {
    if (isCompared() && held.isBehind()) return 'mine';
    return isGone() || (props.way === 'changes' && isAny()) ? 'changes' : 'text';
  });

  createEffect(
    () => isCompared() && view() !== 'mine',
    // Good for once: the next letter that is typed brings nobody back there.
    (isOver) => void (isOver && setIsCompared(false)),
  );

  const language = createMemo(() => languageIn(name, (isGone() ? was() : now()) ?? ''));
  /** What stands beside what. */
  const sides = createMemo(() => {
    const theirs = held.known()?.text;
    const then = view() === 'mine' ? theirs : (before.text() ?? undefined);
    const isNew = view() !== 'mine' && before.text() === null;
    const text = now();
    // Nor before it is read: what is new would be shown to have nothing in it.
    if ((then === undefined && !isNew) || text === undefined) return undefined;
    const label = view() === 'mine' ? t('edit.mine', { name }) : t('diff.label', { name });
    return { was: then ?? '', now: text, label };
  });

  /** A press on a line among the changes goes there in the text; good until another is asked for. */
  const [own, setOwn] = createSignal<{ readonly to: Goto; readonly over: Goto | undefined }>();
  const to = createMemo((): Goto | undefined => {
    const mine = own();
    return mine !== undefined && mine.over === props.to ? mine.to : props.to;
  });
  const goLine = (line: number): void => {
    setOwn({ to: { path, line }, over: props.to });
    setIsCompared(false);
    props.onWay('text');
  };

  /** The one to be marked, where it is here. */
  const lineHere = createMemo((): number | undefined => {
    const [line, now] = [to()?.line, held.known()];
    if (line === undefined || part() === undefined || now === undefined) return line;
    return holds(now, line) ? line : undefined;
  });

  const focus = (): void => {
    if (untrack(view) === 'text') hand?.focus();
    // Until the changes are known they wait here.
    else (changes?.isConnected === true ? changes : root)?.focus({ preventScroll: true });
  };
  /** The one that was answered last. */
  let went: Goto | undefined;
  createEffect(
    () => ({
      ...{ isThere: held.isThere(), to: to(), now: held.known(), view: view() },
      areThere: sides() !== undefined,
    }),
    ({ isThere, to: asked, view: shown }) => {
      const isAsked = asked !== undefined && asked !== went;
      went = asked;
      const element = isThere && shown === 'text' ? hand?.view : undefined;
      untrack(() => place.bring(element, isAsked ? asked.line : undefined));
      // The keys scroll it. While it is read they wait here, unless somebody takes them elsewhere.
      if (!(isAsked && asked.isQuiet !== true) && document.activeElement !== root) return;
      if (isThere || shown !== 'text') focus();
      else root?.focus({ preventScroll: true });
    },
  );
  /** To its start or its end, and no more to the line that was asked for before. */
  const jump = (near: Near): void => {
    setOwn({ to: { path }, over: props.to });
    flush();
    void place.jump(near);
  };

  const type = (next: string): void => {
    // With the first letter: it is told once, not with each.
    if (draft() === undefined) props.onEdited?.(path);
    held.type(next);
  };
  const begin = (): void => {
    if (view() !== 'text') {
      setIsCompared(false);
      props.onWay('text');
    }
    setWrites(true);
    flush();
    hand?.focus();
  };
  /** What is thrown away goes so that one undo has it back, in the text, where that is seen. */
  const replace = (next: string): void => {
    const on = document.activeElement as HTMLElement | null;
    begin();
    hand?.replace(next);
    // The answer took its time, and they have gone on elsewhere.
    if (on !== document.body && root?.contains(on) === false) on?.focus();
  };
  /** Of a file that is another one by now, or gone, the notes over its text say how. */
  const canDiscard = (): boolean =>
    held.known() !== undefined &&
    !held.isBehind() &&
    !['changed', 'not_found'].includes(held.why()?.code ?? '');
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
      setIsCompared(false);
      flush();
      // What was pressed is gone, and the keys with it.
      focus();
      return;
    }
    // After a save that was refused: what the server has by now, and no more word of that.
    if (held.why() !== undefined) await held.read();
    flush();
    setIsCompared(held.isBehind());
    flush();
    focus();
  };

  const press = (event: KeyboardEvent): boolean => {
    const { key, altKey, ctrlKey, metaKey, shiftKey } = event;
    const mod = ctrlKey || metaKey;
    // The browser would save the page.
    if (key.toLowerCase() === 's' && mod && !(altKey || shiftKey)) {
      held.save();
      return true;
    }
    if (mod && !(altKey || shiftKey) && (key === 'Home' || key === 'End') && part() !== undefined) {
      jump(key === 'End' ? 'end' : 1);
      return true;
    }
    if (mod || altKey) return false;
    if (key === 'e' && !isField(event.target) && ends() !== null && !isGone()) {
      begin();
      return true;
    }
    const way = wayOf(event);
    // Its changes are still to come: whoever is faster than they are would miss them.
    if (way !== undefined && (isComing() || !(isGone() || held.isThere() || held.why())))
      return true;
    if (view() !== 'text') {
      if (changes?.isConnected === true) passKey(event, changes);
      return false;
    }
    if (way !== undefined) return hand?.toChange(way) === true;
    if (key !== 'F3') return false;
    hand?.findNext(shiftKey ? -1 : 1);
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
      aria-label={asShown(path)}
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
        <Show when={part()}>
          <Rest box={box} path={path} onFail={held.fail} />
        </Show>
        <Show when={ends() !== null && view() === 'text'}>
          <Button
            small
            kind="quiet"
            title={writes() ? undefined : t('deck.files.edit')}
            keys="edit"
            onClick={turn}
          >
            {t(writes() ? 'deck.files.look' : 'deck.files.edit')}
          </Button>
        </Show>
        <Show when={draft() !== undefined && canDiscard()}>
          <Button small kind="quiet" onClick={() => replace(held.known()?.text ?? '')}>
            {t('edit.discard')}
          </Button>
        </Show>
        <Show when={draft()}>
          <Button
            small
            kind="primary"
            title={t('deck.files.save')}
            keys="save"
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
            setIsCompared(false);
            props.onWay(way);
          }}
        />
      </FileHead>
      <Show when={!(isGone() && held.why()?.code === 'not_found')}>
        <Notes
          held={held}
          isCompared={view() === 'mine'}
          onCompare={(isOn) => void compare(isOn)}
          onPressed={focus}
          jumping={place.jumping()}
          onJump={jump}
          onThrowAway={throwAway}
        />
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
      <Show when={view() !== 'text' && sides()}>
        {(both) => (
          <DiffView
            ref={(element) => {
              changes = element;
            }}
            was={both().was}
            now={both().now}
            language={language()}
            label={both().label}
            isBack={props.to?.isBack}
            onLine={isGone() ? undefined : goLine}
            onEnd={(way) => props.onNextFile?.(way)}
          />
        )}
      </Show>
      {/* Under its changes it stays where somebody types: what undo knows goes with the field. */}
      <Show when={held.isThere() && (view() === 'text' || writes() || draft() !== undefined)}>
        <Code
          ref={(own) => {
            hand = own;
          }}
          text={text()}
          name={name}
          language={language()}
          label={path}
          first={place.first()}
          line={lineHere()}
          onScroll={place.scroll}
          isHidden={view() !== 'text'}
          isNew={props.to?.isNew}
          isEdited={writes() && ends() !== null}
          onType={type}
          onEdit={ends() === null ? undefined : begin}
          was={was()}
          hunks={hunks()}
        />
      </Show>
    </section>
  );
}
