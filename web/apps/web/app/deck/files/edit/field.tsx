// Where somebody types: the text of the file once more, in no colour, exactly under the one that is
// painted. Marking, undoing, an input method and the clipboard are the browser's own.

import type { JSX } from '@solidjs/web';
import {
  createEffect,
  createMemo,
  createSignal,
  flush,
  onCleanup,
  onSettled,
  untrack,
} from 'solid-js';
import { useT } from '../../parts/text';
import styles from '../code.module.scss';
import type { LanguageName } from '../languages';
import { changeOf } from './change';
import { follow } from './follow';
import {
  back,
  comment,
  type Edit,
  further,
  type Marked,
  move,
  newLine,
  signsOf,
  stepOf,
} from './keys';

/** What others do with it. */
export interface FieldHand {
  readonly focus: () => void;
  readonly marked: () => Marked;
  readonly mark: (marked: Marked) => void;
  /** All of it by this text, as if it were typed: one undo has back what was there. */
  readonly replace: (text: string) => void;
}

/**
 * As if it were typed: `execCommand` is out of favour and in every browser, and the only way in that
 * the field's own undo knows of. `setRangeText` empties that; it is for one that has the first no more.
 */
const typeIn = (field: HTMLTextAreaElement, { from, to, text, select }: Edit): void => {
  field.focus({ preventScroll: true });
  field.setSelectionRange(from, to);
  const isTyped =
    text === ''
      ? from === to || document.execCommand('delete')
      : document.execCommand('insertText', false, text);
  if (!isTyped) {
    field.setRangeText(text, from, to);
    field.dispatchEvent(new InputEvent('input', { bubbles: true }));
  }
  field.setSelectionRange(select.from, select.to);
};

/** Of what is held with a key: Ctrl here, Command there. */
const isMod = (event: KeyboardEvent): boolean => event.ctrlKey || event.metaKey;

export function Field(props: {
  readonly text: string;
  /** Its name, to know how a line is taken out. */
  readonly name: string;
  readonly label: string;
  readonly language: LanguageName | undefined;
  /** Its lines. */
  readonly total: number;
  /** Its text is only read by now: it stays, as what its undo knows goes with it. */
  readonly isHidden: boolean;
  /** What is to be marked in it: asked at first, and each time it is seen again. */
  readonly begin: () => Marked;
  readonly ref: (hand: FieldHand | undefined) => void;
  readonly onType: (text: string) => void;
  /** It has moved; `isTyped`: by a key, so that it is to be in sight. */
  readonly onCaret: (marked: Marked, isTyped: boolean) => void;
  /** So many lines up or down, from `at`: where that is. */
  readonly onPage: (at: number, way: 1 | -1) => number;
  /** Escape: whether something was open that it has closed. */
  readonly onEscape: () => boolean;
}): JSX.Element {
  const t = useT();
  const step = createMemo(() => stepOf(props.text, props.language));
  /** After Escape Tab goes on to what comes next on the page, as it does everywhere else. */
  const [isLeaving, setIsLeaving] = createSignal(false);
  let field: HTMLTextAreaElement | undefined;
  onCleanup(() => props.ref(undefined));
  const marked = (): Marked => ({
    from: field?.selectionStart ?? 0,
    to: field?.selectionEnd ?? 0,
  });
  const tell = (isTyped: boolean): void => props.onCaret(marked(), isTyped);

  const put = (edit: Edit | undefined): void => {
    if (field === undefined || edit === undefined) return;
    typeIn(field, edit);
    flush();
    tell(true);
  };
  const hand: FieldHand = {
    focus: () => field?.focus({ preventScroll: true }),
    marked,
    mark: ({ from, to }) => {
      field?.focus({ preventScroll: true });
      field?.setSelectionRange(from, to);
      tell(false);
    },
    replace: (text) => {
      const { from, was, now } = changeOf(field?.value ?? '', text);
      put({ from, to: was, text: text.slice(from, now), select: { from: now, to: now } });
    },
  };

  onSettled(() => {
    const hear = (): void => {
      if (document.activeElement === field) tell(false);
    };
    document.addEventListener('selectionchange', hear);
    return () => document.removeEventListener('selectionchange', hear);
  });
  const isHidden = createMemo(() => props.isHidden);
  createEffect(isHidden, (is) => {
    if (is) return;
    const { from, to } = untrack(() => props.begin());
    field?.setSelectionRange(from, to);
  });
  // An agent has written the file: the caret stays at its words.
  createEffect(
    () => props.text,
    (text) => {
      if (field === undefined || field.value === text) return;
      const { place } = follow(field.value, text);
      const { from, to } = marked();
      field.value = text;
      field.setSelectionRange(place(from), place(to));
    },
  );

  const page = (event: KeyboardEvent, way: 1 | -1): void => {
    if (field === undefined) return;
    const { from, to } = marked();
    const isUp = field.selectionDirection === 'backward';
    const end = isUp ? from : to;
    const next = props.onPage(end, way);
    const fixed = event.shiftKey ? (isUp ? to : from) : next;
    field.setSelectionRange(
      Math.min(fixed, next),
      Math.max(fixed, next),
      next < fixed ? 'backward' : 'forward',
    );
    tell(true);
  };
  /** Answers whether the key was one of these. */
  const press = (event: KeyboardEvent): boolean => {
    const { key, altKey, shiftKey } = event;
    const text = props.text;
    const mod = isMod(event);
    if (key === 'Escape') {
      if (props.onEscape()) return true;
      // The second one closes the window, as it does everywhere.
      if (isLeaving()) return false;
      setIsLeaving(true);
      return true;
    }
    if (key === 'Tab') {
      if (isLeaving() || mod || altKey) return false;
      put(shiftKey ? back(text, marked(), step()) : further(text, marked(), step()));
      return true;
    }
    if (key !== 'Shift') setIsLeaving(false);
    if (key === 'Enter' && !(mod || altKey)) {
      put(newLine(text, marked(), step(), props.language));
      return true;
    }
    if (key === '/' && mod && !altKey) {
      const signs = signsOf(props.name, props.language);
      if (signs !== undefined) put(comment(text, marked(), signs));
      return true;
    }
    if (altKey && !(mod || shiftKey) && (key === 'ArrowUp' || key === 'ArrowDown')) {
      put(move(text, marked(), key === 'ArrowUp' ? -1 : 1));
      return true;
    }
    if (!(mod || altKey) && (key === 'PageUp' || key === 'PageDown')) {
      page(event, key === 'PageUp' ? -1 : 1);
      return true;
    }
    return false;
  };
  return (
    <>
      <textarea
        ref={(element) => {
          field = element;
          element.value = untrack(() => props.text);
          element.addEventListener('keydown', (event) => {
            // What an input method is asked with Enter or Tab is for that alone.
            if (!event.isComposing && press(event)) event.preventDefault();
          });
          props.ref(hand);
        }}
        class={styles.field}
        hidden={isHidden()}
        // Not as a name of our own: all of the text in it would be laid out anew with each new line.
        style={{ 'block-size': `calc(${props.total} * var(--line))` }}
        aria-label={props.label}
        aria-describedby="lol-field-keys"
        wrap="off"
        spellcheck="false"
        autocapitalize="none"
        autocomplete="off"
        onInput={(event) => {
          props.onType(event.currentTarget.value);
          flush();
          tell(true);
        }}
        onBlur={() => setIsLeaving(false)}
      />
      <span id="lol-field-keys" class={styles.hidden}>
        {t('edit.keys')}
      </span>
    </>
  );
}
