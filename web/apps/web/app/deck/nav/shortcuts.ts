// The keyboard. Heard before anything else on the page, a terminal included. What is about panes
// is left to the page that has them (`term/desk-view.tsx`).
import { onSettled } from 'solid-js';
import { useDeck } from '../store/context';
import { useNav } from './nav';
import { useOpener } from './new-terminal';
import { type Shortcut, shortcutOf } from './shortcut-of';
import { useSide } from './side';
import { startHere } from './start-here';

/** A letter means something else here: text, or in a menu the row that begins with it. */
const isTyping = (target: EventTarget | null): boolean => {
  // Without a focus the press comes from the page as a whole, or from the window itself.
  if (!(target instanceof Element)) return false;
  return (
    (target as HTMLElement).isContentEditable ||
    /^(?:INPUT|TEXTAREA|SELECT)$/.test(target.tagName) ||
    target.closest('dialog, [role="menu"]') !== null
  );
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
  const press = (event: KeyboardEvent): void => {
    const shortcut = shortcutOf(event, nav.sheet() !== undefined || isTyping(event.target));
    if (shortcut === undefined || !does(shortcut)) return;
    event.preventDefault();
    event.stopPropagation();
  };
  onSettled(() => {
    window.addEventListener('keydown', press, { capture: true });
    return () => window.removeEventListener('keydown', press, { capture: true });
  });
  return null;
}
