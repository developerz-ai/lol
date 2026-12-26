// One more terminal in one press: where it opens follows from what is in view.
import type { Input, Session } from '@web/protocol';
import { createContext, createSignal, untrack, useContext } from 'solid-js';
import type { Toasts } from '../parts/toast';
import type { Deck, DeckId } from '../store/types';
import { createEarly, type Early } from '../term/early';
import type { Nav } from './nav';
import { linkOf, type Place } from './place';

export type NewShell = Input<'session.start'>;

/** In the folder that session works in, a shell's as it is by now; beside its lol if it has one. */
export const shellBy = (session: Session): NewShell => {
  const isShell = session.kind === 'shell';
  const beside = isShell ? session.beside : session.id;
  return {
    box: session.box,
    dir: session.dir,
    kind: 'shell',
    ...(isShell ? { like: session.id } : {}),
    ...(beside === null ? {} : { beside }),
  };
};

type Known = Pick<Deck, 'session' | 'box' | 'boxIds'>;

/** The session in view: of a task's page the shell that is in front there. */
export const inView = (deck: Pick<Deck, 'session'>, place: Place): Session | undefined => {
  if (place.at !== 'session') return undefined;
  const shell = place.tab === undefined ? undefined : deck.session(place.tab);
  return shell ?? deck.session(place.session);
};

/** The server in view, or the only one that answers. */
const boxHere = (deck: Known, place: Place): DeckId | undefined => {
  if (place.at === 'box') return place.box;
  const online = deck.boxIds().filter((id) => deck.box(id)?.state === 'online');
  return inView(deck, place)?.box ?? (online.length === 1 ? online[0] : undefined);
};

/** `undefined`: no server is in view, somebody has to say which. */
export const shellHere = (deck: Known, place: Place, box?: DeckId): NewShell | undefined => {
  const at = box ?? boxHere(deck, place);
  if (at === undefined) return undefined;
  const session = inView(deck, place);
  return session?.box === at ? shellBy(session) : { box: at, dir: '~', kind: 'shell' };
};

export const placeOfShell = (shell: Session): Place =>
  shell.beside === null
    ? { at: 'session', session: shell.id }
    : { at: 'session', session: shell.beside, tab: shell.id };

/** Where its keys are kept until it has a session. */
export const COMING = 'coming';

export interface Opener {
  /** What was typed for terminals that are on their way, this one and those of a split. */
  readonly early: Early;
  /** The server where one is on its way. */
  opening(): DeckId | undefined;
  /** On this server, or on the one in view; where none is it asks which. */
  open(box?: DeckId): void;
  /**
   * Whose a letter is that nothing on the page has the focus for: the page with terminals says how
   * the one in front takes it. Answers how to call that off.
   */
  serve(take: () => boolean): () => void;
  /** `false`: nobody's. */
  take(): boolean;
}

export const createOpener = (deck: Deck, nav: Nav, toast: Pick<Toasts, 'fail'>): Opener => {
  const [opening, setOpening] = createSignal<DeckId | undefined>();
  const early = createEarly();
  let front = (): boolean => false;
  const start = async (input: NewShell): Promise<void> => {
    const before = document.activeElement as HTMLElement | null;
    // The picker has its answer: from now on the letters are the terminal's.
    nav.close({ stay: true });
    setOpening(input.box);
    const from = linkOf(untrack(nav.place));
    /** Somebody who went on, or opened a sheet to write in, is not called back. */
    const stays = (): boolean =>
      linkOf(untrack(nav.place)) === from && untrack(nav.sheet) === undefined;
    try {
      const shell = await deck.call(input.box, 'session.start', input);
      if (stays()) {
        early.moved(COMING, shell.id);
        nav.go(placeOfShell(shell));
      }
    } catch (error) {
      toast.fail(error);
      if (stays()) before?.focus?.();
    } finally {
      // Not kept for later: it would run when nobody thinks of it any more.
      early.drop(COMING);
      setOpening(undefined);
    }
  };
  return {
    early,
    opening,
    open: (box) => {
      if (opening() !== undefined) return;
      const input = shellHere(deck, nav.place(), box);
      if (input === undefined) nav.open({ name: 'switch', pick: 'terminal' });
      else void start(input);
    },
    serve: (take) => {
      front = take;
      return () => {
        if (front === take) front = () => false;
      };
    },
    take: () => front(),
  };
};

export const OpenerContext = createContext<Opener>();

export const useOpener = (): Opener => useContext(OpenerContext);
