// The deck over made-up data, for tests and pictures. No page names it, so no visitor loads it.
import { type JSX, render } from '@solidjs/web';
import { mountOver } from '@ultimat3/render/client';
import { deckStrings } from '@web/i18n/deck';
import { flush } from 'solid-js';
import { DeckApp } from './app';
import { createNav, type Nav, type NavHost } from './nav/nav';
import { startKit } from './parts/kit';
import { setOver } from './parts/later';
import { fakeDeck, type Stage } from './stage/fake-deck';
import { memoryHost } from './stage/host';
import { bare, empty, sample } from './stage/sample';
import type { Scene } from './stage/scene';
import { type LoadXterm, XtermSource } from './term/xterm-source';

type SceneName = 'sample' | 'bare' | 'empty';

export interface StageProps {
  /** Where in the deck, as in the address: `#/session/home/1`. */
  readonly at: string;
  readonly scene?: SceneName;
  /** A sheet that lies over it. */
  readonly sheet?: 'start' | 'add-box' | 'switch' | 'side' | 'keys';
}

/** What a test gets to hold: it is called with the stage before anything is drawn. */
export interface StageHook {
  lolStage?: (
    stage: Stage & {
      readonly nav: Nav;
      /** What a browser has for the page when it is loaded again. */
      readonly history: Pick<NavHost['history'], 'state'>;
      readonly flush: () => void;
    },
  ) => void;
  /** Where terminals come from; unset, as for a picture: the real ones. */
  lolXterm?: LoadXterm;
  /** Where menus, dialogs and notices come from, for a script that does not come. */
  lolOver?: Parameters<typeof setOver>[0];
}

const SCENES: Readonly<Record<SceneName, () => Scene>> = {
  sample: () => sample(),
  bare: () => bare(),
  empty: () => empty(),
};

export function mount(el: HTMLElement, props: StageProps): () => void {
  startKit();
  const stage = fakeDeck(SCENES[props.scene ?? 'sample']());
  const host = memoryHost(props.at);
  const nav = createNav(host);
  if (props.sheet !== undefined) nav.open({ name: props.sheet });
  const hook = globalThis as StageHook;
  hook.lolStage?.({ ...stage, nav, history: host.history, flush });
  const app = (): JSX.Element => <DeckApp deck={stage.deck} nav={nav} strings={deckStrings} />;
  const { lolXterm, lolOver } = hook;
  if (lolOver !== undefined) setOver(lolOver);
  const stop = mountOver(el, (root) =>
    render(
      () => (lolXterm === undefined ? app() : <XtermSource value={lolXterm}>{app()}</XtermSource>),
      root,
    ),
  );
  return () => {
    stop();
    nav.stop();
  };
}
