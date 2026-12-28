// The frame around every viewer: what stands beside the file's name, the zoom, the keys, the way to
// its text and to a download, and in words what goes wrong. What it draws in there is the viewer's.

import type { JSX } from '@solidjs/web';
import { Portal } from '@solidjs/web';
import { iconDownload } from '@ultimat3/ui/icons/download';
import { iconMinus } from '@ultimat3/ui/icons/minus';
import { iconPlus } from '@ultimat3/ui/icons/plus';
import { iconX } from '@ultimat3/ui/icons/x';
import type { Problem } from '@web/protocol';
import { createSignal, For, onCleanup, onSettled, Show, untrack } from 'solid-js';
import { Button, IconButton, LinkButton } from '../../parts/button';
import { bytes, percent } from '../../parts/format';
import { asSeen } from '../../parts/from-relay';
import { useT } from '../../parts/text';
import { Trouble } from '../../parts/trouble';
import { webPage } from '../../parts/web-page';
import type { LookProps } from './contract';
import { createDownload } from './download';
import { toldIn } from './errors';
import { Lane } from './lane';
import { lookOf } from './looks';
import { sniff } from './sniff';
import { Source } from './source';
import { stillIn } from './still';
import { styles } from './styles.gen';
import type { Shown } from './viewer';
import { VIEWERS } from './viewers';

/** A file that is there sooner says nothing of loading: a word that comes and goes is a flash. */
const QUIET_MS = 400;

type State =
  | { readonly is: 'loading'; readonly got: number; readonly of: number; readonly said: boolean }
  | { readonly is: 'shown'; readonly shown: Shown }
  | { readonly is: 'failed'; readonly error: unknown };

const START: State = { is: 'loading', got: 0, of: 0, said: false };

const ARROWS: Readonly<Record<string, readonly [number, number]>> = {
  ArrowLeft: [-1, 0],
  ArrowRight: [1, 0],
  ArrowUp: [0, -1],
  ArrowDown: [0, 1],
};

/** What a viewer says of a file that is not of its kind; what else it says is worth reading. */
const UNREAD: ReadonlySet<string | undefined> = new Set(['broken', 'notPlayed']);

/** Their keys are their own: they move in the words, or a slider. */
const FIELDS: ReadonlySet<string | undefined> = new Set(['input', 'textarea', 'select']);

const LINE = 60;
/** How far a key moves a page that is read. */
const scrollOf = (key: string, page: HTMLElement): ScrollToOptions | undefined => {
  const [left, top] = ARROWS[key] ?? [];
  if (left !== undefined && top !== undefined) return { left: left * LINE, top: top * LINE };
  switch (key) {
    case 'PageDown':
    case ' ':
      return { top: 0.9 * page.clientHeight };
    case 'PageUp':
      return { top: -0.9 * page.clientHeight };
    // As far as it is, and not some number that is surely more: a browser may cut that one to 32 bits.
    case 'Home':
      return { top: 0 - page.scrollTop };
    case 'End':
      return { top: page.scrollHeight - page.scrollTop };
    default:
      return undefined;
  }
};

export function Look(props: LookProps): JSX.Element {
  const t = useT();
  const { path, tools, read, go, onText } = untrack(() => ({ ...props }));
  const kind = lookOf(path)?.name ?? 'other';
  const name = path.slice(path.lastIndexOf('/') + 1);
  const [state, setState] = createSignal<State>(START);
  const [facts, setFacts] = createSignal('');
  const [size, setSize] = createSignal<number>();
  const [link, setLink] = createSignal<string>();
  /** Why a download failed: what is looked at stays, and this stands over it. */
  const [lost, setLost] = createSignal<{ readonly error: unknown }>();
  /** Another one after each step of a viewer that keeps its zoom to itself. */
  const [zoomed, setZoomed] = createSignal({});
  let root!: HTMLElement;
  let place!: HTMLElement;
  let closing = new AbortController();
  /** In a file that has several parts: which one, when it is drawn anew. */
  let open: string | undefined;
  const sourceFor = (signal: AbortSignal): Source =>
    new Source(path, { read, signal, lane: new Lane() });
  const shown = (): Shown | undefined => {
    const now = state();
    return now.is === 'shown' ? now.shown : undefined;
  };
  const stop = (): void => {
    closing.abort();
    untrack(shown)?.dispose();
    place.replaceChildren();
  };
  /** What has the keys may be taken away now, and then the page behind the window would have them. */
  const holdKeys = (): void => {
    if (root.contains(document.activeElement)) root.focus({ preventScroll: true });
  };
  const fail = (error: unknown): void => {
    holdKeys();
    stop();
    setState({ is: 'failed', error });
  };
  const start = async (): Promise<void> => {
    closing = new AbortController();
    const { signal } = closing;
    setState(START);
    setFacts('');
    const word = setTimeout(() => {
      setState((now) => (now.is === 'loading' && !signal.aborted ? { ...now, said: true } : now));
    }, QUIET_MS);
    const source = sourceFor(signal);
    const still = stillIn(signal);
    try {
      // The script of the viewer and the first of the file come side by side.
      const [draw, all] = await still(Promise.all([VIEWERS[kind](), source.size()]));
      setSize(all);
      const drawn = await draw(
        {
          el: place,
          source,
          signal,
          still,
          t,
          percent: (share) => percent(t.locale, share * 100),
          facts: setFacts,
          fail,
          link: (address) => setLink(webPage(address)),
          go,
          progress: (got, of) =>
            setState((now) => (now.is === 'loading' ? { ...now, got, of } : now)),
        },
        {
          changed: () => setZoomed({}),
          anew: (name) => {
            open = name;
            again();
          },
          open,
        },
      );
      if (signal.aborted) drawn.dispose();
      else setState({ is: 'shown', shown: drawn });
    } catch (error) {
      // Before it is said to be damaged: it may be text that is called something else.
      const isText =
        onText !== undefined &&
        UNREAD.has(toldIn(error).reason) &&
        (await source.head().then(sniff, () => undefined))?.is === 'text';
      if (signal.aborted) return;
      if (isText) onText?.();
      else fail(error);
    } finally {
      clearTimeout(word);
    }
  };
  /** With a source of its own: what the last one knows is of the file as it was. */
  const again = (): void => {
    holdKeys();
    stop();
    void start();
  };
  onSettled(() => {
    if (untrack(() => props.focus) === true) root.focus({ preventScroll: true });
    void start();
  });
  onCleanup(stop);

  const press = (event: KeyboardEvent): void => {
    if (
      event.ctrlKey ||
      event.metaKey ||
      event.altKey ||
      event.target instanceof HTMLMediaElement ||
      FIELDS.has((event.target as Partial<Element> | null)?.localName)
    ) {
      return;
    }
    // On a button these press it.
    const isPress = event.key === ' ' || event.key === 'Enter';
    if (isPress && event.target !== root) return;
    const { zoom, move, scroller, press: act } = shown() ?? {};
    const arrow = ARROWS[event.key];
    const way = scroller === undefined ? undefined : scrollOf(event.key, scroller);
    if (arrow !== undefined && move !== undefined) move(...arrow);
    else if (isPress && act !== undefined) act();
    else if (zoom !== undefined && (event.key === '+' || event.key === '=')) zoom.larger();
    else if (zoom !== undefined && event.key === '-') zoom.smaller();
    else if (zoom !== undefined && event.key === '0') zoom.fit();
    else if (way !== undefined && scroller !== document.activeElement) scroller?.scrollBy(way);
    else return;
    event.preventDefault();
  };
  const value = (): string => {
    zoomed();
    return shown()?.zoom?.value() ?? '';
  };
  const waiting = (): string => {
    const now = state();
    if (now.is !== 'loading' || !now.said) return '';
    if (now.of === 0) return t('look.loading');
    return `${t('look.loading')}, ${percent(t.locale, (now.got / now.of) * 100)}`;
  };
  const said = (error: unknown): Problem => {
    const { problem, reason = 'broken', vars } = toldIn(error);
    // A name in it can come from the file.
    return problem ?? { code: reason, message: asSeen(t(`look.why.${reason}`, vars as never)) };
  };
  const trouble = (): Problem | undefined => {
    const now = state();
    return now.is === 'failed' ? said(now.error) : undefined;
  };
  const about = (): string =>
    [facts(), size() === undefined ? '' : bytes(t.locale, size() ?? 0)].filter(Boolean).join(' · ');
  const download = createDownload(name, sourceFor);
  const save = (): void => {
    holdKeys();
    setLost(undefined);
    download.start().catch((error: unknown) => setLost({ error }));
  };

  return (
    <>
      <Portal mount={tools}>
        <span class={styles.about}>{about()}</span>
        <For each={shown()?.tools ?? []}>
          {(tool) => (
            <IconButton
              small
              icon={tool.icon}
              label={tool.label}
              pressed={tool.pressed}
              onClick={() => tool.press()}
            />
          )}
        </For>
        <Show
          when={download.part() !== undefined}
          fallback={
            <IconButton small icon={iconDownload} label={t('look.download')} onClick={save} />
          }
        >
          <span class={styles.about} role="status">
            {percent(t.locale, (download.part() ?? 0) * 100)}
          </span>
          <IconButton small icon={iconX} label={t('look.stop')} onClick={() => download.stop()} />
        </Show>
      </Portal>
      {/* The keys of a viewer are its own, as an arrow scrolls a page. */}
      <section
        ref={(element) => {
          root = element;
        }}
        class={styles.look}
        role="document"
        tabindex="0"
        aria-label={[t(`look.is.${kind}`, { name }), about()].filter(Boolean).join(', ')}
        aria-busy={state().is === 'loading' ? 'true' : undefined}
        onKeyDown={press}
      >
        <Show when={lost()}>
          {(why) => (
            <div class={styles.lost}>
              <Trouble
                problem={said(why().error)}
                action={
                  <>
                    <Button small kind="quiet" onClick={() => setLost(undefined)}>
                      {t('deck.close')}
                    </Button>
                    <Button small onClick={save}>
                      {t('deck.retry')}
                    </Button>
                  </>
                }
              />
            </div>
          )}
        </Show>
        <div
          class={styles.place}
          ref={(element) => {
            place = element;
          }}
        />
        <p class={styles.waiting} role="status">
          {waiting()}
        </p>
        <Show when={trouble()}>
          {(problem) => (
            <div class={styles.trouble}>
              <Trouble
                problem={problem()}
                action={
                  <Button small onClick={again}>
                    {t('deck.retry')}
                  </Button>
                }
              />
            </div>
          )}
        </Show>
        <Show when={shown()?.zoom}>
          {(zoom) => (
            <div class={styles.zoom}>
              <IconButton
                small
                icon={iconMinus}
                label={t('look.zoom.smaller')}
                onClick={() => zoom().smaller()}
              />
              <button
                type="button"
                class={styles.value}
                title={t('look.zoom.fit')}
                aria-label={`${value()}, ${t('look.zoom.fit')}`}
                onClick={() => zoom().fit()}
              >
                {value()}
              </button>
              <IconButton
                small
                icon={iconPlus}
                label={t('look.zoom.larger')}
                onClick={() => zoom().larger()}
              />
            </div>
          )}
        </Show>
        <Show when={link()}>
          {(href) => (
            <div class={styles.link} role="alert">
              <span class={styles.address}>{href()}</span>
              <Button small kind="quiet" onClick={() => setLink(undefined)}>
                {t('look.link.close')}
              </Button>
              <LinkButton small away href={href()} onClick={() => setLink(undefined)}>
                {t('look.link.open')}
              </LinkButton>
            </div>
          )}
        </Show>
      </section>
    </>
  );
}
