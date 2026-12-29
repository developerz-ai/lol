// The keyboard. Heard before anything else on the page, a terminal included. What is about panes
// is left to the page that has them (`term/desk-view.tsx`).
import { onSettled } from 'solid-js';
import { useDeck } from '../store/context';
import { useNav } from './nav';
import { useOpener } from './new-terminal';
import { type Shortcut, shortcutOf } from './shortcut-of';
import { useSide } from './side';
import { startHere } from './start-here';

// Without a focus a press comes from the page as a whole, or from the window itself.
const isField = (target: EventTarget | null): boolean =>
  target instanceof Element &&
  ((target as HTMLElement).isContentEditable ||
    /^(?:INPUT|TEXTAREA|SELECT)$/.test(target.nodeName));

/** A letter means something else here: in a menu the row that begins with it. */
const isOver = (target: EventTarget | null): boolean =>
  target instanceof Element && target.closest('dialog, [role="menu"]') !== null;

/** By Escape: the browser gives the keys back at once, and tells the page that it did so only later. */
const isShut = (): boolean => document.querySelector('dialog:not([open])') !== null;

/** So long after a letter the next one belongs to the same word, wherever the focus went. */
const WORD_MS = 1000;

/** Before anything on the page hears it, a terminal included. Answers whether it was a key of ours. */
export const hearKeys = (press: (event: KeyboardEvent) => boolean): void => {
  const hear = (event: KeyboardEvent): void => {
    if (!press(event)) return;
    event.preventDefault();
    event.stopPropagation();
  };
  onSettled(() => {
    window.addEventListener('keydown', hear, { capture: true });
    return () => window.removeEventListener('keydown', hear, { capture: true });
  });
};

export function Shortcuts(): null {
  const deck = useDeck();
  const nav = useNav();
  const opener = useOpener();
  const side = useSide();
  /** Answers whether there was something to do. */
  const does = (shortcut: Shortcut): boolean => {
    switch (shortcut.does) {
      case 'session': {
        const session = deck.sessionIds()[shortcut.at];
        if (session === undefined) return false;
        nav.go({ at: 'session', session });
        return true;
      }
      case 'home':
        nav.go({ at: 'fleet' });
        return true;
      case 'new':
        nav.open(startHere(deck, nav.place()));
        return true;
      case 'terminal':
        opener.open();
        return true;
      case 'side':
        side.toggle();
        return true;
      case 'switch':
      case 'keys':
        nav.open({ name: shortcut.does });
        return true;
      default:
        return false;
    }
  };
  let typedAt = Number.NEGATIVE_INFINITY;
  /** The word began in a pane, whose keys may go on to the one in front. */
  let inPane = false;
  /** Answers whether a letter is no shortcut: it is text here, or for what is about to take it. */
  const isTaken = ({ target, timeStamp }: KeyboardEvent): boolean => {
    const goesOn = timeStamp - typedAt < WORD_MS;
    const field = isField(target);
    if (field || goesOn) typedAt = timeStamp;
    if (field) inPane = (target as Element).closest('[data-pane]') !== null;
    if (field || isOver(target) || opener.opening() !== undefined) return true;
    const nowhere = !(target instanceof Element) || target === document.body;
    return (nowhere && (inPane || !goesOn) && opener.take()) || goesOn;
  };
  hearKeys((event) => {
    const isLetter =
      !(event.altKey || event.ctrlKey || event.metaKey) &&
      (event.key.length === 1 || event.key === 'Enter');
    const sheet = isShut() ? undefined : nav.sheet()?.name;
    // A sheet asked for and not drawn yet: until it is, a letter would go into what lies under it.
    if (isLetter && sheet !== undefined && !isOver(event.target)) return true;
    const shortcut = shortcutOf(event, isLetter && isTaken(event));
    if (shortcut === undefined) return false;
    // Somebody writes in it. Nor may the browser have the key: its Ctrl+K leads away as well.
    if (sheet === 'start' || sheet === 'add-box' || sheet === 'files') return true;
    return does(shortcut);
  });
  return null;
}
