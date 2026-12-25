// The keyboard. Heard before anything else on the page, a terminal included.
import { onSettled } from 'solid-js';
import { useDeck } from '../store/context';
import { useNav } from './nav';
import { shortcutOf } from './shortcut-of';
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
  const press = (event: KeyboardEvent): void => {
    const shortcut = shortcutOf(event, nav.sheet() !== undefined || isTyping(event.target));
    if (shortcut === undefined) return;
    if (shortcut.does === 'session') {
      const session = deck.sessionIds()[shortcut.at];
      if (session === undefined) return;
      nav.go({ at: 'session', session });
    } else if (shortcut.does === 'home') {
      nav.go({ at: 'fleet' });
    } else if (shortcut.does === 'new') {
      nav.open(startHere(deck, nav.place()));
    } else {
      nav.open({ name: shortcut.does });
    }
    event.preventDefault();
    event.stopPropagation();
  };
  onSettled(() => {
    window.addEventListener('keydown', press, { capture: true });
    return () => window.removeEventListener('keydown', press, { capture: true });
  });
  return null;
}
