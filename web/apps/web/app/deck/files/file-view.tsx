// One file of text, to read, and to change a little when somebody asks for it. A save goes through
// only when the file is still what was read: an agent may be at work in the same folder.

import type { JSX } from '@solidjs/web';
import { iconChevronLeft } from '@ultimat3/ui/icons/chevron-left';
import { MAX_FILE_BYTES, type Problem } from '@web/protocol';
import { createSignal, flush, onCleanup, onSettled, Show, untrack } from 'solid-js';
import { Button } from '../parts/button';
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

/** As it is on the server, for all this page knows. */
interface Known {
  readonly text: string;
  readonly stamp: string;
  readonly ends: Ends | null;
}

export function FileView(props: {
  readonly box: DeckId;
  readonly path: string;
  /** On a phone the tree is gone while a file is there. */
  readonly onBack: () => void;
  /** With the file it has written: another one, where this is a link. */
  readonly onSaved: (written: string) => void;
}): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const { box, path } = untrack(() => ({ box: props.box, path: props.path }));
  const name = path.slice(path.lastIndexOf('/') + 1);
  /** None before it is read, and when it cannot be: then there is only what somebody typed. */
  const [known, setKnown] = createSignal<Known>();
  /** What was typed and is not saved. */
  const [draft, setDraft] = createSignal(untrack(() => draftOf(box, path)));
  const [why, setWhy] = createSignal<Problem>();
  const [busy, setBusy] = createSignal(false);
  const [isSaved, setIsSaved] = createSignal(false);
  /** Almost always a file is only looked at. What was typed before is gone on with. */
  const [writes, setWrites] = createSignal(untrack(() => draftOf(box, path)) !== undefined);
  /** What shows the text, one or the other: the line that is on top stays there. */
  let shown: HTMLElement | undefined;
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
      setKnown({ ...readText(got.text), stamp: got.stamp });
      if (instead !== undefined && draftOf(box, path) === instead) keep(undefined);
    } catch (error) {
      if (!closed) setWhy(problemOf(error));
    }
  };
  onSettled(() => void read());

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
      setKnown({ text: mine.text, stamp, ends: mine.ends });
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
    <section class={styles.file} aria-label={path}>
      <header class={styles.head}>
        <span class={styles.back}>
          <Button small kind="quiet" icon={iconChevronLeft} onClick={() => props.onBack()}>
            {t('deck.files.title')}
          </Button>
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
            <Code ref={show} text={text()} language={languageIn(name, text())} label={path} />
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
