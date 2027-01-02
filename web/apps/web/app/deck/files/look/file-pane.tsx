// The file that was picked: its text, how that has changed, or what draws it. A picture has no text,
// a drawing has all three.

import type { JSX } from '@solidjs/web';
import type { Problem } from '@web/protocol';
import { createMemo, createSignal, flush, onCleanup, onSettled, Show, untrack } from 'solid-js';
import { Button } from '../../parts/button';
import { useT } from '../../parts/text';
import { Trouble } from '../../parts/trouble';
import { useDeck } from '../../store/context';
import { draftOf, unsavedOn } from '../drafts';
import styles from '../edit/file.module.scss';
import { FileHead } from '../edit/file-head';
import { FileView, type FileViewProps } from '../file-view';
import { windowKey } from '../window-keys';
import { loadLook, partOf, readerOn, unloaded } from './load';
import { lookOf } from './looks';
import { isRead, keepRead, type Way, Ways } from './ways';

export interface FilePaneProps extends FileViewProps {
  /** It begins with its changes. */
  readonly isChange?: boolean | undefined;
  /** A link in a file leads to another one of the server. */
  readonly onGo?: ((path: string, line?: number) => void) | undefined;
}

export function FilePane(props: FilePaneProps): JSX.Element {
  const { box, path } = untrack(() => ({ box: props.box, path: props.path }));
  const look = lookOf(path);
  /** What somebody has typed is text, whatever the file is called by now. */
  const isTyped = draftOf(box, path) !== undefined;
  /** By its name at first, then by what the server and the viewers say of it. */
  const [is, setIs] = createSignal<'text' | 'drawn' | 'both'>(
    look?.isText ? 'both' : look === undefined || isTyped ? 'text' : 'drawn',
  );
  /** Of one that is drawn by its name: whether it was text is asked once. */
  const [isAsked, setIsAsked] = createSignal(look?.isText !== false);
  /** In the words of the relay, where it gives no text of this size. */
  const [tooLarge, setTooLarge] = createSignal<string>();
  /** What there is to be rendered is still to be written. */
  const [isEmpty, setIsEmpty] = createSignal(untrack(() => props.to?.isNew === true));
  /** Good until somebody goes to a line of the same file, or to its changes. */
  const [chosen, setChosen] = createSignal<{
    readonly to: unknown;
    readonly isChange: boolean | undefined;
    readonly way: Way;
  }>();
  const turnTo = (way: Way): void => {
    const place = document.activeElement?.closest('[data-file]')?.parentNode;
    setChosen({ to: props.to, isChange: props.isChange, way });
    flush();
    // The switch may have gone with what it was in, and the keys with it.
    place?.querySelector<HTMLElement>('[data-file]')?.focus({ preventScroll: true });
  };
  const choose = (way: Way): void => {
    if (look !== undefined && way !== 'changes') keepRead(look.name, way === 'text');
    turnTo(way);
  };
  /** Somebody saves while it is drawn: what they typed is saved where one sees what becomes of it. */
  let isToSave = false;
  const saveText = (): void => {
    isToSave = true;
    turnTo('text');
    isToSave = false;
  };
  const isGone = (): boolean => props.change?.state === 'gone' && draftOf(box, path) === undefined;
  const way = createMemo((): Way => {
    // Of one that is gone nothing is left to be drawn.
    if (isGone()) return 'changes';
    if (is() === 'drawn') return 'drawn';
    const mine = chosen();
    if (mine !== undefined && mine.to === props.to && mine.isChange === props.isChange) {
      return mine.way;
    }
    if (props.isChange === true) return 'changes';
    if (look === undefined || is() === 'text' || props.to?.line !== undefined) return 'text';
    if (isEmpty() || isRead(look.name)) return 'text';
    return draftOf(box, path) !== undefined ? 'text' : 'drawn';
  });
  const isDrawn = createMemo(() => way() === 'drawn');
  const onText = (): void => {
    setIsAsked(true);
    setIs('text');
  };
  // One by one: a spread beside other props brings its own runtime into the deck's first load.
  return (
    <Show
      when={!isDrawn()}
      fallback={
        <Drawn
          pane={props}
          onWay={is() === 'both' ? choose : undefined}
          onText={isAsked() ? undefined : onText}
          onEmpty={() => setIsEmpty(true)}
          onSave={saveText}
          tooLarge={tooLarge()}
        />
      }
    >
      <FileView
        box={props.box}
        path={props.path}
        to={props.to}
        top={props.top}
        onTop={props.onTop}
        change={props.change}
        root={props.root}
        commit={props.commit}
        onBack={props.onBack}
        onSaved={props.onSaved}
        onEdited={props.onEdited}
        onNextFile={props.onNextFile}
        way={way() === 'changes' ? 'changes' : 'text'}
        onWay={choose}
        isDrawn={is() === 'both'}
        isToSave={isToSave}
        onNoText={({ code, message }) => {
          setTooLarge(code === 'too_big' ? message : undefined);
          setIs('drawn');
        }}
      />
    </Show>
  );
}

/** The head of a file as its text has it, and under it what the viewers draw. */
function Drawn(props: {
  readonly pane: FilePaneProps;
  /** Unset for what is no text. */
  readonly onWay: ((way: Way) => void) | undefined;
  /** The viewers found that it is text and nothing else. */
  readonly onText: (() => void) | undefined;
  /** There is nothing in it. */
  readonly onEmpty: () => void;
  /** Ctrl+S, while its text has something that is not saved. */
  readonly onSave: () => void;
  /** Why it is not shown as the text that it may well be. */
  readonly tooLarge: string | undefined;
}): JSX.Element {
  const t = useT();
  const { box, path } = untrack(() => ({ box: props.pane.box, path: props.pane.path }));
  const read = readerOn(useDeck(), box);
  const [why, setWhy] = createSignal<Problem>();
  let root!: HTMLElement;
  let tools!: HTMLElement;
  let body!: HTMLElement;
  let stop: (() => void) | undefined;
  let closed = false;
  const start = async (): Promise<void> => {
    setWhy(undefined);
    try {
      const { mount } = await loadLook();
      if (closed) return;
      // All of it is of one text, also where that is saved meanwhile.
      const typed = draftOf(box, path);
      stop = mount(body, {
        path,
        tools,
        read: async (of, part) => {
          const isTyped = of === path && typed !== undefined;
          const got = isTyped ? partOf(typed, part) : await read(of, part);
          if (of === path && 'size' in got && got.size === 0) props.onEmpty();
          return got;
        },
        go: (to, line) => props.pane.onGo?.(to, line),
        onText: props.onText,
        tooLarge: props.tooLarge,
        // The keys wait here meanwhile, unless somebody has taken them elsewhere.
        focus: document.activeElement === root,
      });
    } catch {
      if (!closed) setWhy(unloaded(t));
    }
  };
  onSettled(() => {
    const to = untrack(() => props.pane.to);
    if (to !== undefined && to.isQuiet !== true) root.focus({ preventScroll: true });
    void start();
  });
  onCleanup(() => {
    closed = true;
    stop?.();
  });
  /** An older relay does not say where the repository is, and has nothing to compare with. */
  const ways = (): readonly Way[] =>
    props.pane.change === undefined || props.pane.root === undefined
      ? ['drawn', 'text']
      : ['drawn', 'text', 'changes'];
  return (
    <section
      ref={(element) => {
        root = element;
        element.addEventListener('keydown', (event) => {
          if (windowKey(event) !== 'save' || draftOf(box, path) === undefined) return;
          event.preventDefault();
          props.onSave();
        });
      }}
      class={styles.file}
      aria-label={path}
      tabindex="-1"
      data-file
    >
      <FileHead
        path={path}
        root={props.pane.root}
        state={unsavedOn(box).includes(path) ? t('deck.files.unsaved') : ''}
        onBack={() => props.pane.onBack()}
      >
        <div style={{ display: 'contents' }} ref={(element) => (tools = element)} />
        <Show when={props.onWay}>
          {(choose) => <Ways way="drawn" ways={ways()} onWay={(way) => choose()(way)} />}
        </Show>
      </FileHead>
      <Show when={why()}>
        {(problem) => (
          <Trouble
            problem={problem()}
            action={
              <Button small onClick={() => void start()}>
                {t('deck.retry')}
              </Button>
            }
          />
        )}
      </Show>
      <div style={{ display: 'contents' }} data-text ref={(element) => (body = element)} />
    </section>
  );
}
