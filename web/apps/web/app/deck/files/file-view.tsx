// One file of text, to read and to change a little. A save goes through only when the file is still
// what was read: an agent may be at work in the same folder.

import type { JSX } from '@solidjs/web';
import { iconChevronLeft } from '@ultimat3/ui/icons/chevron-left';
import { MAX_FILE_BYTES, type Problem } from '@web/protocol';
import { createSignal, onSettled, Show, untrack } from 'solid-js';
import { Button } from '../parts/button';
import { useT } from '../parts/text';
import { Trouble } from '../parts/trouble';
import { useDeck } from '../store/context';
import { problemOf } from '../store/error';
import type { DeckId } from '../store/types';
import { draftOf, keepDraft } from './drafts';
import styles from './files.module.scss';
import { type Ends, readText, withEnds } from './line-ends';

interface Shown {
  readonly text: string;
  readonly stamp: string;
  readonly ends: Ends | null;
}

export function FileView(props: {
  readonly box: DeckId;
  readonly path: string;
  /** On a phone the tree is gone while a file is there. */
  readonly onBack: () => void;
  readonly onSaved: () => void;
}): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const { box, path } = untrack(() => ({ box: props.box, path: props.path }));
  /** As it is on the server, for all this page knows. */
  const [file, setFile] = createSignal<Shown>();
  const [text, setText] = createSignal('');
  const [why, setWhy] = createSignal<Problem>();
  const [busy, setBusy] = createSignal(false);
  const [saved, setSaved] = createSignal(false);

  const read = async (): Promise<void> => {
    setWhy(undefined);
    try {
      const got = await deck.call(box, 'files.read', { box, path });
      const shown = readText(got.text);
      const draft = draftOf(box, path);
      setFile({ ...shown, stamp: draft?.stamp ?? got.stamp });
      setText(draft?.text ?? shown.text);
    } catch (error) {
      setWhy(problemOf(error));
    }
  };
  onSettled(() => void read());

  const isChanged = (): boolean => file() !== undefined && text() !== file()?.text;
  const type = (next: string): void => {
    const now = file();
    if (now === undefined) return;
    setText(next);
    setSaved(false);
    keepDraft(box, path, next === now.text ? undefined : { text: next, stamp: now.stamp });
  };
  const save = async (): Promise<void> => {
    const now = file();
    const mine = text();
    if (now === undefined || now.ends === null || busy() || !isChanged()) return;
    setBusy(true);
    setWhy(undefined);
    try {
      const whole = withEnds(mine, now.ends);
      const { stamp } = await deck.call(box, 'files.write', {
        box,
        path,
        text: whole,
        stamp: now.stamp,
      });
      setFile({ ...now, text: mine, stamp });
      // Whoever typed on meanwhile has a draft of the file as it is now.
      keepDraft(box, path, text() === mine ? undefined : { text: text(), stamp });
      setSaved(true);
      props.onSaved();
    } catch (error) {
      setWhy(problemOf(error));
    } finally {
      setBusy(false);
    }
  };
  /** What is on the server, in place of what was typed. */
  const anew = (): void => {
    keepDraft(box, path, undefined);
    void read();
  };
  return (
    <section class={styles.file} aria-label={path}>
      <header class={styles.head}>
        <span class={styles.back}>
          <Button small kind="quiet" icon={iconChevronLeft} onClick={() => props.onBack()}>
            {t('deck.files.title')}
          </Button>
        </span>
        <span class={styles.path} title={path}>
          {path.slice(path.lastIndexOf('/') + 1)}
        </span>
        <span class={styles.state} role="status">
          {isChanged() ? t('deck.files.unsaved') : saved() ? t('deck.files.saved') : ''}
        </span>
        <Show when={file()?.ends !== null}>
          <Button
            small
            kind="primary"
            disabled={!isChanged()}
            busy={busy()}
            onClick={() => void save()}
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
              <Show when={file()}>
                <Button small onClick={anew}>
                  {t('deck.files.anew')}
                </Button>
              </Show>
            }
          />
        )}
      </Show>
      <Show when={file()}>
        {(now) => (
          <>
            <Show when={now().ends === null}>
              <p class={styles.none}>{t('deck.files.mixed')}</p>
            </Show>
            <textarea
              class={styles.text}
              aria-label={path}
              value={text()}
              readonly={now().ends === null}
              maxlength={MAX_FILE_BYTES}
              wrap="off"
              spellcheck="false"
              autocapitalize="none"
              autocomplete="off"
              onInput={(event) => type(event.currentTarget.value)}
              onKeyDown={(event) => {
                if (event.key.toLowerCase() !== 's' || !(event.ctrlKey || event.metaKey)) return;
                event.preventDefault();
                void save();
              }}
            />
          </>
        )}
      </Show>
    </section>
  );
}
