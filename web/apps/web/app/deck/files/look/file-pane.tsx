// The file that was picked: its text, or what draws it. A picture has no text, a drawing has both.

import type { JSX } from '@solidjs/web';
import { iconChevronLeft } from '@ultimat3/ui/icons/chevron-left';
import type { Problem } from '@web/protocol';
import { createMemo, createSignal, flush, onCleanup, onSettled, Show, untrack } from 'solid-js';
import { Button, IconButton } from '../../parts/button';
import { useT } from '../../parts/text';
import { Trouble } from '../../parts/trouble';
import { useDeck } from '../../store/context';
import { problemOf } from '../../store/error';
import { draftOf, unsavedOn } from '../drafts';
import { FileIcon } from '../file-icon';
import { FileView, type FileViewProps } from '../file-view';
import styles from '../files.module.scss';
import { loadLook } from './load';
import { lookOf } from './looks';
import { isRead, keepRead, Ways } from './ways';

export interface FilePaneProps extends FileViewProps {
  /** A link in a file leads to another one of the server. */
  readonly onGo?: ((path: string, line?: number) => void) | undefined;
}

export function FilePane(props: FilePaneProps): JSX.Element {
  const { box, path } = untrack(() => ({ box: props.box, path: props.path }));
  const look = lookOf(path);
  /** By its name at first, then by what the server and the viewers say of it. */
  const [is, setIs] = createSignal<'text' | 'drawn' | 'both'>(
    look === undefined ? 'text' : look.isText ? 'both' : 'drawn',
  );
  /** Of one that is drawn by its name: whether it was text is asked once. */
  const [isAsked, setIsAsked] = createSignal(look?.isText !== false);
  /** Good until somebody goes to a line of the same file. */
  const [chosen, setChosen] = createSignal<{ readonly to: unknown; readonly isText: boolean }>();
  const choose = (isText: boolean): void => {
    const place = document.activeElement?.closest('[data-file]')?.parentNode;
    setChosen({ to: props.to, isText });
    if (look !== undefined) keepRead(look.name, isText);
    flush();
    // The switch went with what it was in, and the keys with it.
    place?.querySelector<HTMLElement>('[data-file]')?.focus({ preventScroll: true });
  };
  const isText = createMemo(() => {
    if (look === undefined || is() !== 'both') return is() === 'text';
    const mine = chosen();
    if (mine !== undefined && mine.to === props.to) return mine.isText;
    return props.to?.line !== undefined || draftOf(box, path) !== undefined || isRead(look.name);
  });
  const onSource = () => (is() === 'both' ? choose : undefined);
  const onText = (): void => {
    setIsAsked(true);
    setIs('text');
  };
  // One by one: a spread beside other props brings its own runtime into the deck's first load.
  return (
    <Show
      when={isText()}
      fallback={
        <Drawn pane={props} onSource={onSource()} onText={isAsked() ? undefined : onText} />
      }
    >
      <FileView
        box={props.box}
        path={props.path}
        to={props.to}
        top={props.top}
        onTop={props.onTop}
        onBack={props.onBack}
        onSaved={props.onSaved}
        onLook={is() === 'both' ? () => choose(false) : undefined}
        onNoText={() => setIs('drawn')}
      />
    </Show>
  );
}

/** The head of a file as its text has it, and under it what the viewers draw. */
function Drawn(props: {
  readonly pane: FilePaneProps;
  readonly onSource: ((isText: boolean) => void) | undefined;
  /** The viewers found that it is text and nothing else. */
  readonly onText: (() => void) | undefined;
}): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const { box, path } = untrack(() => ({ box: props.pane.box, path: props.pane.path }));
  const name = path.slice(path.lastIndexOf('/') + 1);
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
      stop = mount(body, {
        path,
        tools,
        read: (of, part) =>
          deck
            .call(box, 'files.bytes', { box, path: of, ...part })
            .catch((error: unknown) => ({ why: problemOf(error) })),
        go: (to, line) => props.pane.onGo?.(to, line),
        onText: props.onText,
        // The keys wait here meanwhile, unless somebody has taken them elsewhere.
        focus: document.activeElement === root,
      });
    } catch {
      const [message, fix] = [t('deck.unloaded.title'), t('deck.unloaded.words')];
      if (!closed) setWhy({ code: 'unloaded', message, fix });
    }
  };
  onSettled(() => {
    if (untrack(() => props.pane.to) !== undefined) root.focus({ preventScroll: true });
    void start();
  });
  onCleanup(() => {
    closed = true;
    stop?.();
  });
  return (
    <section
      ref={(element) => {
        root = element;
      }}
      class={styles.file}
      aria-label={path}
      tabindex="-1"
      data-file
    >
      <header class={styles.head}>
        <span class={styles.back}>
          <IconButton
            small
            icon={iconChevronLeft}
            label={t('deck.files.title')}
            onClick={() => props.pane.onBack()}
          />
        </span>
        <FileIcon name={name} />
        <span class={styles.path} title={path}>
          {name}
        </span>
        <div style={{ display: 'contents' }} ref={(element) => (tools = element)} />
        <Show when={unsavedOn(box).includes(path)}>
          <span class={styles.state} role="status">
            {t('deck.files.unsaved')}
          </span>
        </Show>
        <Show when={props.onSource}>
          {(choose) => <Ways isText={false} onText={(isText) => choose()(isText)} />}
        </Show>
      </header>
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
      <div style={{ display: 'contents' }} ref={(element) => (body = element)} />
    </section>
  );
}
