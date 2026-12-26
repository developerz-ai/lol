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
import { draftOf, keepDraft, saved as savedBefore, saving } from './drafts';
import styles from './files.module.scss';
import { type Ends, readText, withEnds } from './line-ends';

interface Shown {
  /** `undefined`: it could not be read, and there is only what somebody typed. */
  readonly text: string | undefined;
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

  /** `anew`: what is on the server, in place of what was typed, once it is here. */
  const read = async (anew = false): Promise<void> => {
    await savedBefore(box, path);
    setWhy(undefined);
    try {
      const got = await deck.call(box, 'files.read', { box, path });
      const shown = readText(got.text);
      if (anew) keepDraft(box, path, undefined);
      const draft = draftOf(box, path);
      setFile({
        ...shown,
        stamp: got.stamp,
        ...(draft && { stamp: draft.stamp, ends: draft.ends }),
      });
      setText(draft?.text ?? shown.text);
    } catch (error) {
      setWhy(problemOf(error));
      const draft = draftOf(box, path);
      if (draft === undefined || file() !== undefined) return;
      setFile({ text: undefined, stamp: draft.stamp, ends: draft.ends });
      setText(draft.text);
    }
  };
  onSettled(() => void read());

  const isChanged = (): boolean => file() !== undefined && text() !== file()?.text;
  const type = (next: string): void => {
    const now = file();
    if (now === undefined || now.ends === null) return;
    const { stamp, ends } = now;
    setText(next);
    setSaved(false);
    keepDraft(box, path, next === now.text ? undefined : { text: next, stamp, ends });
  };
  const write = async (mine: string, now: Shown & { readonly ends: Ends }): Promise<void> => {
    const { ends } = now;
    try {
      const { stamp } = await deck.call(box, 'files.write', {
        box,
        path,
        text: withEnds(mine, ends),
        stamp: now.stamp,
      });
      setFile({ text: mine, stamp, ends });
      // Whoever typed on meanwhile has a draft of the file as it is now.
      keepDraft(box, path, text() === mine ? undefined : { text: text(), stamp, ends });
      setSaved(true);
      props.onSaved();
    } catch (error) {
      setWhy(problemOf(error));
    } finally {
      setBusy(false);
    }
  };
  const save = (): void => {
    const now = file();
    if (now === undefined || now.ends === null || busy() || !isChanged()) return;
    setBusy(true);
    setWhy(undefined);
    void saving(box, path, write(text(), { ...now, ends: now.ends }));
  };
  const throwAway = (): void => {
    keepDraft(box, path, undefined);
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
        <span class={styles.path} title={path}>
          {path.slice(path.lastIndexOf('/') + 1)}
        </span>
        <span class={styles.state} role="status">
          {isChanged() ? t('deck.files.unsaved') : saved() ? t('deck.files.saved') : ''}
        </span>
        <Show when={file()?.ends !== null}>
          <Button small kind="primary" disabled={!isChanged()} busy={busy()} onClick={save}>
            {t('deck.files.save')}
          </Button>
        </Show>
      </header>
      <Show when={why()}>
        {(problem) => (
          <Trouble
            problem={problem()}
            action={
              <Show
                when={file()?.text === undefined}
                fallback={
                  <Show when={problem().code === 'changed'}>
                    <Button small onClick={() => void read(true)}>
                      {t('deck.files.anew')}
                    </Button>
                  </Show>
                }
              >
                <Show when={file()}>
                  <Button small onClick={throwAway}>
                    {t('deck.files.throwAway')}
                  </Button>
                </Show>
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
                save();
              }}
            />
          </>
        )}
      </Show>
    </section>
  );
}
