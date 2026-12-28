// One file of text, to read, and to change a little when somebody asks for it. A save goes through
// only when the file is still what was read: an agent may be at work in the same folder.

import type { JSX } from '@solidjs/web';
import { iconChevronLeft } from '@ultimat3/ui/icons/chevron-left';
import { MAX_FILE_BYTES, type Problem } from '@web/protocol';
import { createEffect, createSignal, flush, onCleanup, onSettled, Show, untrack } from 'solid-js';
import { Button, IconButton } from '../parts/button';
import { useT } from '../parts/text';
import { Trouble } from '../parts/trouble';
import { useDeck } from '../store/context';
import { problemOf } from '../store/error';
import type { DeckId } from '../store/types';
import { Code } from './code';
import { type Draft, draftOf, keepDraft, saved as savedBefore, saving } from './drafts';
import { FileIcon } from './file-icon';
import styles from './files.module.scss';
import { languageIn } from './kinds';
import { type Ends, readText, withEnds } from './line-ends';
import { Ways } from './look/ways';
import { type Known, texts } from './places';

/** Somebody asked for this file by its name, and not by a row of the tree: its keys are wanted. */
export interface Goto {
  readonly path: string;
  /** This one is marked, and in sight. */
  readonly line?: number | undefined;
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
  /** On a phone the tree is gone while a file is there. */
  readonly onBack: () => void;
  /** With the file it has written: another one, where this is a link. */
  readonly onSaved: (written: string) => void;
  /** There is another way to look at it than as text. */
  readonly onLook?: (() => void) | undefined;
  /** It is no text, or too much of it: somebody else says what it is. */
  readonly onNoText?: (() => void) | undefined;
}

const NO_TEXT: ReadonlySet<string> = new Set(['not_text', 'too_big']);

const lineHeight = (element: HTMLElement): number =>
  Number.parseFloat(getComputedStyle(element).lineHeight) || 1;

export function FileView(props: FileViewProps): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const { box, path } = untrack(() => ({ box: props.box, path: props.path }));
  const name = path.slice(path.lastIndexOf('/') + 1);
  /**
   * None before it is read, and when it cannot be: then there is only what somebody typed. What it
   * was the last time stands there until the server has said what it is.
   */
  const [known, setKnown] = createSignal<Known | undefined>(texts.of(box, path));
  let isOld = untrack(known) !== undefined;
  /** What was typed and is not saved. */
  const [draft, setDraft] = createSignal(untrack(() => draftOf(box, path)));
  const [why, setWhy] = createSignal<Problem>();
  const [busy, setBusy] = createSignal(false);
  const [isSaved, setIsSaved] = createSignal(false);
  /** Almost always a file is only looked at. What was typed before is gone on with. */
  const [writes, setWrites] = createSignal(untrack(() => draftOf(box, path)) !== undefined);
  /** What shows the text, one or the other: the line that is on top stays there. */
  let shown: HTMLElement | undefined;
  let root: HTMLElement | undefined;
  const show = (element: HTMLElement): void => {
    shown = element;
  };
  /** Closed: what this one asked for is of no concern to the next one, which has its own. */
  let closed = false;
  /** Saves that went through: what was read before one is the text it replaced. */
  let saves = 0;
  onCleanup(() => {
    closed = true;
  });

  const learn = (next: Known): void => {
    isOld = false;
    texts.keep(box, path, next);
    setKnown(next);
  };
  const text = (): string => draft()?.text ?? known()?.text ?? '';
  const ends = (): Ends | null => draft()?.ends ?? known()?.ends ?? null;
  const keep = (next: Draft | undefined): void => {
    setDraft(next);
    keepDraft(box, path, next);
  };
  /** `instead`: of this draft, which goes once the text of the server is here. */
  const read = async (instead?: Draft): Promise<void> => {
    setBusy(true); // one save at a time, also of a window that is closed by now
    await savedBefore(box, path);
    if (closed) return;
    setBusy(false);
    setDraft(draftOf(box, path));
    setWhy(undefined);
    const before = saves;
    try {
      const got = await deck.call(box, 'files.read', { box, path });
      if (closed || saves !== before) return;
      const now = { ...readText(got.text), stamp: got.stamp };
      const was = untrack(known);
      // The same as before is not drawn anew.
      if (now.stamp === was?.stamp && now.text === was.text) isOld = false;
      else learn(now);
      if (instead !== undefined && draftOf(box, path) === instead) keep(undefined);
    } catch (error) {
      if (closed) return;
      const problem = problemOf(error);
      const { onNoText } = props;
      if (onNoText !== undefined && NO_TEXT.has(problem.code) && untrack(draft) === undefined) {
        onNoText();
        return;
      }
      // What it was before is nothing to read when nobody knows whether it is so.
      if (isOld) setKnown(undefined);
      setWhy(problem);
    }
  };
  onSettled(() => void read());

  /** The one that was answered last. */
  let went: Goto | undefined;
  /** Where that has scrolled to; somewhere else, and somebody reads on from there. */
  let scrolled = 0;
  const goTo = (element: HTMLElement, line: number | undefined): void => {
    const top = untrack(() => props.top) ?? 0;
    if (line === undefined && top === 0) return;
    const height = lineHeight(element);
    // Not at the very top: the lines before it say where one is.
    element.scrollTop =
      line === undefined ? top * height : (line - 1) * height - element.clientHeight / 3;
    scrolled = element.scrollTop;
  };
  createEffect(
    () => ({ isText: known() !== undefined || draft() !== undefined, to: props.to, now: known() }),
    ({ isText, to }) => {
      const isAsked = to !== undefined && to !== went;
      went = to;
      const text = isText ? shown : undefined;
      if (text !== undefined && (isAsked || text.scrollTop === scrolled)) goTo(text, to?.line);
      // The keys scroll it. While it is read they wait here, unless somebody takes them elsewhere.
      if (isAsked || document.activeElement === root)
        (text ?? root)?.focus({ preventScroll: true });
    },
  );
  const scroll = (event: { readonly currentTarget: HTMLElement }): void => {
    const { currentTarget: element } = event;
    props.onTop?.(Math.round(element.scrollTop / lineHeight(element)));
  };

  const type = (next: string): void => {
    // A save is refused when the file is not what this was typed in, so that goes along.
    const from = draft() ?? known();
    if (from === undefined || from.ends === null) return;
    setIsSaved(false);
    // While one is on its way nobody knows what the server will have.
    const isBack = next === known()?.text && !busy();
    keep(isBack ? undefined : { text: next, stamp: from.stamp, ends: from.ends });
  };
  const write = async (mine: Draft): Promise<void> => {
    try {
      const { stamp, path: written = path } = await deck.call(box, 'files.write', {
        box,
        path,
        text: withEnds(mine.text, mine.ends),
        stamp: mine.stamp,
      });
      saves += 1;
      // Whoever typed on meanwhile has a draft of the file as it is now.
      const now = draftOf(box, path);
      keep(now === undefined || now.text === mine.text ? undefined : { ...now, stamp });
      learn({ text: mine.text, stamp, ends: mine.ends });
      setIsSaved(true);
      props.onSaved(written);
    } catch (error) {
      setWhy(problemOf(error));
    } finally {
      setBusy(false);
    }
  };
  const save = (): void => {
    const mine = draft();
    if (mine === undefined || busy()) return;
    setBusy(true);
    setWhy(undefined);
    void saving(box, path, write(mine));
  };
  const turn = (): void => {
    const [top, left] = [shown?.scrollTop ?? 0, shown?.scrollLeft ?? 0];
    setWrites((was) => !was);
    flush();
    if (shown === undefined) return;
    shown.focus({ preventScroll: true });
    shown.scrollTop = top;
    shown.scrollLeft = left;
  };
  const throwAway = (): void => {
    keep(undefined);
    props.onSaved(path);
    props.onBack();
  };
  return (
    <section
      ref={(element) => {
        root = element;
      }}
      class={styles.file}
      aria-label={path}
      tabindex="-1"
      data-file
      onFocus={() => {
        if (known() !== undefined || draft() !== undefined) shown?.focus({ preventScroll: true });
      }}
    >
      <header class={styles.head}>
        <span class={styles.back}>
          <IconButton
            small
            icon={iconChevronLeft}
            label={t('deck.files.title')}
            onClick={() => props.onBack()}
          />
        </span>
        <FileIcon name={name} />
        <span class={styles.path} title={path}>
          {name}
        </span>
        <span class={styles.state} role="status">
          {draft() !== undefined ? t('deck.files.unsaved') : isSaved() ? t('deck.files.saved') : ''}
        </span>
        <Show when={ends() !== null}>
          <Button small kind="quiet" onClick={turn}>
            {t(writes() ? 'deck.files.look' : 'deck.files.edit')}
          </Button>
        </Show>
        <Show when={ends() !== null && (writes() || draft() !== undefined)}>
          <Button
            small
            kind="primary"
            disabled={draft() === undefined}
            busy={busy()}
            onClick={save}
          >
            {t('deck.files.save')}
          </Button>
        </Show>
        <Show when={props.onLook}>{(look) => <Ways isText onText={() => look()()} />}</Show>
      </header>
      <Show when={why()}>
        {(problem) => (
          <Trouble
            problem={problem()}
            action={
              <Show when={draft()}>
                {(mine) => (
                  <Show
                    when={known()}
                    fallback={
                      <Button small onClick={throwAway}>
                        {t('deck.files.throwAway')}
                      </Button>
                    }
                  >
                    <Show when={problem().code === 'changed'}>
                      <Button small onClick={() => void read(mine())}>
                        {t('deck.files.anew')}
                      </Button>
                    </Show>
                  </Show>
                )}
              </Show>
            }
          />
        )}
      </Show>
      <Show when={known() !== undefined || draft() !== undefined}>
        <Show when={ends() === null}>
          <p class={styles.none}>{t('deck.files.mixed')}</p>
        </Show>
        <Show
          when={writes() && ends() !== null}
          fallback={
            <Code
              ref={show}
              text={text()}
              language={languageIn(name, text())}
              label={path}
              line={props.to?.line}
              onScroll={scroll}
            />
          }
        >
          <textarea
            ref={show}
            class={styles.text}
            aria-label={path}
            value={text()}
            maxlength={MAX_FILE_BYTES}
            wrap="off"
            spellcheck="false"
            autocapitalize="none"
            autocomplete="off"
            onInput={(event) => type(event.currentTarget.value)}
            onScroll={scroll}
            onKeyDown={(event) => {
              if (event.key.toLowerCase() !== 's' || !(event.ctrlKey || event.metaKey)) return;
              event.preventDefault();
              save();
            }}
          />
        </Show>
      </Show>
    </section>
  );
}
